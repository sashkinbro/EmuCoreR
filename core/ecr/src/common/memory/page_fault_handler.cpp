#include "common/memory/page_fault_handler.h"
#include "common/util/log.h"
#include <array>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <optional>
Log_SetChannel(Common::PageFaultHandler);

#include <signal.h>
#include <ucontext.h>
#include <unistd.h>

namespace Common::PageFaultHandler {

// Walked from inside the signal handler, which must not take a lock: the faulting thread could already own it.
// A slot is live while its callback is set; the owner is written before the callback is published. Installing and
// removing handlers happens on the emulation thread only.
struct HandlerSlot
{
  std::atomic<Callback> callback{nullptr};
  std::atomic<const void*> owner{nullptr};
};
static std::array<HandlerSlot, 8> s_handlers;

static HandlerSlot* FindHandlerSlot(const void* owner)
{
  for (HandlerSlot& slot : s_handlers)
  {
    if (slot.callback.load(std::memory_order_acquire) && slot.owner.load(std::memory_order_relaxed) == owner)
      return &slot;
  }
  return nullptr;
}

static HandlerSlot* FindFreeHandlerSlot()
{
  for (HandlerSlot& slot : s_handlers)
  {
    if (!slot.callback.load(std::memory_order_acquire))
      return &slot;
  }
  return nullptr;
}

static bool HasHandlers()
{
  for (const HandlerSlot& slot : s_handlers)
  {
    if (slot.callback.load(std::memory_order_acquire))
      return true;
  }
  return false;
}

static bool DispatchFault(void* exception_pc, void* exception_address, bool is_write)
{
  for (const HandlerSlot& slot : s_handlers)
  {
    const Callback callback = slot.callback.load(std::memory_order_acquire);
    if (callback && callback(exception_pc, exception_address, is_write) == HandlerResult::ContinueExecution)
      return true;
  }
  return false;
}

static bool IsStoreInstruction(const void* ptr)
{
  uint32_t bits;
  std::memcpy(&bits, ptr, sizeof(bits));

  // Based on vixl's disassembler Instruction::IsStore().
  // if (Mask(LoadStoreAnyFMask) != LoadStoreAnyFixed)
  if ((bits & 0x0a000000) != 0x08000000)
    return false;

  // if (Mask(LoadStorePairAnyFMask) == LoadStorePairAnyFixed)
  if ((bits & 0x3a000000) == 0x28000000)
  {
    // return Mask(LoadStorePairLBit) == 0
    return (bits & (1 << 22)) == 0;
  }

  switch (bits & 0xC4C00000)
  {
    case 0x00000000: // STRB_w
    case 0x40000000: // STRH_w
    case 0x80000000: // STR_w
    case 0xC0000000: // STR_x
    case 0x04000000: // STR_b
    case 0x44000000: // STR_h
    case 0x84000000: // STR_s
    case 0xC4000000: // STR_d
    case 0x04800000: // STR_q
      return true;

    default:
      return false;
  }
}

static constexpr uint64_t ARM64_ESR_ISS_DA_WNR = (1u << 6);

static std::optional<uint64_t> GetLinuxAArch64ESR(const ucontext_t* context)
{
  // The kernel does not expose the ESR directly; walk the reserved context
  // records looking for the ESR record.
  struct LinuxAArch64ContextHeader
  {
    uint32_t magic;
    uint32_t size;
  };

  struct LinuxAArch64ESRContext
  {
    LinuxAArch64ContextHeader head;
    uint64_t esr;
  };

  static constexpr uint32_t LINUX_AARCH64_ESR_MAGIC = 0x45535201;

  const uint8_t* ptr = context->uc_mcontext.__reserved;
  const uint8_t* const end = ptr + sizeof(context->uc_mcontext.__reserved);

  while (ptr < end)
  {
    const size_t remaining = static_cast<size_t>(end - ptr);
    if (remaining < sizeof(LinuxAArch64ContextHeader))
      break;

    const auto* header = reinterpret_cast<const LinuxAArch64ContextHeader*>(ptr);
    if (header->magic == 0 && header->size == 0)
      break;

    if (header->size < sizeof(LinuxAArch64ContextHeader) || header->size > remaining || (header->size & 15) != 0)
      break;

    if (header->magic == LINUX_AARCH64_ESR_MAGIC && header->size >= sizeof(LinuxAArch64ESRContext))
      return reinterpret_cast<const LinuxAArch64ESRContext*>(ptr)->esr;

    ptr += header->size;
  }

  return std::nullopt;
}

static struct sigaction s_old_sigsegv_action;
static struct sigaction s_old_sigbus_action;

static void SIGSEGVHandler(int sig, siginfo_t* info, void* ctx)
{
  void* const exception_address = reinterpret_cast<void*>(info->si_addr);

  ucontext_t* const context = static_cast<ucontext_t*>(ctx);
  void* const exception_pc = reinterpret_cast<void*>(context->uc_mcontext.pc);
  // Only decode the faulting instruction when the kernel did not provide the
  // write flag: the instruction may not be mapped.
  const std::optional<uint64_t> esr = GetLinuxAArch64ESR(context);
  const bool is_write =
    esr.has_value() ? ((esr.value() & ARM64_ESR_ISS_DA_WNR) != 0) : IsStoreInstruction(exception_pc);

  const bool is_page_fault = (sig == SIGSEGV && (info->si_code == SEGV_MAPERR || info->si_code == SEGV_ACCERR));
  if (is_page_fault && DispatchFault(exception_pc, exception_address, is_write))
    return;

  // call old signal handler
  const struct sigaction& sa = (sig == SIGBUS) ? s_old_sigbus_action : s_old_sigsegv_action;
  if (sa.sa_flags & SA_SIGINFO)
    sa.sa_sigaction(sig, info, ctx);
  else if (sa.sa_handler == SIG_DFL)
  {
    // A fault happens again on return, a signal that was sent has to be sent again.
    signal(sig, SIG_DFL);
    if (info->si_code <= 0)
      raise(sig);
  }
  else if (sa.sa_handler == SIG_IGN)
    return;
  else
    sa.sa_handler(sig);
}

bool InstallHandler(const void* owner, void* start_pc, uint32_t code_size, Callback callback)
{
  HandlerSlot* const slot = FindHandlerSlot(owner) ? nullptr : FindFreeHandlerSlot();
  if (!slot)
    return false;

  if (!HasHandlers())
  {
    struct sigaction sa = {};
    sa.sa_sigaction = SIGSEGVHandler;
    // Allow recursive delivery so a fault raised while decoding the original
    // faulting instruction can still reach the previous handler.
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGSEGV, &sa, &s_old_sigsegv_action) < 0)
    {
      Log_ErrorPrintf("sigaction(SIGSEGV) failed: %d", errno);
      return false;
    }
    if (sigaction(SIGBUS, &sa, &s_old_sigbus_action) < 0)
    {
      Log_ErrorPrintf("sigaction(SIGBUS) failed: %d", errno);
      return false;
    }
  }

  slot->owner.store(owner, std::memory_order_relaxed);
  slot->callback.store(callback, std::memory_order_release);
  return true;
}

bool RemoveHandler(const void* owner)
{
  HandlerSlot* const slot = FindHandlerSlot(owner);
  if (!slot)
    return false;

  slot->callback.store(nullptr, std::memory_order_release);

  if (!HasHandlers())
  {
    // restore old signal handler
    if (sigaction(SIGBUS, &s_old_sigbus_action, nullptr) < 0)
    {
      Log_ErrorPrintf("sigaction(SIGBUS) failed: %d", errno);
      return false;
    }
    s_old_sigbus_action = {};

    if (sigaction(SIGSEGV, &s_old_sigsegv_action, nullptr) < 0)
    {
      Log_ErrorPrintf("sigaction(SIGSEGV) failed: %d", errno);
      return false;
    }

    s_old_sigsegv_action = {};
  }

  return true;
}

} // namespace Common::PageFaultHandler
