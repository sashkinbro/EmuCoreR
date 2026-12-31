#include "core/cpu/cpu_core.h"
#include "core/cpu/cpu_core_private.h"
#include "core/cpu/pgxp.h"
#include "core/cpu/recompiler/cpu_recompiler_code_generator.h"
#include "core/cpu/recompiler/cpu_recompiler_thunks.h"
#include "core/system/debug_stats.h"
#include "core/system/settings.h"
#include "core/system/timing_event.h"
#include <algorithm>
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <limits>

namespace a64 = vixl::aarch64;

namespace CPU::Recompiler {

constexpr HostReg RCPUPTR = 19;
constexpr HostReg RMEMBASEPTR = 20;
constexpr HostReg RPGXPSTATES = 21; // PGXP::Data::register_states, these two only with PGXP
constexpr HostReg RPGXPMEMORY = 22; // PGXP::Data::memory_states + 1: its lowest byte is ValueState::Unknown
constexpr HostReg RHOSTBASE0 = 26;  // see EmitHostBase(), and the next one
constexpr HostReg RTICKS = 28;      // pending_ticks - downcount: below zero until the next event

// The guest registers that are used the most stay in the same host registers in all blocks. In memory they are up to date
// only while a function runs that uses them, see EmitStorePinnedRegisters().
struct PinnedRegister
{
  Reg guest;
  HostReg host;
};
constexpr std::array<PinnedRegister, 11> PINNED_REGISTERS = {{
  {Reg::v0, 23},
  {Reg::v1, 24},
  {Reg::a0, 25},
  {Reg::a1, 29},
  {Reg::a2, 11},
  {Reg::t0, 13},
  {Reg::s0, 10},
  {Reg::s1, 12},
  {Reg::sp, 9},
  {Reg::t2, 21}, // these two are RPGXPSTATES and RPGXPMEMORY with PGXP
  {Reg::a3, 22},
}};
constexpr uint32_t NUM_PINNED_REGISTERS_PGXP = 9;

constexpr HostReg RRETURN = 0;
constexpr HostReg RARG1 = 0;
constexpr HostReg RARG2 = 1;
constexpr HostReg RARG3 = 2;
constexpr HostReg RARG4 = 3;
constexpr HostReg RSCRATCH = 8;
constexpr uint64_t FUNCTION_CALL_SHADOW_SPACE = 32;
constexpr uint64_t FUNCTION_CALLEE_SAVED_SPACE_RESERVE = 80;  // 8 registers
constexpr uint64_t FUNCTION_CALLER_SAVED_SPACE_RESERVE = 144; // 18 registers -> 224 bytes
constexpr uint64_t FUNCTION_STACK_SIZE =
  FUNCTION_CALLEE_SAVED_SPACE_RESERVE + FUNCTION_CALLER_SAVED_SPACE_RESERVE + FUNCTION_CALL_SHADOW_SPACE;

// Blocks have no stack frame of their own. The dispatcher sets up one for all of them, saves the registers they use,
// loads RCPUPTR and RMEMBASEPTR and jumps in. A block leaves by jumping to another block or back to this address.
static void* s_dispatcher_return_address;
static void* s_store_pinned_registers;
static void* s_load_pinned_registers;
static void* s_commit_load_delay;

// What the dispatcher has for blocks with PGXP, see EmitPGXPThunks().
static const void* s_pgxp_copy;
static const void* s_pgxp_load;
static const void* s_pgxp_store;

// Where a block goes, with itself in RARG1, if there is a load delay in progress.
static void* s_load_delay_entry;

static int64_t GetPCDisplacement(const void* current, const void* target)
{
  return static_cast<int64_t>((reinterpret_cast<ptrdiff_t>(target) - reinterpret_cast<ptrdiff_t>(current)) >> 2);
}

static const a64::WRegister GetHostReg8(HostReg reg)
{
  return a64::WRegister(reg);
}

static const a64::WRegister GetHostReg8(const Value& value)
{
  return a64::WRegister(value.host_reg);
}

static const a64::WRegister GetHostReg16(HostReg reg)
{
  return a64::WRegister(reg);
}

static const a64::WRegister GetHostReg16(const Value& value)
{
  return a64::WRegister(value.host_reg);
}

static const a64::WRegister GetHostReg32(HostReg reg)
{
  return a64::WRegister(reg);
}

static const a64::WRegister GetHostReg32(const Value& value)
{
  return a64::WRegister(value.host_reg);
}

static const a64::XRegister GetHostReg64(HostReg reg)
{
  return a64::XRegister(reg);
}

static const a64::XRegister GetHostReg64(const Value& value)
{
  return a64::XRegister(value.host_reg);
}

static const a64::XRegister GetCPUPtrReg()
{
  return GetHostReg64(RCPUPTR);
}

static const a64::XRegister GetFastmemBasePtrReg()
{
  return GetHostReg64(RMEMBASEPTR);
}

CodeGenerator::CodeGenerator(JitCodeBuffer* code_buffer)
  : m_code_buffer(code_buffer), m_register_cache(*this),
    m_near_emitter(static_cast<vixl::byte*>(code_buffer->GetFreeCodePointer()), code_buffer->GetFreeCodeSpace(),
                   a64::PositionDependentCode),
    m_far_emitter(static_cast<vixl::byte*>(code_buffer->GetFreeFarCodePointer()), code_buffer->GetFreeFarCodeSpace(),
                  a64::PositionDependentCode),
    m_emit(&m_near_emitter)
{
  // vixl keeps x17, for constants that don't fit into an instruction. It aborts the app when it needs a register and
  // has none.
  m_near_emitter.GetScratchRegisterList()->Remove(16);
  m_far_emitter.GetScratchRegisterList()->Remove(16);
  InitHostRegs();
}

CodeGenerator::~CodeGenerator() = default;

void CodeGenerator::InitHostRegs()
{
  // TODO: function calls mess up the parameter registers if we use them.. fix it
  // allocate nonvolatile before volatile
  m_register_cache.SetHostRegAllocationOrder(
    {19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 9, 10, 11, 12, 13, 14, 15, 4, 5, 6, 7, 16});
  m_register_cache.SetCallerSavedHostRegs({0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17});
  m_register_cache.SetCalleeSavedHostRegs({19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30});
  m_register_cache.SetCPUPtrHostReg(RCPUPTR);
}

void CodeGenerator::SwitchToFarCode()
{
  m_emit = &m_far_emitter;
}

void CodeGenerator::SwitchToNearCode()
{
  m_emit = &m_near_emitter;
}

void* CodeGenerator::GetCurrentNearCodePointer() const
{
  return static_cast<uint8_t*>(m_code_buffer->GetFreeCodePointer()) + m_near_emitter.GetCursorOffset();
}

void* CodeGenerator::GetCurrentFarCodePointer() const
{
  return static_cast<uint8_t*>(m_code_buffer->GetFreeFarCodePointer()) + m_far_emitter.GetCursorOffset();
}

LabelType* CodeGenerator::AddFarCodeLabel()
{
  FarCodeLabel& label = m_far_code_labels.emplace_back();
  label.target = GetCurrentFarCodePointer();
  return &label.label;
}

void CodeGenerator::MoveFarCodeLabelHere(LabelType* label)
{
  for (FarCodeLabel& far_label : m_far_code_labels)
  {
    if (&far_label.label == label)
      far_label.target = GetCurrentFarCodePointer();
  }
}

bool CodeGenerator::EmitFarCodeLabels()
{
  static constexpr size_t SHORT_BRANCH_RANGE = 32 * 1024;
  if (m_first_short_branch >= 0 &&
      m_emit->GetCursorOffset() + m_far_code_labels.size() * a64::kInstructionSize >= m_first_short_branch + SHORT_BRANCH_RANGE)
  {
    return false;
  }

  for (FarCodeLabel& label : m_far_code_labels)
  {
    m_emit->Bind(&label.label);
    EmitBranch(label.target);
  }
  m_far_code_labels.clear();
  return true;
}

// Goes on where the near code is now if there is no other place.
void CodeGenerator::EmitReturnFromFarCode(const void* resume)
{
  if (m_pgxp_state_base != Reg::count)
  {
    HostReg base = m_register_cache.GetCachedHostRegister(m_pgxp_state_base);
    if (base == HostReg_Invalid)
    {
      base = RARG4;
      m_emit->Ldr(GetHostReg32(base),
                  a64::MemOperand(GetCPUPtrReg(), State::GPRRegisterOffset(static_cast<uint32_t>(m_pgxp_state_base))));
    }
    m_emit->add(GetHostReg64(RARG4), GetHostReg64(RPGXPMEMORY), a64::Operand(GetHostReg64(base), a64::LSR, 2));
  }
  if (m_collect_far_returns)
    m_mergeable_access.far_returns.push_back(GetCurrentCodePointer());
  EmitBranch(resume ? resume : GetCurrentNearCodePointer(), false);
}

void CodeGenerator::StartMergeableAccess(HostReg base, int32_t offset, HostReg value, bool store, const void* host_pc)
{
  m_mergeable_access.host_pc = host_pc;
  m_mergeable_access.offset = offset;
  m_mergeable_access.base = base;
  m_mergeable_access.value = value;
  m_mergeable_access.store = store;
  m_mergeable_access.far_returns.clear();
  m_collect_far_returns = true;
}

bool CodeGenerator::IsFollowedByNeighbour(const CodeBlockInstruction& cbi) const
{
  const CodeBlockInstruction* const next = &cbi + 1;
  const auto& i = cbi.instruction.i;
  return (cbi.instruction.op == InstructionOp::lw || cbi.instruction.op == InstructionOp::sw) && !g_settings.gpu_pgxp_enable &&
         next < m_block_end && next->instruction.op == cbi.instruction.op && next->instruction.i.rs == i.rs &&
         std::abs(static_cast<int32_t>(next->instruction.i.imm_sext32()) - static_cast<int32_t>(i.imm_sext32())) == 4 &&
         (cbi.instruction.op == InstructionOp::sw || (i.rt != i.rs && i.rt != next->instruction.i.rt));
}

bool CodeGenerator::MergeWithLastAccess(HostReg base, int32_t offset, HostReg value, bool store)
{
  MergeableAccess& last = m_mergeable_access;
  if (!last.host_pc || static_cast<const uint8_t*>(last.host_pc) + a64::kInstructionSize != GetCurrentNearCodePointer() ||
      last.store != store || last.base != base || std::abs(last.offset - offset) != 4 || (!store && last.value == value))
  {
    return false;
  }
  const int32_t first_offset = std::min(last.offset, offset);
  if ((first_offset & 3) != 0 || !a64::Assembler::IsImmLSPair(first_offset, a64::kWRegSizeInBytesLog2))
    return false;

  // Both slow paths are in the far code, one after the other.
  void* const next_slow_path = GetCurrentFarCodePointer();
  for (void* const far_return : last.far_returns)
  {
    uint32_t bits;
    std::memcpy(&bits, far_return, sizeof(bits));
    if ((bits & UINT32_C(0xFC000000)) != UINT32_C(0x14000000))
      return false; // not a b
  }
  for (void* const far_return : last.far_returns)
  {
    const ptrdiff_t distance = static_cast<uint8_t*>(next_slow_path) - static_cast<uint8_t*>(far_return);
    const uint32_t bits = UINT32_C(0x14000000) | (static_cast<uint32_t>(distance >> 2) & UINT32_C(0x03FFFFFF));
    std::memcpy(far_return, &bits, sizeof(bits));
  }

  // ldp or stp wt, wt2, [xn, #offset]
  const bool last_is_first = last.offset < offset;
  const uint32_t bits = (store ? UINT32_C(0x29000000) : UINT32_C(0x29400000)) |
                        ((static_cast<uint32_t>(first_offset / 4) & 0x7Fu) << 15) |
                        (static_cast<uint32_t>(last_is_first ? value : last.value) << 10) | (static_cast<uint32_t>(base) << 5) |
                        static_cast<uint32_t>(last_is_first ? last.value : value);
  std::memcpy(static_cast<uint8_t*>(GetCurrentNearCodePointer()) - a64::kInstructionSize, &bits, sizeof(bits));
  last.host_pc = nullptr;
  return true;
}

void CodeGenerator::EmitBranchIfBitSetToFarCode(HostReg reg, uint32_t bit, LabelType* label)
{
  EmitBranchIfBitToFarCode(reg, bit, true, label);
}

void CodeGenerator::EmitBranchIfBitToFarCode(HostReg reg, uint32_t bit, bool set, LabelType* label)
{
  static constexpr ptrdiff_t MAX_INSTRUCTIONS_FOR_TBNZ = 128;
  if (m_block_end - m_current_instruction <= MAX_INSTRUCTIONS_FOR_TBNZ)
  {
    if (m_first_short_branch < 0)
      m_first_short_branch = m_emit->GetCursorOffset();
    if (set)
      m_emit->tbnz(GetHostReg64(reg), bit, label);
    else
      m_emit->tbz(GetHostReg64(reg), bit, label);
    return;
  }

  m_emit->tst(GetHostReg64(reg), UINT64_C(1) << bit);
  m_emit->b(label, set ? a64::ne : a64::eq);
}

Value CodeGenerator::GetValueInHostRegister(const Value& value, bool allow_zero_register /* = true */)
{
  if (value.IsInHostRegister())
    return Value::FromHostReg(&m_register_cache, value.host_reg, value.size);

  if (value.HasConstantValue(0) && allow_zero_register)
    return Value::FromHostReg(&m_register_cache, static_cast<HostReg>(31), value.size);

  Value new_value = m_register_cache.AllocateScratch(value.size);
  EmitCopyValue(new_value.host_reg, value);
  return new_value;
}

static uint32_t GetNumPinnedRegisters()
{
  return g_settings.gpu_pgxp_enable ? NUM_PINNED_REGISTERS_PGXP : static_cast<uint32_t>(PINNED_REGISTERS.size());
}

void CodeGenerator::EmitBeginBlock(bool allocate_registers /* = true */)
{
  if (allocate_registers)
  {
    m_register_cache.AssumeCalleeSavedRegistersAreSaved();
    m_register_cache.AllocateHostReg(RCPUPTR);
    m_register_cache.AllocateHostReg(RMEMBASEPTR);
    m_register_cache.AllocateHostReg(RTICKS);
    for (uint32_t i = 0; i < NUM_HOST_BASES; i++)
      m_register_cache.AllocateHostReg(static_cast<HostReg>(RHOSTBASE0 + i));
    if (g_settings.gpu_pgxp_enable)
    {
      m_register_cache.AllocateHostReg(RPGXPSTATES);
      m_register_cache.AllocateHostReg(RPGXPMEMORY);
    }
    for (uint32_t i = 0; i < GetNumPinnedRegisters(); i++)
      m_register_cache.PinGuestRegister(PINNED_REGISTERS[i].guest, PINNED_REGISTERS[i].host);
  }
}

void CodeGenerator::EmitEndBlock(bool free_registers /* = true */, bool emit_return /* = true */)
{
  if (free_registers)
  {
    m_register_cache.UnpinGuestRegisters();
    if (g_settings.gpu_pgxp_enable)
    {
      m_register_cache.FreeHostReg(RPGXPMEMORY);
      m_register_cache.FreeHostReg(RPGXPSTATES);
    }
    for (uint32_t i = 0; i < NUM_HOST_BASES; i++)
      m_register_cache.FreeHostReg(static_cast<HostReg>(RHOSTBASE0 + i));
    m_register_cache.FreeHostReg(RTICKS);
    m_register_cache.FreeHostReg(RMEMBASEPTR);
    m_register_cache.FreeHostReg(RCPUPTR);
  }

  if (emit_return)
    EmitBranch(s_dispatcher_return_address);
}

void CodeGenerator::EmitCopyPinnedRegisters(bool store)
{
  const auto operand = [](Reg reg) {
    return a64::MemOperand(GetCPUPtrReg(), State::GPRRegisterOffset(static_cast<uint32_t>(reg)));
  };
  const uint32_t count = GetNumPinnedRegisters();
  for (uint32_t i = 0; i < count; i++)
  {
    const PinnedRegister& pin = PINNED_REGISTERS[i];
    if (store && (i + 1) < count &&
        static_cast<uint32_t>(PINNED_REGISTERS[i + 1].guest) == static_cast<uint32_t>(pin.guest) + 1)
    {
      m_emit->stp(GetHostReg32(pin.host), GetHostReg32(PINNED_REGISTERS[i + 1].host), operand(pin.guest));
      i++;
    }
    else if (store)
    {
      m_emit->str(GetHostReg32(pin.host), operand(pin.guest));
    }
    else
    {
      m_emit->ldr(GetHostReg32(pin.host), operand(pin.guest));
    }
  }
}

void CodeGenerator::EmitStorePinnedRegisters()
{
  EmitCall(s_store_pinned_registers);
}

void CodeGenerator::EmitLoadPinnedRegisters()
{
  EmitCall(s_load_pinned_registers);
}

void CodeGenerator::EmitFusedShift(HostReg to_reg, HostReg from_reg, const FusedShift& shift)
{
  const a64::WRegister to = GetHostReg32(to_reg), from = GetHostReg32(from_reg);
  if (shift.shift == 0)
  {
    if (shift.sign_extend)
      m_emit->sbfx(to, from, shift.first_bit, shift.num_bits);
    else
      m_emit->ubfx(to, from, shift.first_bit, shift.num_bits);
  }
  else if (shift.first_bit == 0)
  {
    if (shift.sign_extend)
      m_emit->sbfiz(to, from, shift.shift, shift.num_bits);
    else
      m_emit->ubfiz(to, from, shift.shift, shift.num_bits);
  }
  else if (shift.first_bit == shift.shift && !shift.sign_extend)
  {
    m_emit->and_(to, from, (UINT32_MAX >> (32u - shift.num_bits)) << shift.shift);
  }
  else
  {
    FusedShift part = shift;
    part.shift = 0;
    EmitFusedShift(to_reg, from_reg, part);
    m_emit->lsl(to, to, shift.shift);
  }
}

// The result must be in another register than the operands.
void CodeGenerator::EmitFusedOperation(HostReg to_reg, HostReg lhs_reg, HostReg source_reg, InstructionFunct operation,
                                       const FusedShift& shift)
{
  const a64::WRegister to = GetHostReg32(to_reg), lhs = GetHostReg32(lhs_reg), source = GetHostReg32(source_reg);
  // With an extended register, number 31 is the stack pointer and not zero.
  const bool can_extend =
    (operation == InstructionFunct::addu || operation == InstructionFunct::subu) && !lhs.IsZero();
  a64::Operand rhs(source);
  if (shift.shift == 0 && shift.first_bit + shift.num_bits == 32u)
  {
    rhs = a64::Operand(source, shift.sign_extend ? a64::ASR : a64::LSR, shift.first_bit);
  }
  else if (shift.first_bit == 0 && shift.shift + shift.num_bits == 32u)
  {
    rhs = a64::Operand(source, a64::LSL, shift.shift);
  }
  else if (can_extend && shift.first_bit == 0 && shift.shift <= 4u && (shift.num_bits == 8u || shift.num_bits == 16u))
  {
    const a64::Extend extend = (shift.num_bits == 8u) ? (shift.sign_extend ? a64::SXTB : a64::UXTB) :
                                                        (shift.sign_extend ? a64::SXTH : a64::UXTH);
    rhs = a64::Operand(source, extend, shift.shift);
  }
  else
  {
    FusedShift part = shift;
    if (!shift.IsOneInstruction())
      part.shift = 0;
    EmitFusedShift(to_reg, source_reg, part);
    rhs = a64::Operand(to, a64::LSL, shift.shift - part.shift);
  }

  switch (operation)
  {
    case InstructionFunct::addu:
      m_emit->add(to, lhs, rhs);
      break;
    case InstructionFunct::subu:
      m_emit->sub(to, lhs, rhs);
      break;
    case InstructionFunct::and_:
      m_emit->and_(to, lhs, rhs);
      break;
    case InstructionFunct::or_:
      m_emit->orr(to, lhs, rhs);
      break;
    default:
      m_emit->eor(to, lhs, rhs);
      break;
  }
}

// The value of a load can be for any register: w8 has its number and w1 the value. Changes x2.
void CodeGenerator::EmitCommitLoadDelay()
{
  EmitCall(s_commit_load_delay);
}

void CodeGenerator::EmitPinnedRegisterThunks()
{
  s_store_pinned_registers = GetCurrentCodePointer();
  EmitCopyPinnedRegisters(true);
  m_emit->ret();

  s_load_pinned_registers = GetCurrentCodePointer();
  EmitCopyPinnedRegisters(false);
  m_emit->ret();

  // Two instructions for each register.
  s_commit_load_delay = GetCurrentCodePointer();
  a64::Label registers;
  m_emit->adr(a64::x2, &registers);
  m_emit->add(a64::x2, a64::x2, a64::Operand(GetHostReg64(RSCRATCH), a64::LSL, 3));
  m_emit->br(a64::x2);
  m_emit->Bind(&registers);
  for (uint32_t reg = 0; reg < static_cast<uint32_t>(Reg::count); reg++)
  {
    HostReg host_reg = HostReg_Invalid;
    for (uint32_t i = 0; i < GetNumPinnedRegisters(); i++)
    {
      if (PINNED_REGISTERS[i].guest == static_cast<Reg>(reg))
        host_reg = PINNED_REGISTERS[i].host;
    }
    if (host_reg != HostReg_Invalid)
      m_emit->mov(GetHostReg32(host_reg), a64::w1);
    else
      m_emit->str(a64::w1, a64::MemOperand(GetCPUPtrReg(), State::GPRRegisterOffset(reg)));
    m_emit->ret();
  }
}

bool CodeGenerator::ChangeTargetOfLastInstruction(HostReg from_reg, HostReg to_reg)
{
  if (m_emit->GetCursorOffset() < static_cast<ptrdiff_t>(a64::kInstructionSize))
    return false;

  uint32_t* const code = static_cast<uint32_t*>(GetCurrentCodePointer()) - 1;
  uint32_t bits;
  std::memcpy(&bits, code, sizeof(bits));
  const bool is_data_processing = (bits & UINT32_C(0x1C000000)) == UINT32_C(0x10000000) || // immediate
                                  (bits & UINT32_C(0x0E000000)) == UINT32_C(0x0A000000);   // register
  const bool keeps_target = (bits & UINT32_C(0x7F800000)) == UINT32_C(0x72800000) || // movk
                            (bits & UINT32_C(0x7F800000)) == UINT32_C(0x33000000) || // bfm
                            (bits & UINT32_C(0x3FE00000)) == UINT32_C(0x3A400000);   // ccmp, ccmn
  if (!is_data_processing || keeps_target || (bits & 31u) != static_cast<uint32_t>(from_reg))
    return false;

  bits = (bits & ~UINT32_C(31)) | static_cast<uint32_t>(to_reg);
  std::memcpy(code, &bits, sizeof(bits));
  return true;
}

void CodeGenerator::EmitLoadDelayCheck()
{
  // Its size is LOAD_DELAY_CHECK_SIZE.
  m_emit->ldrb(GetHostReg32(RSCRATCH), a64::MemOperand(GetCPUPtrReg(), offsetof(State, load_delay_reg)));
  m_emit->cmp(GetHostReg32(RSCRATCH), static_cast<uint32_t>(Reg::count));
  m_emit->b(AddFarCodeLabel(), a64::ne);

  SwitchToFarCode();
  EmitLoadDelayEntry();
  SwitchToNearCode();
}

void CodeGenerator::EmitLoadDelayEntry()
{
  // The usual cases of CodeCache::FinishLoadDelay(), which knows only at run time what is known here already.
  const Instruction first = m_block->instructions.front().instruction;
  uint32_t reads, writes;
  if (GetInstructionRegisters(first, &reads, &writes))
  {
    const bool can_trap = CanInstructionTrap(first, m_block->key.user_mode) &&
                          (g_settings.cpu_recompiler_memory_exceptions || !IsMemoryLoadInstruction(first));
    const uint32_t interpreted = reads | (can_trap ? writes : 0);
    a64::Label interpret, value_not_seen;
    if (interpreted != 0)
    {
      m_emit->Mov(a64::w1, interpreted);
      m_emit->lsrv(a64::w1, a64::w1, GetHostReg32(RSCRATCH));
      m_emit->tbnz(a64::w1, 0, &interpret);
    }
    if (g_settings.gpu_pgxp_enable)
    {
      // A precise value is for the function.
      static_assert(static_cast<uint8_t>(PGXP::ValueState::Precise) == 2);
      m_emit->ldrb(a64::w1, a64::MemOperand(GetCPUPtrReg(), offsetof(State, pgxp.load_delay.state)));
      m_emit->tbnz(a64::w1, 1, &interpret);
      m_emit->Mov(a64::w2, static_cast<uint32_t>(Reg::count));
      m_emit->str(a64::w2, a64::MemOperand(GetCPUPtrReg(), offsetof(State, pgxp.load_delay.reg)));
    }
    if (writes != 0)
    {
      m_emit->cmp(GetHostReg32(RSCRATCH), static_cast<uint32_t>(__builtin_ctz(writes)));
      m_emit->b(&value_not_seen, a64::eq);
    }
    if (g_settings.gpu_pgxp_enable)
    {
      m_emit->lsl(a64::w2, GetHostReg32(RSCRATCH), 1);
      m_emit->Mov(a64::x3, 3);
      m_emit->lslv(a64::x3, a64::x3, a64::x2);
      m_emit->lslv(a64::x1, a64::x1, a64::x2);
      m_emit->bic(GetHostReg64(RPGXPSTATES), GetHostReg64(RPGXPSTATES), a64::x3);
      m_emit->orr(GetHostReg64(RPGXPSTATES), GetHostReg64(RPGXPSTATES), a64::x1);
    }
    m_emit->ldr(a64::w1, a64::MemOperand(GetCPUPtrReg(), offsetof(State, load_delay_value)));
    EmitCommitLoadDelay();
    m_emit->Bind(&value_not_seen);
    m_emit->Mov(a64::w1, static_cast<uint32_t>(Reg::count));
    m_emit->strb(a64::w1, a64::MemOperand(GetCPUPtrReg(), offsetof(State, load_delay_reg)));
    EmitBranch(GetCurrentNearCodePointer()); // behind the check
    m_emit->Bind(&interpret);
  }

  m_emit->Mov(GetHostReg64(RARG1), reinterpret_cast<uintptr_t>(m_block));
  EmitBranch(s_load_delay_entry);
}

void CodeGenerator::EmitReturnToDispatcher(uint32_t pc)
{
  m_emit->Mov(GetHostReg32(RSCRATCH), pc);
  m_emit->str(GetHostReg32(RSCRATCH), a64::MemOperand(GetCPUPtrReg(), offsetof(State, regs.pc)));
  EmitBranch(s_dispatcher_return_address);
}

void CodeGenerator::EmitStoreLoadAtBlockEnd(Reg reg, HostReg value)
{
  // The registers for the test of the branch are in use, but not the ones for arguments.
  m_emit->Mov(GetHostReg32(RARG1), static_cast<uint32_t>(reg));
  m_emit->strb(GetHostReg32(RARG1), a64::MemOperand(GetCPUPtrReg(), offsetof(State, load_delay_reg)));
  m_emit->str(GetHostReg32(value), a64::MemOperand(GetCPUPtrReg(), offsetof(State, load_delay_value)));
}

uint32_t CodeGenerator::GetWriteInstruction(Reg reg, HostReg value) const
{
  if (m_register_cache.IsPinned(reg))
  {
    // mov: orr wd, wzr, wm
    return UINT32_C(0x2A0003E0) | (static_cast<uint32_t>(value) << 16) |
           static_cast<uint32_t>(m_register_cache.GetPinnedHostRegister(reg));
  }

  // str wt, [xn, #offset]
  const uint32_t offset = State::GPRRegisterOffset(static_cast<uint32_t>(reg));
  static_assert(offsetof(State, regs) < 4096);
  return UINT32_C(0xB9000000) | ((offset / 4u) << 10) | (static_cast<uint32_t>(RCPUPTR) << 5) | static_cast<uint32_t>(value);
}

void CodeGenerator::EmitBlockExit(uint32_t pc, bool leaves_load_delay, void* host_branch_pc, const Value& load)
{
  CodeBlock::Exit exit;
  exit.pc = pc;
  exit.leaves_load_delay = leaves_load_delay;
  exit.host_branch_pc = host_branch_pc;
  if (load.IsInHostRegister())
  {
    exit.host_branch_pc = nullptr;
    exit.load.reg = m_register_cache.GetLoadDelayRegister();
    exit.load.host_pc = GetCurrentCodePointer();
    exit.load.host_store_pc = GetCurrentFarCodePointer();
    exit.load.write_instruction = GetWriteInstruction(exit.load.reg, load.host_reg);
    EmitBranch(exit.load.host_store_pc);
    EmitBranch(exit.load.host_store_pc); // becomes the jump to the block when the first one becomes the write

    SwitchToFarCode();
    EmitStoreLoadAtBlockEnd(exit.load.reg, load.host_reg);
    exit.host_pc = GetCurrentCodePointer();
    exit.host_resolve_pc = static_cast<uint8_t*>(exit.host_pc) + a64::kInstructionSize;
    EmitBranch(exit.host_resolve_pc);
  }
  else
  {
    exit.host_pc = GetCurrentCodePointer();
    exit.host_resolve_pc = GetCurrentFarCodePointer();
    EmitBranch(exit.host_resolve_pc);
    SwitchToFarCode();
  }

  EmitStorePinnedRegisters();
  m_emit->Mov(GetHostReg64(RARG1), reinterpret_cast<uintptr_t>(m_block));
  m_emit->Mov(GetHostReg32(RARG2), static_cast<uint32_t>(m_block->exits.size()));
  EmitCall(reinterpret_cast<const void*>(&Thunks::ResolveBranch));
  EmitLoadPinnedRegisters();
  exit.host_return_pc = GetCurrentCodePointer();
  EmitReturnToDispatcher(pc);
  SwitchToNearCode();

  m_block->exits.push_back(exit);
}

void CodeGenerator::EmitIndirectBlockEnd(const Value& target, bool leaves_load_delay)
{
  // Same as the dispatcher's main loop. A copy in every block that ends in an indirect jump lets the branch predictor
  // learn each of them separately, instead of all of them sharing the one jump in the dispatcher.
  EmitAddPendingCyclesAndTestEvents();
  m_emit->b(AddFarCodeLabel(), a64::ge);
  SwitchToFarCode();
  if (target.IsValid())
    m_emit->str(GetHostReg32(target), a64::MemOperand(GetHostReg64(RCPUPTR), offsetof(State, regs.pc)));
  EmitBranch(s_dispatcher_return_address);
  SwitchToNearCode();

  if (target.IsValid())
  {
    EmitBlockLookup(target.GetHostRegister(), leaves_load_delay);
  }
  else
  {
    m_emit->ldr(GetHostReg32(RSCRATCH), a64::MemOperand(GetHostReg64(RCPUPTR), offsetof(State, regs.pc)));
    EmitBlockLookup(RSCRATCH, leaves_load_delay);
  }
  EmitEndBlock(true, false);
}

void CodeGenerator::EmitBlockLookup(HostReg pc, bool leaves_load_delay)
{
  // x0 <- s_fast_map[pc >> 16], then go to x0[pc >> 2]. The table has the way in behind the check for a load delay. The PC
  // can be in any register but x0 and x17.
  m_emit->lsr(a64::w17, GetHostReg32(pc), 16);
  m_emit->lsr(a64::w1, GetHostReg32(pc), 2);
  EmitLoadGlobalAddress(RARG1, CodeCache::GetFastMapPointer());
  m_emit->ldr(a64::x0, a64::MemOperand(a64::x0, a64::x17, a64::LSL, 3));
  m_emit->ldr(a64::x0, a64::MemOperand(a64::x0, a64::x1, a64::LSL, 3));
  if (leaves_load_delay)
    m_emit->sub(a64::x0, a64::x0, LOAD_DELAY_CHECK_SIZE);
  m_emit->br(a64::x0);
}

void CodeGenerator::EmitStoreTicks()
{
  // x17 is vixl's own, so this can stand between the arguments of a call and the call.
  const a64::WRegister temp = a64::w17;
  m_emit->ldr(temp, a64::MemOperand(GetCPUPtrReg(), offsetof(State, downcount)));
  m_emit->add(temp, temp, GetHostReg32(RTICKS));
  m_emit->str(temp, a64::MemOperand(GetCPUPtrReg(), offsetof(State, pending_ticks)));
}

void CodeGenerator::EmitLoadTicks()
{
  // Not as a pair: one of them may have been written on its own just now, and many cores can't pass that on to a load of
  // both. They wait for the write instead.
  const a64::WRegister temp = a64::w17;
  m_emit->ldr(GetHostReg32(RTICKS), a64::MemOperand(GetCPUPtrReg(), offsetof(State, pending_ticks)));
  m_emit->ldr(temp, a64::MemOperand(GetCPUPtrReg(), offsetof(State, downcount)));
  m_emit->sub(GetHostReg32(RTICKS), GetHostReg32(RTICKS), temp);
}

void CodeGenerator::EmitAddTicks(TickCount ticks)
{
  if (ticks != 0)
    m_emit->Add(GetHostReg32(RTICKS), GetHostReg32(RTICKS), ticks);
}

void CodeGenerator::EmitAddTicks(const Value& ticks)
{
  m_emit->add(GetHostReg32(RTICKS), GetHostReg32(RTICKS), GetHostReg32(ticks));
}

void CodeGenerator::EmitClearDowncount()
{
  const a64::WRegister temp = a64::w17;
  m_emit->ldr(temp, a64::MemOperand(GetCPUPtrReg(), offsetof(State, downcount)));
  m_emit->add(GetHostReg32(RTICKS), GetHostReg32(RTICKS), temp);
  m_emit->str(a64::wzr, a64::MemOperand(GetCPUPtrReg(), offsetof(State, downcount)));

  // like SetDowncount(0)
  const a64::WRegister gte_done = GetHostReg32(RSCRATCH);
  m_emit->ldr(gte_done, a64::MemOperand(GetCPUPtrReg(), offsetof(State, gte_done_after_downcount)));
  m_emit->add(gte_done, gte_done, temp);
  m_emit->str(gte_done, a64::MemOperand(GetCPUPtrReg(), offsetof(State, gte_done_after_downcount)));
}

void CodeGenerator::EmitCallWithTicks(const void* ptr)
{
  EmitStoreTicks();
  EmitCall(ptr);
  EmitLoadTicks();
}

void CodeGenerator::EmitStoreGTECompletionTick()
{
  if (m_gte_done_cycle <= m_delayed_cycles_add)
    return;

  // Both are relative to the downcount.
  const a64::WRegister temp = a64::w17;
  m_emit->Add(temp, GetHostReg32(RTICKS), m_gte_done_cycle);
  m_emit->str(temp, a64::MemOperand(GetCPUPtrReg(), offsetof(State, gte_done_after_downcount)));
}

void CodeGenerator::EmitAddPendingCyclesAndTestEvents()
{
  EmitStoreGTECompletionTick();
  m_emit->Adds(GetHostReg32(RTICKS), GetHostReg32(RTICKS), m_delayed_cycles_add);
  m_gte_done_cycle = std::max<TickCount>(m_gte_done_cycle - m_delayed_cycles_add, 0);
  m_delayed_cycles_add = 0;
}

bool CodeGenerator::CanCompareUnlessEvent(Condition condition, const Value& rhs)
{
  // Whether a register is zero takes a single instruction already.
  if (condition == Condition::Equal || condition == Condition::NotEqual)
    return rhs.IsInHostRegister() || (rhs.IsConstant() && rhs.constant_value - 1 < 31);
  return (condition == Condition::LessEqual || condition == Condition::Greater) && rhs.HasConstantValue(0);
}

void* CodeGenerator::EmitCompareUnlessEvent(Condition condition, HostReg lhs, const Value& rhs, LabelType* taken,
                                            LabelType* event)
{
  // With an event the flags are those for which the condition isn't met. See InvertConditionalBranch().
  const bool is_met_by_zero = condition == Condition::Equal || condition == Condition::LessEqual;
  const a64::Operand operand = rhs.IsInHostRegister() ? a64::Operand(GetHostReg32(rhs)) :
                                                        a64::Operand(static_cast<int64_t>(rhs.constant_value));
  m_emit->ccmp(GetHostReg32(lhs), operand, is_met_by_zero ? a64::NoFlag : a64::ZFlag, a64::lt);
  EmitConditionalBranch(condition, false, taken);
  void* const branch_pc = static_cast<uint8_t*>(GetCurrentCodePointer()) - a64::kInstructionSize;
  m_emit->tbz(GetHostReg32(RTICKS), 31, event);
  return branch_pc;
}

void CodeGenerator::EmitCountdownSkip()
{
  // Two passes or more, so that the last ones before the event, which the skip leaves, don't call it again.
  a64::Label done;
  m_emit->Cmn(GetHostReg32(RTICKS), 2 * m_block->countdown_loop->ticks);
  m_emit->B(&done, a64::gt);
  EmitStorePinnedRegisters();
  EmitFunctionCall(nullptr, &Thunks::SkipCountdown,
                   Value::FromConstantPtr(static_cast<const CountdownLoop*>(m_block->countdown_loop.get())));
  m_emit->Bind(&done);
}

void CodeGenerator::EmitIdleLoopSkip(LabelType* exit_label)
{
  // The argument registers are free here.
  const a64::Register ticks = GetHostReg32(RTICKS);
  const a64::Register passes = GetHostReg32(RARG1);
  const a64::Register scratch = GetHostReg32(RSCRATCH);
  a64::Label not_idle;

  // The registers are all in their places by now, and the loop doesn't write these.
  for (const auto& [base, offset] : m_idle_loop.addresses)
  {
    EmitLoadGuestRegister(RSCRATCH, base);
    if (offset != 0)
      m_emit->Add(scratch, scratch, static_cast<int32_t>(offset));
    m_emit->Tst(scratch, UINT32_C(0x7F800000));
    m_emit->B(&not_idle, a64::ne);
  }

  // The loop would end at the first pass that reaches the downcount.
  m_emit->Mov(passes, m_idle_loop.ticks - 1);
  m_emit->sub(passes, passes, ticks);
  m_emit->Mov(scratch, m_idle_loop.ticks);
  m_emit->udiv(passes, passes, scratch);
  m_emit->madd(ticks, passes, scratch, ticks);
#ifndef NDEBUG
  m_emit->mul(passes, passes, scratch);
  EmitLoadGlobalAddress(RSCRATCH, DebugStats::GetCounter(DebugStats::Counter::IdleTicksSkipped));
  m_emit->ldr(GetHostReg32(RARG2), a64::MemOperand(GetHostReg64(RSCRATCH)));
  m_emit->add(GetHostReg32(RARG2), GetHostReg32(RARG2), passes);
  m_emit->str(GetHostReg32(RARG2), a64::MemOperand(GetHostReg64(RSCRATCH)));
#endif
  m_emit->B(exit_label);

  m_emit->Bind(&not_idle);
}

void CodeGenerator::EmitExceptionExit()
{
  // ensure all unflushed registers are written back
  m_register_cache.FlushAllGuestRegisters(false, false);

  // the interpreter load delay might have its own value, but we'll overwrite it here anyway
  // technically RaiseException() and FlushPipeline() have already been called, but that should be okay
  m_register_cache.FlushLoadDelay(false);

  EmitBranch(s_dispatcher_return_address);
}

void CodeGenerator::EmitExceptionExitOnBool(const Value& value)
{
  m_register_cache.PushState();

  // TODO: This is... not great.
  m_emit->Cbnz(GetHostReg64(value.host_reg), AddFarCodeLabel());

  SwitchToFarCode();
  EmitExceptionExit();
  SwitchToNearCode();

  m_register_cache.PopState();
}

void CodeGenerator::FinalizeBlock(CodeBlock::HostCodePointer* out_host_code, uint32_t* out_host_code_size)
{
  m_near_emitter.FinalizeCode();
  m_far_emitter.FinalizeCode();

  *out_host_code = reinterpret_cast<CodeBlock::HostCodePointer>(m_code_buffer->GetFreeCodePointer());
  *out_host_code_size = static_cast<uint32_t>(m_near_emitter.GetSizeOfCodeGenerated());

  m_code_buffer->CommitCode(static_cast<uint32_t>(m_near_emitter.GetSizeOfCodeGenerated()));
  m_code_buffer->CommitFarCode(static_cast<uint32_t>(m_far_emitter.GetSizeOfCodeGenerated()));

  m_near_emitter.Reset();
  m_far_emitter.Reset();
}

void CodeGenerator::EmitSignExtend(HostReg to_reg, RegSize to_size, HostReg from_reg, RegSize from_size)
{
  switch (to_size)
  {
    case RegSize_16:
    {
      switch (from_size)
      {
        case RegSize_8:
          m_emit->sxtb(GetHostReg16(to_reg), GetHostReg8(from_reg));
          m_emit->and_(GetHostReg16(to_reg), GetHostReg16(to_reg), 0xFFFF);
          return;
      }
    }
    break;

    case RegSize_32:
    {
      switch (from_size)
      {
        case RegSize_8:
          m_emit->sxtb(GetHostReg32(to_reg), GetHostReg8(from_reg));
          return;
        case RegSize_16:
          m_emit->sxth(GetHostReg32(to_reg), GetHostReg16(from_reg));
          return;
      }
    }
    break;
  }
}

void CodeGenerator::EmitZeroExtend(HostReg to_reg, RegSize to_size, HostReg from_reg, RegSize from_size)
{
  switch (to_size)
  {
    case RegSize_16:
    {
      switch (from_size)
      {
        case RegSize_8:
          m_emit->and_(GetHostReg16(to_reg), GetHostReg8(from_reg), 0xFF);
          return;
      }
    }
    break;

    case RegSize_32:
    {
      switch (from_size)
      {
        case RegSize_8:
          m_emit->and_(GetHostReg32(to_reg), GetHostReg8(from_reg), 0xFF);
          return;
        case RegSize_16:
          m_emit->and_(GetHostReg32(to_reg), GetHostReg16(from_reg), 0xFFFF);
          return;
      }
    }
    break;
  }
}

void CodeGenerator::EmitCopyValue(HostReg to_reg, const Value& value)
{
  if (!value.IsConstant() && to_reg == value.host_reg)
    return;

  switch (value.size)
  {
    case RegSize_8:
    case RegSize_16:
    case RegSize_32:
    {
      if (value.IsConstant())
        m_emit->Mov(GetHostReg32(to_reg), value.constant_value);
      else
        m_emit->Mov(GetHostReg32(to_reg), GetHostReg32(value.host_reg));
    }
    break;

    case RegSize_64:
    {
      if (value.IsConstant())
        m_emit->Mov(GetHostReg64(to_reg), value.constant_value);
      else
        m_emit->Mov(GetHostReg64(to_reg), GetHostReg64(value.host_reg));
    }
    break;

    default:
      break;
  }
}

void CodeGenerator::EmitAdd(HostReg to_reg, HostReg from_reg, const Value& value, bool set_flags)
{
  // if it's in a host register already, this is easy
  if (value.IsInHostRegister())
  {
    if (value.size < RegSize_64)
    {
      if (set_flags)
        m_emit->adds(GetHostReg32(to_reg), GetHostReg32(from_reg), GetHostReg32(value.host_reg));
      else
        m_emit->add(GetHostReg32(to_reg), GetHostReg32(from_reg), GetHostReg32(value.host_reg));
    }
    else
    {
      if (set_flags)
        m_emit->adds(GetHostReg64(to_reg), GetHostReg64(from_reg), GetHostReg64(value.host_reg));
      else
        m_emit->add(GetHostReg64(to_reg), GetHostReg64(from_reg), GetHostReg64(value.host_reg));
    }

    return;
  }

  // do we need temporary storage for the constant, if it won't fit in an immediate?
  const int64_t constant_value = value.GetS64ConstantValue();
  if (a64::Assembler::IsImmAddSub(constant_value))
  {
    if (value.size < RegSize_64)
    {
      if (set_flags)
        m_emit->adds(GetHostReg32(to_reg), GetHostReg32(from_reg), constant_value);
      else
        m_emit->add(GetHostReg32(to_reg), GetHostReg32(from_reg), constant_value);
    }
    else
    {
      if (set_flags)
        m_emit->adds(GetHostReg64(to_reg), GetHostReg64(from_reg), constant_value);
      else
        m_emit->add(GetHostReg64(to_reg), GetHostReg64(from_reg), constant_value);
    }

    return;
  }
  else if (constant_value < 0 && constant_value > std::numeric_limits<int64_t>::min() &&
           a64::Assembler::IsImmAddSub(-constant_value))
  {
    if (value.size < RegSize_64)
    {
      if (set_flags)
        m_emit->subs(GetHostReg32(to_reg), GetHostReg32(from_reg), -constant_value);
      else
        m_emit->sub(GetHostReg32(to_reg), GetHostReg32(from_reg), -constant_value);
    }
    else
    {
      if (set_flags)
        m_emit->subs(GetHostReg64(to_reg), GetHostReg64(from_reg), -constant_value);
      else
        m_emit->sub(GetHostReg64(to_reg), GetHostReg64(from_reg), -constant_value);
    }

    return;
  }

  // need a temporary
  Value temp_value(Value::FromHostReg(&m_register_cache, RSCRATCH, value.size));
  if (value.size < RegSize_64)
    m_emit->Mov(GetHostReg32(temp_value.host_reg), constant_value);
  else
    m_emit->Mov(GetHostReg64(temp_value.host_reg), constant_value);
  EmitAdd(to_reg, from_reg, temp_value, set_flags);
}

void CodeGenerator::EmitSub(HostReg to_reg, HostReg from_reg, const Value& value, bool set_flags)
{
  // if it's in a host register already, this is easy
  if (value.IsInHostRegister())
  {
    if (value.size < RegSize_64)
    {
      if (set_flags)
        m_emit->subs(GetHostReg32(to_reg), GetHostReg32(from_reg), GetHostReg32(value.host_reg));
      else
        m_emit->sub(GetHostReg32(to_reg), GetHostReg32(from_reg), GetHostReg32(value.host_reg));
    }
    else
    {
      if (set_flags)
        m_emit->subs(GetHostReg64(to_reg), GetHostReg64(from_reg), GetHostReg64(value.host_reg));
      else
        m_emit->sub(GetHostReg64(to_reg), GetHostReg64(from_reg), GetHostReg64(value.host_reg));
    }

    return;
  }

  // do we need temporary storage for the constant, if it won't fit in an immediate?
  const int64_t constant_value = value.GetS64ConstantValue();
  if (a64::Assembler::IsImmAddSub(constant_value))
  {
    if (value.size < RegSize_64)
    {
      if (set_flags)
        m_emit->subs(GetHostReg32(to_reg), GetHostReg32(from_reg), constant_value);
      else
        m_emit->sub(GetHostReg32(to_reg), GetHostReg32(from_reg), constant_value);
    }
    else
    {
      if (set_flags)
        m_emit->subs(GetHostReg64(to_reg), GetHostReg64(from_reg), constant_value);
      else
        m_emit->sub(GetHostReg64(to_reg), GetHostReg64(from_reg), constant_value);
    }

    return;
  }
  else if (constant_value < 0 && constant_value > std::numeric_limits<int64_t>::min() &&
           a64::Assembler::IsImmAddSub(-constant_value))
  {
    if (value.size < RegSize_64)
    {
      if (set_flags)
        m_emit->adds(GetHostReg32(to_reg), GetHostReg32(from_reg), -constant_value);
      else
        m_emit->add(GetHostReg32(to_reg), GetHostReg32(from_reg), -constant_value);
    }
    else
    {
      if (set_flags)
        m_emit->adds(GetHostReg64(to_reg), GetHostReg64(from_reg), -constant_value);
      else
        m_emit->add(GetHostReg64(to_reg), GetHostReg64(from_reg), -constant_value);
    }

    return;
  }

  // need a temporary
  Value temp_value(Value::FromHostReg(&m_register_cache, RSCRATCH, value.size));
  if (value.size < RegSize_64)
    m_emit->Mov(GetHostReg32(temp_value.host_reg), constant_value);
  else
    m_emit->Mov(GetHostReg64(temp_value.host_reg), constant_value);
  EmitSub(to_reg, from_reg, temp_value, set_flags);
}

void CodeGenerator::EmitCmp(HostReg to_reg, const Value& value)
{
  // if it's in a host register already, this is easy
  if (value.IsInHostRegister())
  {
    if (value.size < RegSize_64)
      m_emit->cmp(GetHostReg32(to_reg), GetHostReg32(value.host_reg));
    else
      m_emit->cmp(GetHostReg64(to_reg), GetHostReg64(value.host_reg));

    return;
  }

  // do we need temporary storage for the constant, if it won't fit in an immediate?
  const int64_t constant_value = value.GetS64ConstantValue();
  if (constant_value >= 0)
  {
    if (a64::Assembler::IsImmAddSub(constant_value))
    {
      if (value.size < RegSize_64)
        m_emit->cmp(GetHostReg32(to_reg), constant_value);
      else
        m_emit->cmp(GetHostReg64(to_reg), constant_value);

      return;
    }
  }
  else
  {
    if (a64::Assembler::IsImmAddSub(-constant_value))
    {
      if (value.size < RegSize_64)
        m_emit->cmn(GetHostReg32(to_reg), -constant_value);
      else
        m_emit->cmn(GetHostReg64(to_reg), -constant_value);

      return;
    }
  }

  // need a temporary
  Value temp_value(Value::FromHostReg(&m_register_cache, RSCRATCH, value.size));
  if (value.size < RegSize_64)
    m_emit->Mov(GetHostReg32(temp_value.host_reg), constant_value);
  else
    m_emit->Mov(GetHostReg64(temp_value.host_reg), constant_value);
  EmitCmp(to_reg, temp_value);
}

void CodeGenerator::EmitMul(HostReg to_reg_hi, HostReg to_reg_lo, const Value& lhs, const Value& rhs,
                            bool signed_multiply)
{
  Value lhs_in_reg = GetValueInHostRegister(lhs);
  Value rhs_in_reg = GetValueInHostRegister(rhs);

  if (lhs.size < RegSize_64)
  {
    if (signed_multiply)
    {
      m_emit->smull(GetHostReg64(to_reg_lo), GetHostReg32(lhs_in_reg.host_reg), GetHostReg32(rhs_in_reg.host_reg));
      m_emit->asr(GetHostReg64(to_reg_hi), GetHostReg64(to_reg_lo), 32);
    }
    else
    {
      m_emit->umull(GetHostReg64(to_reg_lo), GetHostReg32(lhs_in_reg.host_reg), GetHostReg32(rhs_in_reg.host_reg));
      m_emit->lsr(GetHostReg64(to_reg_hi), GetHostReg64(to_reg_lo), 32);
    }
  }
}

void CodeGenerator::EmitDiv(HostReg to_reg_quotient, HostReg to_reg_remainder, HostReg num, HostReg denom, RegSize size,
                            bool signed_divide)
{
  // only 32-bit supported for now..

  Value quotient_value;
  if (to_reg_quotient == HostReg_Count)
    quotient_value = Value::FromHostReg(&m_register_cache, RSCRATCH, size);
  else
    quotient_value.SetHostReg(&m_register_cache, to_reg_quotient, size);

  if (signed_divide)
  {
    m_emit->sdiv(GetHostReg32(quotient_value), GetHostReg32(num), GetHostReg32(denom));
    if (to_reg_remainder != HostReg_Count)
    {
      m_emit->msub(GetHostReg32(to_reg_remainder), GetHostReg32(quotient_value), GetHostReg32(denom),
                   GetHostReg32(num));
    }
  }
  else
  {
    m_emit->udiv(GetHostReg32(quotient_value), GetHostReg32(num), GetHostReg32(denom));
    if (to_reg_remainder != HostReg_Count)
    {
      m_emit->msub(GetHostReg32(to_reg_remainder), GetHostReg32(quotient_value), GetHostReg32(denom),
                   GetHostReg32(num));
    }
  }
}

void CodeGenerator::EmitShl(HostReg to_reg, HostReg from_reg, RegSize size, const Value& amount_value,
                            bool assume_amount_masked /* = true */)
{
  switch (size)
  {
    case RegSize_8:
    case RegSize_16:
    case RegSize_32:
    {
      if (amount_value.IsConstant())
        m_emit->lsl(GetHostReg32(to_reg), GetHostReg32(from_reg), amount_value.constant_value & 0x1F);
      else
        m_emit->lslv(GetHostReg32(to_reg), GetHostReg32(from_reg), GetHostReg32(amount_value));

      if (size == RegSize_8)
        m_emit->and_(GetHostReg32(to_reg), GetHostReg32(to_reg), 0xFF);
      else if (size == RegSize_16)
        m_emit->and_(GetHostReg32(to_reg), GetHostReg32(to_reg), 0xFFFF);
    }
    break;

    case RegSize_64:
    {
      if (amount_value.IsConstant())
        m_emit->lsl(GetHostReg64(to_reg), GetHostReg64(from_reg), amount_value.constant_value & 0x3F);
      else
        m_emit->lslv(GetHostReg64(to_reg), GetHostReg64(from_reg), GetHostReg64(amount_value));
    }
    break;
  }
}

void CodeGenerator::EmitShr(HostReg to_reg, HostReg from_reg, RegSize size, const Value& amount_value,
                            bool assume_amount_masked /* = true */)
{
  switch (size)
  {
    case RegSize_8:
    case RegSize_16:
    case RegSize_32:
    {
      if (amount_value.IsConstant())
        m_emit->lsr(GetHostReg32(to_reg), GetHostReg32(from_reg), amount_value.constant_value & 0x1F);
      else
        m_emit->lsrv(GetHostReg32(to_reg), GetHostReg32(from_reg), GetHostReg32(amount_value));

      if (size == RegSize_8)
        m_emit->and_(GetHostReg32(to_reg), GetHostReg32(to_reg), 0xFF);
      else if (size == RegSize_16)
        m_emit->and_(GetHostReg32(to_reg), GetHostReg32(to_reg), 0xFFFF);
    }
    break;

    case RegSize_64:
    {
      if (amount_value.IsConstant())
        m_emit->lsr(GetHostReg64(to_reg), GetHostReg64(from_reg), amount_value.constant_value & 0x3F);
      else
        m_emit->lsrv(GetHostReg64(to_reg), GetHostReg64(from_reg), GetHostReg64(amount_value));
    }
    break;
  }
}

void CodeGenerator::EmitSar(HostReg to_reg, HostReg from_reg, RegSize size, const Value& amount_value,
                            bool assume_amount_masked /* = true */)
{
  switch (size)
  {
    case RegSize_8:
    case RegSize_16:
    case RegSize_32:
    {
      if (amount_value.IsConstant())
        m_emit->asr(GetHostReg32(to_reg), GetHostReg32(from_reg), amount_value.constant_value & 0x1F);
      else
        m_emit->asrv(GetHostReg32(to_reg), GetHostReg32(from_reg), GetHostReg32(amount_value));

      if (size == RegSize_8)
        m_emit->and_(GetHostReg32(to_reg), GetHostReg32(to_reg), 0xFF);
      else if (size == RegSize_16)
        m_emit->and_(GetHostReg32(to_reg), GetHostReg32(to_reg), 0xFFFF);
    }
    break;

    case RegSize_64:
    {
      if (amount_value.IsConstant())
        m_emit->asr(GetHostReg64(to_reg), GetHostReg64(from_reg), amount_value.constant_value & 0x3F);
      else
        m_emit->asrv(GetHostReg64(to_reg), GetHostReg64(from_reg), GetHostReg64(amount_value));
    }
    break;
  }
}

static bool CanFitInBitwiseImmediate(const Value& value)
{
  const unsigned reg_size = (value.size < RegSize_64) ? 32 : 64;
  unsigned n, imm_s, imm_r;
  return a64::Assembler::IsImmLogical(int64_t(value.constant_value), reg_size, &n, &imm_s, &imm_r);
}

void CodeGenerator::EmitAnd(HostReg to_reg, HostReg from_reg, const Value& value)
{
  // if it's in a host register already, this is easy
  if (value.IsInHostRegister())
  {
    if (value.size < RegSize_64)
      m_emit->and_(GetHostReg32(to_reg), GetHostReg32(from_reg), GetHostReg32(value.host_reg));
    else
      m_emit->and_(GetHostReg64(to_reg), GetHostReg64(from_reg), GetHostReg64(value.host_reg));

    return;
  }

  // do we need temporary storage for the constant, if it won't fit in an immediate?
  if (CanFitInBitwiseImmediate(value))
  {
    if (value.size < RegSize_64)
      m_emit->and_(GetHostReg32(to_reg), GetHostReg32(from_reg), int64_t(value.constant_value));
    else
      m_emit->and_(GetHostReg64(to_reg), GetHostReg64(from_reg), int64_t(value.constant_value));

    return;
  }

  // need a temporary
  Value temp_value(Value::FromHostReg(&m_register_cache, RSCRATCH, value.size));
  if (value.size < RegSize_64)
    m_emit->Mov(GetHostReg32(temp_value.host_reg), int64_t(value.constant_value));
  else
    m_emit->Mov(GetHostReg64(temp_value.host_reg), int64_t(value.constant_value));
  EmitAnd(to_reg, from_reg, temp_value);
}

void CodeGenerator::EmitOr(HostReg to_reg, HostReg from_reg, const Value& value)
{
  // if it's in a host register already, this is easy
  if (value.IsInHostRegister())
  {
    if (value.size < RegSize_64)
      m_emit->orr(GetHostReg32(to_reg), GetHostReg32(from_reg), GetHostReg32(value.host_reg));
    else
      m_emit->orr(GetHostReg64(to_reg), GetHostReg64(from_reg), GetHostReg64(value.host_reg));

    return;
  }

  // do we need temporary storage for the constant, if it won't fit in an immediate?
  if (CanFitInBitwiseImmediate(value))
  {
    if (value.size < RegSize_64)
      m_emit->orr(GetHostReg32(to_reg), GetHostReg32(from_reg), int64_t(value.constant_value));
    else
      m_emit->orr(GetHostReg64(to_reg), GetHostReg64(from_reg), int64_t(value.constant_value));

    return;
  }

  // need a temporary
  Value temp_value(Value::FromHostReg(&m_register_cache, RSCRATCH, value.size));
  if (value.size < RegSize_64)
    m_emit->Mov(GetHostReg32(temp_value.host_reg), int64_t(value.constant_value));
  else
    m_emit->Mov(GetHostReg64(temp_value.host_reg), int64_t(value.constant_value));
  EmitOr(to_reg, from_reg, temp_value);
}

void CodeGenerator::EmitXor(HostReg to_reg, HostReg from_reg, const Value& value)
{
  // if it's in a host register already, this is easy
  if (value.IsInHostRegister())
  {
    if (value.size < RegSize_64)
      m_emit->eor(GetHostReg32(to_reg), GetHostReg32(from_reg), GetHostReg32(value.host_reg));
    else
      m_emit->eor(GetHostReg64(to_reg), GetHostReg64(from_reg), GetHostReg64(value.host_reg));

    return;
  }

  // do we need temporary storage for the constant, if it won't fit in an immediate?
  if (CanFitInBitwiseImmediate(value))
  {
    if (value.size < RegSize_64)
      m_emit->eor(GetHostReg32(to_reg), GetHostReg32(from_reg), int64_t(value.constant_value));
    else
      m_emit->eor(GetHostReg64(to_reg), GetHostReg64(from_reg), int64_t(value.constant_value));

    return;
  }

  // need a temporary
  Value temp_value(Value::FromHostReg(&m_register_cache, RSCRATCH, value.size));
  if (value.size < RegSize_64)
    m_emit->Mov(GetHostReg32(temp_value.host_reg), int64_t(value.constant_value));
  else
    m_emit->Mov(GetHostReg64(temp_value.host_reg), int64_t(value.constant_value));
  EmitXor(to_reg, from_reg, temp_value);
}

void CodeGenerator::EmitTest(HostReg to_reg, const Value& value)
{
  // if it's in a host register already, this is easy
  if (value.IsInHostRegister())
  {
    if (value.size < RegSize_64)
      m_emit->tst(GetHostReg32(to_reg), GetHostReg32(value.host_reg));
    else
      m_emit->tst(GetHostReg64(to_reg), GetHostReg64(value.host_reg));

    return;
  }

  // do we need temporary storage for the constant, if it won't fit in an immediate?
  if (CanFitInBitwiseImmediate(value))
  {
    if (value.size < RegSize_64)
      m_emit->tst(GetHostReg32(to_reg), int64_t(value.constant_value));
    else
      m_emit->tst(GetHostReg64(to_reg), int64_t(value.constant_value));

    return;
  }

  // need a temporary
  Value temp_value(Value::FromHostReg(&m_register_cache, RSCRATCH, value.size));
  if (value.size < RegSize_64)
    m_emit->Mov(GetHostReg32(temp_value.host_reg), int64_t(value.constant_value));
  else
    m_emit->Mov(GetHostReg64(temp_value.host_reg), int64_t(value.constant_value));
  EmitTest(to_reg, temp_value);
}

void CodeGenerator::EmitMergeLeftRight(Instruction instruction, HostReg mem, const Value& base, const Value& reg)
{
  const a64::WRegister mem_reg = GetHostReg32(mem);
  const Value reg_value = GetValueInHostRegister(reg);
  const a64::WRegister reg_reg = GetHostReg32(reg_value);
  const a64::WRegister shift = GetHostReg32(RARG1), other = GetHostReg32(RARG2);
  const uint32_t offset = instruction.i.imm_sext32();

  // The bit in the word where the byte of the address starts. Shifts take only the low five bits of it.
  if (base.IsConstant())
  {
    m_emit->Mov(shift, static_cast<uint32_t>(base.constant_value + offset) << 3);
  }
  else
  {
    m_emit->lsl(shift, GetHostReg32(base.host_reg), 3);
    if ((offset & 3u) != 0)
      m_emit->add(shift, shift, (offset & 3u) << 3);
  }

  // 24 - shift is shift ^ 24.
  switch (instruction.op)
  {
    case InstructionOp::lwl:
      // (reg & (0x00FFFFFF >> shift)) | (mem << (24 - shift))
      m_emit->Mov(other, UINT32_C(0x00FFFFFF));
      m_emit->lsrv(other, other, shift);
      m_emit->and_(other, reg_reg, other);
      m_emit->eor(shift, shift, 24);
      m_emit->lslv(mem_reg, mem_reg, shift);
      break;

    case InstructionOp::lwr:
      // (reg & (0xFFFFFF00 << (24 - shift))) | (mem >> shift)
      m_emit->lsrv(mem_reg, mem_reg, shift);
      m_emit->eor(shift, shift, 24);
      m_emit->Mov(other, UINT32_C(0xFFFFFF00));
      m_emit->lslv(other, other, shift);
      m_emit->and_(other, reg_reg, other);
      break;

    case InstructionOp::swl:
      // (mem & (0xFFFFFF00 << shift)) | (reg >> (24 - shift))
      m_emit->Mov(other, UINT32_C(0xFFFFFF00));
      m_emit->lslv(other, other, shift);
      m_emit->and_(mem_reg, mem_reg, other);
      m_emit->eor(shift, shift, 24);
      m_emit->lsrv(other, reg_reg, shift);
      break;

    default:
      // swr: (mem & (0x00FFFFFF >> (24 - shift))) | (reg << shift)
      m_emit->lslv(other, reg_reg, shift);
      m_emit->eor(shift, shift, 24);
      m_emit->Mov(GetHostReg32(RARG3), UINT32_C(0x00FFFFFF));
      m_emit->lsrv(GetHostReg32(RARG3), GetHostReg32(RARG3), shift);
      m_emit->and_(mem_reg, mem_reg, GetHostReg32(RARG3));
      break;
  }
  m_emit->orr(mem_reg, mem_reg, other);
}

void CodeGenerator::EmitNot(HostReg to_reg, HostReg from_reg, RegSize size)
{
  switch (size)
  {
    case RegSize_8:
      m_emit->mvn(GetHostReg8(to_reg), GetHostReg8(from_reg));
      m_emit->and_(GetHostReg8(to_reg), GetHostReg8(to_reg), 0xFF);
      break;

    case RegSize_16:
      m_emit->mvn(GetHostReg16(to_reg), GetHostReg16(from_reg));
      m_emit->and_(GetHostReg16(to_reg), GetHostReg16(to_reg), 0xFFFF);
      break;

    case RegSize_32:
      m_emit->mvn(GetHostReg32(to_reg), GetHostReg32(from_reg));
      break;

    case RegSize_64:
      m_emit->mvn(GetHostReg64(to_reg), GetHostReg64(from_reg));
      break;

    default:
      break;
  }
}

void CodeGenerator::EmitCountLeadingSignBits(HostReg to_reg, HostReg from_reg)
{
  m_emit->cls(GetHostReg32(to_reg), GetHostReg32(from_reg));
  m_emit->add(GetHostReg32(to_reg), GetHostReg32(to_reg), 1);
}

static a64::MemOperand GetPGXPGTEState(uint32_t reg, bool control)
{
  return a64::MemOperand(GetCPUPtrReg(),
                         (control ? offsetof(State, pgxp.gte_control_states) : offsetof(State, pgxp.gte_data_states)) +
                           ((!control && reg == 15) ? 14 : reg));
}

void CodeGenerator::EmitGTECommand(const GTE::Instruction inst, GTE::InstructionImpl func)
{
  const Value bits = Value::FromConstantU32(inst.bits);
  const bool is_nclip = (inst.command == 0x06), is_avsz3 = (inst.command == 0x2D), is_avsz4 = (inst.command == 0x2E);
  const bool pgxp = g_settings.gpu_pgxp_enable;
  if ((!is_nclip && !is_avsz3 && !is_avsz4) || (is_nclip && pgxp && g_settings.gpu_pgxp_culling))
  {
    m_call_uses_ticks = false;
    EmitFunctionCall(nullptr, func, bits);
    m_call_uses_ticks = true;
    return;
  }

  // The short commands are done here as long as they give no flags. The function does everything again otherwise. The
  // registers for arguments are free between instructions.
  const auto gte = [](uint32_t index) { return a64::MemOperand(GetCPUPtrReg(), State::GTERegisterOffset(index)); };
  const a64::XRegister result = GetHostReg64(RSCRATCH);
  if (is_nclip)
  {
    // MAC0 = SX0 * (SY1 - SY2) + SX1 * (SY2 - SY0) + SX2 * (SY0 - SY1)
    const a64::WRegister xy0 = a64::w0, xy1 = a64::w1, xy2 = a64::w2, dy = a64::w3;
    m_pgxp_state_base = Reg::count;
    m_emit->Ldr(xy0, gte(12));
    m_emit->Ldr(xy1, gte(13));
    m_emit->Ldr(xy2, gte(14));
    m_emit->asr(dy, xy1, 16);
    m_emit->sub(dy, dy, a64::Operand(xy2, a64::ASR, 16));
    m_emit->sxth(result.W(), xy0);
    m_emit->smull(result, result.W(), dy);
    m_emit->asr(xy0, xy0, 16);
    m_emit->sub(dy, xy0, a64::Operand(xy1, a64::ASR, 16));
    m_emit->sub(xy0, xy0, a64::Operand(xy2, a64::ASR, 16));
    m_emit->sxth(xy1, xy1);
    m_emit->smsubl(result, xy1, xy0, result);
    m_emit->sxth(xy2, xy2);
    m_emit->smaddl(result, xy2, dy, result);
    m_emit->cmp(result, a64::Operand(result.W(), a64::SXTW));
    m_emit->B(AddFarCodeLabel(), a64::ne);
  }
  else
  {
    // MAC0 = ZSF3 * (SZ1 + SZ2 + SZ3) or ZSF4 * (SZ0 + SZ1 + SZ2 + SZ3), OTZ = MAC0 / 1000h
    m_emit->Ldr(a64::w0, gte(17));
    m_emit->Ldr(a64::w1, gte(18));
    m_emit->Ldr(a64::w2, gte(19));
    m_emit->add(a64::w0, a64::w0, a64::w1);
    m_emit->add(a64::w0, a64::w0, a64::w2);
    if (is_avsz4)
    {
      m_emit->Ldr(a64::w1, gte(16));
      m_emit->add(a64::w0, a64::w0, a64::w1);
    }
    m_emit->Ldrsh(a64::w1, gte(is_avsz4 ? 62 : 61));
    m_emit->smull(result, a64::w0, a64::w1);
    m_emit->lsr(a64::x0, result, 28);
    m_emit->Cbnz(a64::x0, AddFarCodeLabel());
  }

  m_emit->Str(result.W(), gte(24));
  if (!is_nclip)
  {
    m_emit->lsr(a64::w0, result.W(), 12);
    m_emit->Str(a64::w0, gte(7));
    if (pgxp)
      m_emit->Strb(a64::wzr, GetPGXPGTEState(7, false));
  }
  if (pgxp)
    m_emit->Strb(a64::wzr, GetPGXPGTEState(24, false));
  m_emit->Str(a64::wzr, gte(63));

  SwitchToFarCode();
  m_call_uses_ticks = false;
  EmitFunctionCall(nullptr, func, bits);
  m_call_uses_ticks = true;
  EmitReturnFromFarCode();
  SwitchToNearCode();
}

void CodeGenerator::EmitReadGTEColor(HostReg to_reg)
{
  // IR1 to IR3 divided by 80h and limited to five bits each, as in GTE::ReadRegister().
  const a64::VRegister color = a64::v0.V4S(), limit = a64::v1.V4S();
  const a64::WRegister to = GetHostReg32(to_reg), part = GetHostReg32(RSCRATCH);
  m_emit->Ldr(a64::q0, a64::MemOperand(GetCPUPtrReg(), State::GTERegisterOffset(9)));
  m_emit->sshr(color, color, 7);
  m_emit->movi(limit, 0);
  m_emit->smax(color, color, limit);
  m_emit->movi(limit, 0x1F);
  m_emit->smin(color, color, limit);
  m_emit->umov(to, color, 0);
  m_emit->umov(part, color, 1);
  m_emit->orr(to, to, a64::Operand(part, a64::LSL, 5));
  m_emit->umov(part, color, 2);
  m_emit->orr(to, to, a64::Operand(part, a64::LSL, 10));
}

void CodeGenerator::EmitSetConditionResult(HostReg to_reg, RegSize to_size, Condition condition)
{
  if (condition == Condition::Always)
  {
    if (to_size < RegSize_64)
      m_emit->Mov(GetHostReg32(to_reg), 1);
    else
      m_emit->Mov(GetHostReg64(to_reg), 1);

    return;
  }

  a64::Condition acond;
  switch (condition)
  {
    case Condition::NotEqual:
      acond = a64::ne;
      break;

    case Condition::Equal:
      acond = a64::eq;
      break;

    case Condition::Overflow:
      acond = a64::vs;
      break;

    case Condition::Greater:
      acond = a64::gt;
      break;

    case Condition::GreaterEqual:
      acond = a64::ge;
      break;

    case Condition::Less:
      acond = a64::lt;
      break;

    case Condition::LessEqual:
      acond = a64::le;
      break;

    case Condition::Negative:
      acond = a64::mi;
      break;

    case Condition::PositiveOrZero:
      acond = a64::pl;
      break;

    case Condition::Above:
      acond = a64::hi;
      break;

    case Condition::AboveEqual:
      acond = a64::cs;
      break;

    case Condition::Below:
      acond = a64::cc;
      break;

    case Condition::BelowEqual:
      acond = a64::ls;
      break;

    default:
      return;
  }

  if (to_size < RegSize_64)
    m_emit->cset(GetHostReg32(to_reg), acond);
  else
    m_emit->cset(GetHostReg64(to_reg), acond);
}

uint32_t CodeGenerator::PrepareStackForCall()
{
  m_register_cache.PushCallerSavedRegisters();
  return 0;
}

void CodeGenerator::RestoreStackAfterCall(uint32_t adjust_size)
{
  m_register_cache.PopCallerSavedRegisters();
}

void CodeGenerator::EmitCall(const void* ptr)
{
  if (m_emit == &m_near_emitter)
    m_pgxp_state_base = Reg::count;

  const int64_t displacement = GetPCDisplacement(GetCurrentCodePointer(), ptr);
  const bool use_blr = !vixl::IsInt26(displacement);
  if (use_blr)
  {
    m_emit->Mov(GetHostReg64(RSCRATCH), reinterpret_cast<uintptr_t>(ptr));
    m_emit->Blr(GetHostReg64(RSCRATCH));
  }
  else
  {
    m_emit->bl(displacement);
  }
}

void CodeGenerator::EmitFunctionCallPtr(Value* return_value, const void* ptr)
{
  if (return_value)
    return_value->Discard();

  // shadow space allocate
  const uint32_t adjust_size = PrepareStackForCall();

  // actually call the function
  if (m_call_uses_ticks)
    EmitCallWithTicks(ptr);
  else
    EmitCall(ptr);

  // shadow space release
  RestoreStackAfterCall(adjust_size);

  // copy out return value if requested
  if (return_value)
  {
    return_value->Undiscard();
    EmitCopyValue(return_value->GetHostRegister(), Value::FromHostReg(&m_register_cache, RRETURN, return_value->size));
  }
}

void CodeGenerator::EmitFunctionCallPtr(Value* return_value, const void* ptr, const Value& arg1)
{
  if (return_value)
    return_value->Discard();

  // shadow space allocate
  const uint32_t adjust_size = PrepareStackForCall();

  // push arguments
  EmitCopyValue(RARG1, arg1);

  // actually call the function
  if (m_call_uses_ticks)
    EmitCallWithTicks(ptr);
  else
    EmitCall(ptr);

  // shadow space release
  RestoreStackAfterCall(adjust_size);

  // copy out return value if requested
  if (return_value)
  {
    return_value->Undiscard();
    EmitCopyValue(return_value->GetHostRegister(), Value::FromHostReg(&m_register_cache, RRETURN, return_value->size));
  }
}

void CodeGenerator::EmitFunctionCallPtr(Value* return_value, const void* ptr, const Value& arg1, const Value& arg2)
{
  if (return_value)
    return_value->Discard();

  // shadow space allocate
  const uint32_t adjust_size = PrepareStackForCall();

  // push arguments
  EmitCopyValue(RARG1, arg1);
  EmitCopyValue(RARG2, arg2);

  // actually call the function
  if (m_call_uses_ticks)
    EmitCallWithTicks(ptr);
  else
    EmitCall(ptr);

  // shadow space release
  RestoreStackAfterCall(adjust_size);

  // copy out return value if requested
  if (return_value)
  {
    return_value->Undiscard();
    EmitCopyValue(return_value->GetHostRegister(), Value::FromHostReg(&m_register_cache, RRETURN, return_value->size));
  }
}

void CodeGenerator::EmitFunctionCallPtr(Value* return_value, const void* ptr, const Value& arg1, const Value& arg2,
                                        const Value& arg3)
{
  if (return_value)
    m_register_cache.DiscardHostReg(return_value->GetHostRegister());

  // shadow space allocate
  const uint32_t adjust_size = PrepareStackForCall();

  // push arguments
  EmitCopyValue(RARG1, arg1);
  EmitCopyValue(RARG2, arg2);
  EmitCopyValue(RARG3, arg3);

  // actually call the function
  if (m_call_uses_ticks)
    EmitCallWithTicks(ptr);
  else
    EmitCall(ptr);

  // shadow space release
  RestoreStackAfterCall(adjust_size);

  // copy out return value if requested
  if (return_value)
  {
    return_value->Undiscard();
    EmitCopyValue(return_value->GetHostRegister(), Value::FromHostReg(&m_register_cache, RRETURN, return_value->size));
  }
}

void CodeGenerator::EmitFunctionCallPtr(Value* return_value, const void* ptr, const Value& arg1, const Value& arg2,
                                        const Value& arg3, const Value& arg4)
{
  if (return_value)
    return_value->Discard();

  // shadow space allocate
  const uint32_t adjust_size = PrepareStackForCall();

  // push arguments
  EmitCopyValue(RARG1, arg1);
  EmitCopyValue(RARG2, arg2);
  EmitCopyValue(RARG3, arg3);
  EmitCopyValue(RARG4, arg4);

  // actually call the function
  if (m_call_uses_ticks)
    EmitCallWithTicks(ptr);
  else
    EmitCall(ptr);

  // shadow space release
  RestoreStackAfterCall(adjust_size);

  // copy out return value if requested
  if (return_value)
  {
    return_value->Undiscard();
    EmitCopyValue(return_value->GetHostRegister(), Value::FromHostReg(&m_register_cache, RRETURN, return_value->size));
  }
}

void CodeGenerator::EmitPushHostReg(HostReg reg, uint32_t position)
{
  const a64::MemOperand addr(a64::sp, FUNCTION_STACK_SIZE - FUNCTION_CALL_SHADOW_SPACE - (position * 8));
  m_emit->str(GetHostReg64(reg), addr);
}

void CodeGenerator::EmitPushHostRegPair(HostReg reg, HostReg reg2, uint32_t position)
{
  const a64::MemOperand addr(a64::sp, FUNCTION_STACK_SIZE - FUNCTION_CALL_SHADOW_SPACE - ((position + 1) * 8));
  m_emit->stp(GetHostReg64(reg2), GetHostReg64(reg), addr);
}

void CodeGenerator::EmitPopHostReg(HostReg reg, uint32_t position)
{
  const a64::MemOperand addr(a64::sp, FUNCTION_STACK_SIZE - FUNCTION_CALL_SHADOW_SPACE - (position * 8));
  m_emit->ldr(GetHostReg64(reg), addr);
}

void CodeGenerator::EmitPopHostRegPair(HostReg reg, HostReg reg2, uint32_t position)
{
  const a64::MemOperand addr(a64::sp, FUNCTION_STACK_SIZE - FUNCTION_CALL_SHADOW_SPACE - (position * 8));
  m_emit->ldp(GetHostReg64(reg2), GetHostReg64(reg), addr);
}

void CodeGenerator::EmitLoadCPUStructField(HostReg host_reg, RegSize guest_size, uint32_t offset)
{
  const int64_t s_offset = static_cast<int64_t>(offset);

  switch (guest_size)
  {
    case RegSize_8:
      m_emit->Ldrb(GetHostReg8(host_reg), a64::MemOperand(GetCPUPtrReg(), s_offset));
      break;

    case RegSize_16:
      m_emit->Ldrh(GetHostReg16(host_reg), a64::MemOperand(GetCPUPtrReg(), s_offset));
      break;

    case RegSize_32:
      m_emit->Ldr(GetHostReg32(host_reg), a64::MemOperand(GetCPUPtrReg(), s_offset));
      break;

    case RegSize_64:
      m_emit->Ldr(GetHostReg64(host_reg), a64::MemOperand(GetCPUPtrReg(), s_offset));
      break;

    default:
    break;
  }
}

void CodeGenerator::EmitStoreCPUStructField(uint32_t offset, const Value& value)
{
  const Value hr_value = GetValueInHostRegister(value);
  const int64_t s_offset = static_cast<int64_t>(offset);

  switch (value.size)
  {
    case RegSize_8:
      m_emit->Strb(GetHostReg8(hr_value), a64::MemOperand(GetCPUPtrReg(), s_offset));
      break;

    case RegSize_16:
      m_emit->Strh(GetHostReg16(hr_value), a64::MemOperand(GetCPUPtrReg(), s_offset));
      break;

    case RegSize_32:
      m_emit->Str(GetHostReg32(hr_value), a64::MemOperand(GetCPUPtrReg(), s_offset));
      break;

    case RegSize_64:
      m_emit->Str(GetHostReg64(hr_value), a64::MemOperand(GetCPUPtrReg(), s_offset));
      break;

    default:
    break;
  }
}

static void EmitLoadStore(a64::MacroAssembler* emit, const a64::Register& value, const a64::MemOperand& location,
                          RegSize size, bool store, bool sign_extend)
{
  switch (size)
  {
    case RegSize_8:
      if (store)
        emit->Strb(value, location);
      else if (sign_extend)
        emit->Ldrsb(value, location);
      else
        emit->Ldrb(value, location);
      break;

    case RegSize_16:
      if (store)
        emit->Strh(value, location);
      else if (sign_extend)
        emit->Ldrsh(value, location);
      else
        emit->Ldrh(value, location);
      break;

    default:
      if (store)
        emit->Str(value, location);
      else
        emit->Ldr(value, location);
      break;
  }
}

void CodeGenerator::EmitLoadGuestRAMFastmem(const Value& address, RegSize size, Value& result,
                                            bool sign_extend /* = false */)
{
  if (address.IsConstant() && g_settings.cpu_fastmem_mode == CPUFastmemMode::MMap)
  {
    EmitLoadStore(m_emit, GetHostReg32(result.host_reg), EmitConstantRAMOperand(static_cast<uint32_t>(address.constant_value)),
                  size, false, sign_extend);
    return;
  }

  HostReg address_reg;
  if (address.IsConstant())
  {
    m_emit->Mov(GetHostReg32(result.host_reg), address.constant_value);
    address_reg = result.host_reg;
  }
  else
  {
    address_reg = address.host_reg;
  }

  if (g_settings.cpu_fastmem_mode == CPUFastmemMode::MMap)
  {
    switch (size)
    {
      case RegSize_8:
        if (sign_extend)
          m_emit->ldrsb(GetHostReg32(result.host_reg), a64::MemOperand(GetFastmemBasePtrReg(), GetHostReg32(address_reg), a64::UXTW));
        else
          m_emit->ldrb(GetHostReg32(result.host_reg), a64::MemOperand(GetFastmemBasePtrReg(), GetHostReg32(address_reg), a64::UXTW));
        break;

      case RegSize_16:
        if (sign_extend)
          m_emit->ldrsh(GetHostReg32(result.host_reg), a64::MemOperand(GetFastmemBasePtrReg(), GetHostReg32(address_reg), a64::UXTW));
        else
          m_emit->ldrh(GetHostReg32(result.host_reg), a64::MemOperand(GetFastmemBasePtrReg(), GetHostReg32(address_reg), a64::UXTW));
        break;

      case RegSize_32:
        m_emit->ldr(GetHostReg32(result.host_reg), a64::MemOperand(GetFastmemBasePtrReg(), GetHostReg32(address_reg), a64::UXTW));
        break;

      default:
        break;
    }
  }
  else
  {
    m_emit->lsr(GetHostReg32(RARG1), GetHostReg32(address_reg), 12);
    m_emit->and_(GetHostReg32(RARG2), GetHostReg32(address_reg), UINT32_C(0xFFF));
    m_emit->ldr(GetHostReg64(RARG1), a64::MemOperand(GetFastmemBasePtrReg(), GetHostReg32(RARG1), a64::UXTW, 3));

    switch (size)
    {
      case RegSize_8:
        if (sign_extend)
          m_emit->ldrsb(GetHostReg32(result.host_reg), a64::MemOperand(GetHostReg64(RARG1), GetHostReg32(RARG2), a64::UXTW));
        else
          m_emit->ldrb(GetHostReg32(result.host_reg), a64::MemOperand(GetHostReg64(RARG1), GetHostReg32(RARG2), a64::UXTW));
        break;

      case RegSize_16:
        if (sign_extend)
          m_emit->ldrsh(GetHostReg32(result.host_reg), a64::MemOperand(GetHostReg64(RARG1), GetHostReg32(RARG2), a64::UXTW));
        else
          m_emit->ldrh(GetHostReg32(result.host_reg), a64::MemOperand(GetHostReg64(RARG1), GetHostReg32(RARG2), a64::UXTW));
        break;

      case RegSize_32:
        m_emit->ldr(GetHostReg32(result.host_reg), a64::MemOperand(GetHostReg64(RARG1), GetHostReg32(RARG2), a64::UXTW));
        break;

      default:
        break;
    }
  }
}

static int32_t GetOffset(const Instruction instruction)
{
  return static_cast<int16_t>(instruction.i.imm.GetValue());
}

void CodeGenerator::EmitScratchpadAccess(HostReg address_reg, HostReg value_reg, RegSize size, bool store,
                                         bool sign_extend, LabelType* not_scratchpad, LabelType* isolated)
{
  const a64::Register scratch = GetHostReg32(RSCRATCH);
  if (store)
  {
    // Goes to the instruction cache while the data cache is isolated.
    m_emit->ldr(scratch, a64::MemOperand(GetCPUPtrReg(), offsetof(State, cop0_regs.sr.bits)));
    EmitBranchIfBitSetToFarCode(RSCRATCH, 16, isolated);
  }

  // Only the usual address in KUSEG. The one in KSEG0 takes the slow path.
  m_emit->eor(scratch, GetHostReg32(address_reg), DCACHE_LOCATION);
  m_emit->cmp(scratch, DCACHE_SIZE);
  m_emit->b(not_scratchpad, a64::hs);
  m_emit->add(GetHostReg64(RSCRATCH), GetCPUPtrReg(), GetHostReg64(RSCRATCH));
  EmitLoadStore(m_emit, GetHostReg32(value_reg),
                a64::MemOperand(GetHostReg64(RSCRATCH), static_cast<int64_t>(offsetof(State, dcache))), size, store,
                sign_extend);
}

// The RAM in KUSEG and KSEG0 with its mirrors. The cache must not be isolated for a store. The argument registers are
// free here, as the slow path is a call.
void CodeGenerator::EmitRAMAccessInFarCode(HostReg address_reg, HostReg value_reg, RegSize size, bool store,
                                           bool sign_extend, bool add_ticks, LabelType* not_ram)
{
  if (g_settings.cpu_fastmem_mode != CPUFastmemMode::MMap)
    return;

  const uint32_t access_size = (size == RegSize_8) ? 1u : ((size == RegSize_16) ? 2u : 4u);
  const a64::Register offset = GetHostReg32(RARG1);
  m_emit->and_(offset, GetHostReg32(address_reg), UINT32_C(0x7FFFFFFF));
  m_emit->cmp(offset, Bus::RAM_MIRROR_END);
  m_emit->b(not_ram, a64::hs);
  m_emit->and_(offset, offset, Bus::g_ram_mask);
  if (access_size > 1u)
  {
    // Nothing is mapped after the end for an unaligned access.
    m_emit->Cmp(offset, Bus::g_ram_size - (access_size - 1u));
    m_emit->b(not_ram, a64::hs);
  }

  a64::Label no_code;
  if (store)
  {
    static_assert(sizeof(Bus::m_ram_code_pages[0]) == 1);
    const a64::Register flag = GetHostReg32(RARG2);
    m_emit->lsr(flag, offset, __builtin_ctz(HOST_PAGE_SIZE));
    EmitLoadGlobalAddress(RARG3, Bus::m_ram_code_pages.data());
    m_emit->ldrb(flag, a64::MemOperand(GetHostReg64(RARG3), GetHostReg64(RARG2)));
    m_emit->cbz(flag, &no_code);

    // Data beside code. The page is read-only in the fastmem region.
    const a64::Register bit = GetHostReg32(RARG3);
    m_emit->lsr(flag, offset, 5);
    EmitLoadGlobalAddress(RARG3, CodeCache::GetRAMCodeWords());
    m_emit->ldrb(flag, a64::MemOperand(GetHostReg64(RARG3), GetHostReg64(RARG2)));
    m_emit->ubfx(bit, offset, 2, 3);
    m_emit->lsrv(flag, flag, bit);
    m_emit->tbnz(flag, 0, not_ram);
    EmitLoadGlobalAddress(RARG3, Bus::g_ram);
    EmitLoadStore(m_emit, GetHostReg32(value_reg), a64::MemOperand(GetHostReg64(RARG3), offset, a64::UXTW), size, true,
                  false);
    EmitReturnFromFarCode();
    m_emit->Bind(&no_code);
  }
  EmitLoadStore(m_emit, GetHostReg32(value_reg), a64::MemOperand(GetFastmemBasePtrReg(), offset, a64::UXTW), size, store,
                sign_extend);
  if (add_ticks)
    EmitAddTicks(Bus::RAM_READ_TICKS);
  EmitReturnFromFarCode();
}

void CodeGenerator::EmitMemoryAccessInFarCode(HostReg address_reg, HostReg value_reg, RegSize size, bool store,
                                              bool sign_extend, bool ram_ticks_counted)
{
  // The scratchpad isn't mapped where the RAM is, so its accesses end up in the slow path if it is not known beforehand
  // where they go. Some games make thousands of them per frame.
  a64::Label not_scratchpad, slow;
  EmitScratchpadAccess(address_reg, value_reg, size, store, sign_extend, &not_scratchpad, &slow);

  // The block counts the ticks of a RAM read, and this one takes none.
  if (ram_ticks_counted)
    EmitAddTicks(-Bus::RAM_READ_TICKS);
  EmitReturnFromFarCode();
  m_emit->Bind(&not_scratchpad);

  // An access that has faulted once stays here for good, but the same code may well work with the RAM most of the time.
  EmitRAMAccessInFarCode(address_reg, value_reg, size, store, sign_extend, !store && !ram_ticks_counted, &slow);
  m_emit->Bind(&slow);
}

void CodeGenerator::EmitLoadGuestMemoryScratchpad(const CodeBlockInstruction& cbi, const Value& address, RegSize size,
                                                  Value& result, bool sign_extend)
{
  a64::Label slow;
  a64::Label* const not_scratchpad = AddFarCodeLabel();
  m_register_cache.InhibitAllocation();
  EmitScratchpadAccess(address.host_reg, result.host_reg, size, false, sign_extend, not_scratchpad, not_scratchpad);

  SwitchToFarCode();
  EmitRAMAccessInFarCode(address.host_reg, result.host_reg, size, false, sign_extend, true, &slow);
  m_emit->Bind(&slow);
  EmitAddTicks(m_delayed_cycles_add);
  EmitLoadGuestMemorySlowmem(cbi, address, size, result, true, sign_extend);
  EmitAddTicks(-m_delayed_cycles_add);
  EmitReturnFromFarCode();
  SwitchToNearCode();
  m_register_cache.UninhibitAllocation();
}

void CodeGenerator::EmitStoreGuestMemoryScratchpad(const CodeBlockInstruction& cbi, const Value& address, RegSize size,
                                                   const Value& value)
{
  const Value value_in_hr = GetValueInHostRegister(value);
  a64::Label* const not_scratchpad = AddFarCodeLabel();
  m_register_cache.InhibitAllocation();
  EmitScratchpadAccess(address.host_reg, value_in_hr.host_reg, size, true, false, not_scratchpad, not_scratchpad);

  SwitchToFarCode();
  EmitAddTicks(m_delayed_cycles_add);
  EmitStoreGuestMemorySlowmem(cbi, address, size, value_in_hr, true);
  EmitAddTicks(-m_delayed_cycles_add);
  EmitReturnFromFarCode();
  SwitchToNearCode();
  m_register_cache.UninhibitAllocation();
}

void CodeGenerator::EmitLoadGuestMemoryFastmem(const CodeBlockInstruction& cbi, const Value& usual_address,
                                               RegSize size, Value& result, bool sign_extend, bool scratchpad)
{
  // An access through a host base has its address in a register only for the slow path.
  const Value slow_address = Value::FromHostReg(&m_register_cache, RARG4, RegSize_32);
  const Value& address = (m_access_base != HostReg_Invalid) ? slow_address : usual_address;

  // fastmem
  LoadStoreBackpatchInfo bpi;
  bpi.address_host_reg = HostReg_Invalid;
  bpi.value_host_reg = result.host_reg;
  bpi.guest_pc = m_current_instruction->pc;
  bpi.fault_count = 0;

  HostReg address_reg;
  if (address.IsConstant())
  {
    m_emit->Mov(GetHostReg32(result.host_reg), address.constant_value);
    address_reg = result.host_reg;
  }
  else
  {
    address_reg = address.host_reg;
  }

  m_register_cache.InhibitAllocation();

  bool merged = false;
  if (g_settings.cpu_fastmem_mode == CPUFastmemMode::MMap)
  {
    const HostReg region = (scratchpad && m_access_base == HostReg_Invalid) ? EmitScratchpadRegionBase() : RMEMBASEPTR;
    const a64::MemOperand location =
      (m_access_base != HostReg_Invalid) ?
        a64::MemOperand(GetHostReg64(m_access_base), GetOffset(cbi.instruction) - m_access_page) :
        a64::MemOperand(GetHostReg64(region), GetHostReg32(address_reg), a64::UXTW);
    merged = size == RegSize_32 && m_access_base != HostReg_Invalid &&
             MergeWithLastAccess(m_access_base, GetOffset(cbi.instruction) - m_access_page, result.host_reg, false);
    bpi.host_pc = GetCurrentNearCodePointer();
    if (!merged)
      EmitLoadStore(m_emit, GetHostReg32(result.host_reg), location, size, false, sign_extend);
  }
  else
  {
    m_emit->lsr(GetHostReg32(RARG1), GetHostReg32(address_reg), 12);
    m_emit->and_(GetHostReg32(RARG2), GetHostReg32(address_reg), UINT32_C(0xFFF));
    m_emit->ldr(GetHostReg64(RARG1), a64::MemOperand(GetFastmemBasePtrReg(), GetHostReg32(RARG1), a64::UXTW, 3));

    bpi.host_pc = GetCurrentNearCodePointer();

    switch (size)
    {
      case RegSize_8:
        if (sign_extend)
          m_emit->ldrsb(GetHostReg32(result.host_reg), a64::MemOperand(GetHostReg64(RARG1), GetHostReg32(RARG2), a64::UXTW));
        else
          m_emit->ldrb(GetHostReg32(result.host_reg), a64::MemOperand(GetHostReg64(RARG1), GetHostReg32(RARG2), a64::UXTW));
        break;

      case RegSize_16:
        if (sign_extend)
          m_emit->ldrsh(GetHostReg32(result.host_reg), a64::MemOperand(GetHostReg64(RARG1), GetHostReg32(RARG2), a64::UXTW));
        else
          m_emit->ldrh(GetHostReg32(result.host_reg), a64::MemOperand(GetHostReg64(RARG1), GetHostReg32(RARG2), a64::UXTW));
        break;

      case RegSize_32:
        m_emit->ldr(GetHostReg32(result.host_reg), a64::MemOperand(GetHostReg64(RARG1), GetHostReg32(RARG2), a64::UXTW));
        break;

      default:
        break;
    }
  }

  bpi.host_code_size = static_cast<uint32_t>(
    static_cast<ptrdiff_t>(static_cast<uint8_t*>(GetCurrentNearCodePointer()) - static_cast<uint8_t*>(bpi.host_pc)));

  // generate slowmem fallback
  bpi.host_slowmem_pc = GetCurrentFarCodePointer();
  if (!merged && size == RegSize_32 && m_access_base != HostReg_Invalid)
    StartMergeableAccess(m_access_base, GetOffset(cbi.instruction) - m_access_page, result.host_reg, false, bpi.host_pc);
  SwitchToFarCode();
  if (m_access_base != HostReg_Invalid)
    EmitSlowAddressFromHostBase(cbi, m_access_base, scratchpad);
  if (!address.IsConstant() && !g_settings.cpu_recompiler_memory_exceptions)
    EmitMemoryAccessInFarCode(address_reg, result.host_reg, size, false, sign_extend, !scratchpad);

  // we add the ticks *after* the add here, since we counted incorrectly, then correct for it below
  EmitAddTicks(m_delayed_cycles_add);
  if (!scratchpad)
    m_delayed_cycles_add += Bus::RAM_READ_TICKS;

  EmitLoadGuestMemorySlowmem(cbi, address, size, result, true, sign_extend);

  EmitAddTicks(-m_delayed_cycles_add);

  // return to the block code
  EmitReturnFromFarCode();
  m_collect_far_returns = false;

  SwitchToNearCode();
  m_register_cache.UninhibitAllocation();
  m_access_base = HostReg_Invalid;

  if (!merged) // or the first one has it for both
    m_block->loadstore_backpatch_info.push_back(bpi);
}

void CodeGenerator::EmitLoadGuestMemorySlowmem(const CodeBlockInstruction& cbi, const Value& address, RegSize size,
                                               Value& result, bool in_far_code, bool sign_extend /* = false */)
{
  if (g_settings.cpu_recompiler_memory_exceptions)
  {
    switch (size)
    {
      case RegSize_8:
        EmitFunctionCall(&result, &Thunks::ReadMemoryByte, address);
        break;

      case RegSize_16:
        EmitFunctionCall(&result, &Thunks::ReadMemoryHalfWord, address);
        break;

      case RegSize_32:
        EmitFunctionCall(&result, &Thunks::ReadMemoryWord, address);
        break;

      default:
        break;
    }

    m_register_cache.PushState();

    a64::Label load_okay;
    if (in_far_code)
    {
      m_emit->Tbz(GetHostReg64(result.host_reg), 63, &load_okay);
    }
    else
    {
      EmitBranchIfBitSetToFarCode(result.host_reg, 63, AddFarCodeLabel());
      SwitchToFarCode();
    }

    // cause_bits = (-result << 2) | BD | cop_n
    m_emit->neg(GetHostReg32(result.host_reg), GetHostReg32(result.host_reg));
    m_emit->lsl(GetHostReg32(result.host_reg), GetHostReg32(result.host_reg), 2);
    EmitOr(result.host_reg, result.host_reg,
           Value::FromConstantU32(Cop0Registers::CAUSE::MakeValueForException(
             static_cast<Exception>(0), cbi.is_branch_delay_slot, false, cbi.instruction.cop.cop_n)));
    EmitRaiseException(result, GetCurrentInstructionPC());

    EmitExceptionExit();

    if (in_far_code)
      m_emit->Bind(&load_okay);
    else
      SwitchToNearCode();

    m_register_cache.PopState();
  }
  else
  {
    switch (size)
    {
      case RegSize_8:
        EmitFunctionCall(&result, &Thunks::UncheckedReadMemoryByte, address);
        break;

      case RegSize_16:
        EmitFunctionCall(&result, &Thunks::UncheckedReadMemoryHalfWord, address);
        break;

      case RegSize_32:
        EmitFunctionCall(&result, &Thunks::UncheckedReadMemoryWord, address);
        break;

      default:
        break;
    }
  }

  if (sign_extend && (size == RegSize_8 || size == RegSize_16))
    EmitSignExtend(result.host_reg, RegSize_32, result.host_reg, size);
}

void CodeGenerator::EmitStoreGuestMemoryFastmem(const CodeBlockInstruction& cbi, const Value& usual_address,
                                                RegSize size, const Value& value, bool scratchpad)
{
  Value value_in_hr = GetValueInHostRegister(value);

  // An access through a host base has its address in a register only for the slow path.
  const Value slow_address = Value::FromHostReg(&m_register_cache, RARG4, RegSize_32);
  const Value& address = (m_access_base != HostReg_Invalid) ? slow_address : usual_address;

  // fastmem
  LoadStoreBackpatchInfo bpi;
  bpi.address_host_reg = HostReg_Invalid;
  bpi.value_host_reg = value.host_reg;
  bpi.guest_pc = m_current_instruction->pc;
  bpi.fault_count = 0;

  HostReg address_reg = HostReg_Invalid;
  a64::MemOperand constant_location;
  const bool is_constant_ram = address.IsConstant() && g_settings.cpu_fastmem_mode == CPUFastmemMode::MMap &&
                               (address.constant_value & UINT32_C(0x7FFFFFFF)) < Bus::RAM_MIRROR_END &&
                               (address.constant_value & (size == RegSize_32 ? 3u : (size == RegSize_16 ? 1u : 0u))) == 0;
  if (is_constant_ram)
  {
    constant_location = EmitConstantRAMOperand(static_cast<uint32_t>(address.constant_value));
  }
  else if (address.IsConstant())
  {
    m_emit->Mov(GetHostReg32(RSCRATCH), address.constant_value);
    address_reg = RSCRATCH;
  }
  else
  {
    address_reg = address.host_reg;
  }

  m_register_cache.InhibitAllocation();
  bool merged = false;
  if (g_settings.cpu_fastmem_mode == CPUFastmemMode::MMap)
  {
    const HostReg region = (scratchpad && m_access_base == HostReg_Invalid) ? EmitScratchpadRegionBase() : RMEMBASEPTR;
    const a64::MemOperand location =
      is_constant_ram ? constant_location :
      (m_access_base != HostReg_Invalid) ?
        a64::MemOperand(GetHostReg64(m_access_base), GetOffset(cbi.instruction) - m_access_page) :
        a64::MemOperand(GetHostReg64(region), GetHostReg32(address_reg), a64::UXTW);
    merged = size == RegSize_32 && m_access_base != HostReg_Invalid &&
             MergeWithLastAccess(m_access_base, GetOffset(cbi.instruction) - m_access_page, value_in_hr.host_reg, true);
    bpi.host_pc = GetCurrentNearCodePointer();
    if (!merged)
      EmitLoadStore(m_emit, GetHostReg32(value_in_hr), location, size, true, false);
  }
  else
  {
    m_emit->lsr(GetHostReg32(RARG1), GetHostReg32(address_reg), 12);
    m_emit->and_(GetHostReg32(RARG2), GetHostReg32(address_reg), UINT32_C(0xFFF));
    m_emit->add(GetHostReg64(RARG3), GetFastmemBasePtrReg(), Bus::FASTMEM_LUT_NUM_PAGES * sizeof(uint32_t*));
    m_emit->ldr(GetHostReg64(RARG1), a64::MemOperand(GetHostReg64(RARG3), GetHostReg32(RARG1), a64::UXTW, 3));

    bpi.host_pc = GetCurrentNearCodePointer();

    switch (size)
    {
      case RegSize_8:
        m_emit->strb(GetHostReg32(value_in_hr.host_reg), a64::MemOperand(GetHostReg64(RARG1), GetHostReg32(RARG2), a64::UXTW));
        break;

      case RegSize_16:
        m_emit->strh(GetHostReg32(value_in_hr.host_reg), a64::MemOperand(GetHostReg64(RARG1), GetHostReg32(RARG2), a64::UXTW));
        break;

      case RegSize_32:
        m_emit->str(GetHostReg32(value_in_hr.host_reg), a64::MemOperand(GetHostReg64(RARG1), GetHostReg32(RARG2), a64::UXTW));
        break;

      default:
        break;
    }
  }

  bpi.host_code_size = static_cast<uint32_t>(
    static_cast<ptrdiff_t>(static_cast<uint8_t*>(GetCurrentNearCodePointer()) - static_cast<uint8_t*>(bpi.host_pc)));

  // generate slowmem fallback
  bpi.host_slowmem_pc = GetCurrentFarCodePointer();
  if (!merged && size == RegSize_32 && m_access_base != HostReg_Invalid)
    StartMergeableAccess(m_access_base, GetOffset(cbi.instruction) - m_access_page, value_in_hr.host_reg, true, bpi.host_pc);
  SwitchToFarCode();
  if (m_access_base != HostReg_Invalid)
    EmitSlowAddressFromHostBase(cbi, m_access_base, scratchpad);
  a64::Label slow;
  if (!address.IsConstant())
  {
    if (!g_settings.cpu_recompiler_memory_exceptions)
      EmitMemoryAccessInFarCode(address_reg, value_in_hr.host_reg, size, true, false, false);
  }
  else if ((address.constant_value & UINT32_C(0x7FFFFFFF)) < Bus::RAM_MIRROR_END &&
           !g_settings.cpu_recompiler_memory_exceptions)
  {
    // a variable beside code
    m_emit->ldr(GetHostReg32(RSCRATCH), a64::MemOperand(GetCPUPtrReg(), offsetof(State, cop0_regs.sr.bits)));
    m_emit->tbnz(GetHostReg32(RSCRATCH), 16, &slow);
    m_emit->Mov(GetHostReg32(RARG4), address.constant_value);
    EmitRAMAccessInFarCode(RARG4, value_in_hr.host_reg, size, true, false, false, &slow);
  }
  m_emit->Bind(&slow);

  EmitAddTicks(m_delayed_cycles_add);

  EmitStoreGuestMemorySlowmem(cbi, address, size, value_in_hr, true);

  EmitAddTicks(-m_delayed_cycles_add);

  // return to the block code
  EmitReturnFromFarCode();
  m_collect_far_returns = false;

  SwitchToNearCode();
  m_register_cache.UninhibitAllocation();
  m_access_base = HostReg_Invalid;

  if (!merged) // or the first one has it for both
    m_block->loadstore_backpatch_info.push_back(bpi);
}

void CodeGenerator::EmitStoreGuestMemorySlowmem(const CodeBlockInstruction& cbi, const Value& address, RegSize size,
                                                const Value& value, bool in_far_code)
{
  Value value_in_hr = GetValueInHostRegister(value);

  if (g_settings.cpu_recompiler_memory_exceptions)
  {
    Value result = m_register_cache.AllocateScratch(RegSize_32);
    switch (size)
    {
      case RegSize_8:
        EmitFunctionCall(&result, &Thunks::WriteMemoryByte, address, value_in_hr);
        break;

      case RegSize_16:
        EmitFunctionCall(&result, &Thunks::WriteMemoryHalfWord, address, value_in_hr);
        break;

      case RegSize_32:
        EmitFunctionCall(&result, &Thunks::WriteMemoryWord, address, value_in_hr);
        break;

      default:
        break;
    }

    m_register_cache.PushState();

    a64::Label store_okay;
    if (in_far_code)
    {
      m_emit->Cbz(GetHostReg64(result.host_reg), &store_okay);
    }
    else
    {
      m_emit->Cbnz(GetHostReg64(result.host_reg), AddFarCodeLabel());
      SwitchToFarCode();
    }

    // cause_bits = (result << 2) | BD | cop_n
    m_emit->lsl(GetHostReg32(result.host_reg), GetHostReg32(result.host_reg), 2);
    EmitOr(result.host_reg, result.host_reg,
           Value::FromConstantU32(Cop0Registers::CAUSE::MakeValueForException(
             static_cast<Exception>(0), cbi.is_branch_delay_slot, false, cbi.instruction.cop.cop_n)));
    EmitRaiseException(result, GetCurrentInstructionPC());

    EmitExceptionExit();
    if (in_far_code)
      m_emit->Bind(&store_okay);
    else
      SwitchToNearCode();

    m_register_cache.PopState();
  }
  else
  {
    switch (size)
    {
      case RegSize_8:
        EmitFunctionCall(nullptr, &Thunks::UncheckedWriteMemoryByte, address, value_in_hr);
        break;

      case RegSize_16:
        EmitFunctionCall(nullptr, &Thunks::UncheckedWriteMemoryHalfWord, address, value_in_hr);
        break;

      case RegSize_32:
        EmitFunctionCall(nullptr, &Thunks::UncheckedWriteMemoryWord, address, value_in_hr);
        break;

      default:
        break;
    }
  }
}

static bool CanUseHostBase(const Instruction instruction, int32_t page = 0)
{
  uint32_t size_shift;
  switch (instruction.op)
  {
    case InstructionOp::lb:
    case InstructionOp::lbu:
    case InstructionOp::sb:
      size_shift = 0;
      break;

    case InstructionOp::lh:
    case InstructionOp::lhu:
    case InstructionOp::sh:
      size_shift = 1;
      break;

    case InstructionOp::lw:
    case InstructionOp::sw:
    case InstructionOp::lwc2:
    case InstructionOp::swc2:
      size_shift = 2;
      break;

    default:
      return false;
  }

  const int64_t offset = GetOffset(instruction) - page;
  return a64::Assembler::IsImmLSScaled(offset, size_shift) || a64::Assembler::IsImmLSUnscaled(offset);
}

bool CodeGenerator::IsHostBaseUsedLater(uint32_t index) const
{
  const Reg reg = m_host_bases[index];
  if (reg == Reg::count)
    return false;
  if (reg >= Reg::hi)
    return true; // a page or the scratchpad

  for (const CodeBlockInstruction* next = m_current_instruction + 1; next < m_block_end; next++)
  {
    if (next->instruction.i.rs == reg && CanUseHostBase(next->instruction, m_host_base_pages[index]))
      return true;

    uint32_t reads, writes;
    if (!GetInstructionRegisters(next->instruction, &reads, &writes) ||
        (writes & (UINT32_C(1) << static_cast<uint32_t>(reg))) != 0)
    {
      break;
    }
  }
  return false;
}

bool CodeGenerator::ReplaceHostBase(bool only_if_unused)
{
  for (uint32_t i = 1; i <= NUM_HOST_BASES; i++)
  {
    const uint32_t index = (m_last_host_base + i) % NUM_HOST_BASES;
    if (!IsHostBaseUsedLater(index))
    {
      m_last_host_base = index;
      return true;
    }
  }
  if (only_if_unused)
    return false;

  m_last_host_base = (m_last_host_base + 1) % NUM_HOST_BASES;
  return true;
}

HostReg CodeGenerator::EmitScratchpadRegionBase()
{
  HostReg base = RSCRATCH;
  for (uint32_t i = 0; i < NUM_HOST_BASES; i++)
  {
    if (m_host_bases[i] == Reg::npc)
      return static_cast<HostReg>(RHOSTBASE0 + i);
  }
  if (ReplaceHostBase(true))
  {
    m_host_bases[m_last_host_base] = Reg::npc;
    base = static_cast<HostReg>(RHOSTBASE0 + m_last_host_base);
  }
  m_emit->ldr(GetHostReg64(base), a64::MemOperand(GetCPUPtrReg(), offsetof(State, scratchpad_base)));
  return base;
}

bool CodeGenerator::EmitHostBase(const CodeBlockInstruction& cbi, const SpeculativeValue& address_spec)
{
  const Reg reg = cbi.instruction.i.rs;
  if (g_settings.cpu_fastmem_mode != CPUFastmemMode::MMap || !g_settings.cpu_fastmem_rewrite ||
      g_settings.cpu_recompiler_memory_exceptions || m_register_cache.IsGuestRegisterConstant(reg) || SpeculativeIsCacheIsolated())
  {
    return false;
  }
  const bool scratchpad = CanUseScratchpadRegion(address_spec);
  if (address_spec && !scratchpad && !Bus::CanUseFastmemForAddress(*address_spec))
    return false;

  // An offset that is too far for the instruction has its upper part in the base.
  const int32_t offset = GetOffset(cbi.instruction);
  const int32_t page = CanUseHostBase(cbi.instruction) ? 0 : (offset & ~0xFFF);
  if (!CanUseHostBase(cbi.instruction, page) || (page != 0 && g_settings.gpu_pgxp_enable))
    return false;

  for (uint32_t i = 0; i < NUM_HOST_BASES; i++)
  {
    if (m_host_bases[i] == reg && m_host_base_is_scratchpad[i] == scratchpad &&
        CanUseHostBase(cbi.instruction, m_host_base_pages[i]))
    {
      m_last_host_base = i;
      m_access_page = m_host_base_pages[i];
      m_access_base = static_cast<HostReg>(RHOSTBASE0 + i);
      return true;
    }
  }

  // A word next to this one is read or written with it.
  const bool has_neighbour = IsFollowedByNeighbour(cbi);

  // Without an offset the usual way is one instruction as well, so it takes two accesses that have one. In the scratchpad
  // one is enough, as it takes the base from the memory in any case, and so it is with an offset that is too far.
  const uint32_t min_accesses = has_neighbour ? 0 : ((scratchpad && page == 0) ? 1 : 2);
  uint32_t num_accesses = 0;
  for (const CodeBlockInstruction* next = &cbi; next != m_block_end && num_accesses < min_accesses; next++)
  {
    if (next->instruction.i.rs == reg && GetOffset(next->instruction) != page && CanUseHostBase(next->instruction, page))
      num_accesses++;

    uint32_t reads, writes;
    if (!GetInstructionRegisters(next->instruction, &reads, &writes) ||
        (writes & (UINT32_C(1) << static_cast<uint32_t>(reg))) != 0)
    {
      break;
    }
  }
  if (num_accesses < min_accesses && (page == 0 || !ReplaceHostBase(true)))
    return false;
  if (num_accesses >= min_accesses)
    ReplaceHostBase(false);
  m_host_bases[m_last_host_base] = reg;
  m_host_base_pages[m_last_host_base] = page;
  m_access_page = page;
  m_host_base_is_scratchpad[m_last_host_base] = scratchpad;
  m_access_base = static_cast<HostReg>(RHOSTBASE0 + m_last_host_base);
  const Value value = m_register_cache.ReadGuestRegister(reg);
  HostReg region = RMEMBASEPTR;
  if (scratchpad)
  {
    region = m_access_base;
    for (uint32_t i = 0; i < NUM_HOST_BASES; i++)
    {
      if (m_host_bases[i] == Reg::npc)
        region = static_cast<HostReg>(RHOSTBASE0 + i);
    }
    if (region == m_access_base)
      m_emit->ldr(GetHostReg64(region), a64::MemOperand(GetCPUPtrReg(), offsetof(State, scratchpad_base)));
  }
  m_emit->add(GetHostReg64(m_access_base), GetHostReg64(region),
              a64::Operand(GetHostReg32(value.GetHostRegister()), a64::UXTW));
  if (page != 0)
    m_emit->Add(GetHostReg64(m_access_base), GetHostReg64(m_access_base), page);
  return true;
}

// Leaves the address in RARG4.
void CodeGenerator::EmitSlowAddressFromHostBase(const CodeBlockInstruction& cbi, HostReg base, bool scratchpad)
{
  if (scratchpad)
    m_emit->ldr(GetHostReg64(RARG4), a64::MemOperand(GetCPUPtrReg(), offsetof(State, scratchpad_base)));
  m_emit->sub(GetHostReg64(RARG4), GetHostReg64(base), scratchpad ? GetHostReg64(RARG4) : GetFastmemBasePtrReg());
  m_emit->Add(GetHostReg32(RARG4), GetHostReg32(RARG4), GetOffset(cbi.instruction) - m_access_page);
}

a64::MemOperand CodeGenerator::EmitConstantRAMOperand(uint32_t address)
{
  const uint32_t ram_address = address & Bus::g_ram_mask;
  const int32_t page = static_cast<int32_t>(ram_address & ~UINT32_C(0xFFF));
  uint32_t index = 0;
  while (index < NUM_HOST_BASES && (m_host_bases[index] != Reg::pc || m_host_base_pages[index] != page))
    index++;
  if (index == NUM_HOST_BASES)
  {
    ReplaceHostBase(false);
    index = m_last_host_base;
    m_host_bases[index] = Reg::pc;
    m_host_base_pages[index] = page;
    m_emit->add(GetHostReg64(static_cast<HostReg>(RHOSTBASE0 + index)), GetFastmemBasePtrReg(), page);
  }
  m_last_host_base = index;
  return a64::MemOperand(GetHostReg64(static_cast<HostReg>(RHOSTBASE0 + index)), ram_address & UINT32_C(0xFFF));
}

void CodeGenerator::ForgetHostBase(Reg reg)
{
  for (Reg& base : m_host_bases)
  {
    if (base == reg)
      base = Reg::count;
  }
  if (m_pgxp_state_base == reg)
    m_pgxp_state_base = Reg::count;
  m_pgxp_aligned_registers &= ~(UINT32_C(1) << (static_cast<uint32_t>(reg) & 31u));
}

void CodeGenerator::ForgetHostBases()
{
  m_host_bases.fill(Reg::count);
  m_pgxp_state_base = Reg::count;
  m_pgxp_aligned_registers = 0;
}

void CodeGenerator::EmitUpdateFastmemBase()
{
  ForgetHostBases();
  m_emit->Ldr(GetFastmemBasePtrReg(), a64::MemOperand(GetCPUPtrReg(), offsetof(State, fastmem_base)));
}

bool CodeGenerator::BackpatchLoadStore(const LoadStoreBackpatchInfo& lbi)
{
  // check jump distance
  const int64_t jump_distance =
    static_cast<int64_t>(reinterpret_cast<intptr_t>(lbi.host_slowmem_pc) - reinterpret_cast<intptr_t>(lbi.host_pc));

  // turn it into a jump to the slowmem handler
  vixl::aarch64::MacroAssembler emit(static_cast<vixl::byte*>(lbi.host_pc), lbi.host_code_size,
                                     a64::PositionDependentCode);
  emit.b(jump_distance >> 2);

  const int32_t nops = (static_cast<int32_t>(lbi.host_code_size) - static_cast<int32_t>(emit.GetCursorOffset())) / 4;
  for (int32_t i = 0; i < nops; i++)
    emit.nop();

  JitCodeBuffer::FlushInstructionCache(lbi.host_pc, lbi.host_code_size);
  return true;
}

void CodeGenerator::BackpatchBranch(void* pc, const void* target)
{
  const int64_t jump_distance = static_cast<int64_t>(reinterpret_cast<intptr_t>(target) - reinterpret_cast<intptr_t>(pc));
  vixl::aarch64::MacroAssembler emit(static_cast<vixl::byte*>(pc), a64::kInstructionSize, a64::PositionDependentCode);
  emit.b(jump_distance >> 2);
  JitCodeBuffer::FlushInstructionCache(pc, a64::kInstructionSize);
}

void CodeGenerator::BackpatchInstruction(void* pc, uint32_t bits)
{
  std::memcpy(pc, &bits, sizeof(bits));
  JitCodeBuffer::FlushInstructionCache(pc, a64::kInstructionSize);
}

bool CodeGenerator::IsBranchTo(const void* pc, const void* target)
{
  uint32_t bits;
  std::memcpy(&bits, pc, sizeof(bits));
  const ptrdiff_t distance = (static_cast<const uint8_t*>(target) - static_cast<const uint8_t*>(pc)) >> 2;
  return bits == (UINT32_C(0x14000000) | (static_cast<uint32_t>(distance) & UINT32_C(0x03FFFFFF)));
}

void CodeGenerator::InvertConditionalBranch(void* pc)
{
  // The lowest bit of the condition of b.cond, otherwise the one that makes cbnz of cbz and tbnz of tbz.
  uint32_t bits;
  std::memcpy(&bits, pc, sizeof(bits));
  bits ^= ((bits & UINT32_C(0xFF000000)) == UINT32_C(0x54000000)) ? UINT32_C(1) : UINT32_C(1) << 24;
  std::memcpy(pc, &bits, sizeof(bits));
  JitCodeBuffer::FlushInstructionCache(pc, a64::kInstructionSize);

  // EmitCompareUnlessEvent(): with an event the new condition must not be met either.
  uint8_t* const compare_pc = static_cast<uint8_t*>(pc) - a64::kInstructionSize;
  std::memcpy(&bits, compare_pc, sizeof(bits));
  if ((bits & UINT32_C(0x7FE00410)) == UINT32_C(0x7A400000))
    BackpatchInstruction(compare_pc, bits ^ static_cast<uint32_t>(a64::ZFlag >> 28));
}

bool CodeGenerator::IsEventTest(const void* pc)
{
  uint32_t bits;
  std::memcpy(&bits, pc, sizeof(bits));
  return (bits & UINT32_C(0xFFF8001F)) == (UINT32_C(0x36F80000) | RTICKS);
}

void CodeGenerator::BackpatchConditionalBranch(void* pc, const void* target, const void* near_target)
{
  uint32_t bits;
  std::memcpy(&bits, pc, sizeof(bits));

  // tbz and tbnz have 14 bits for the distance, cbz, cbnz and b.cond have 19.
  const uint32_t distance_bits = ((bits & 0x7E000000u) == 0x36000000u) ? 14 : 19;
  const int64_t limit = INT64_C(1) << (distance_bits - 1);
  int64_t distance = (reinterpret_cast<intptr_t>(target) - reinterpret_cast<intptr_t>(pc)) >> 2;
  if (distance < -limit || distance >= limit)
    distance = (reinterpret_cast<intptr_t>(near_target) - reinterpret_cast<intptr_t>(pc)) >> 2;

  const uint32_t mask = ((1u << distance_bits) - 1u) << 5;
  const uint32_t new_bits = (bits & ~mask) | ((static_cast<uint32_t>(distance) << 5) & mask);
  if (new_bits == bits)
    return;

  std::memcpy(pc, &new_bits, sizeof(new_bits));
  JitCodeBuffer::FlushInstructionCache(pc, a64::kInstructionSize);
}

void CodeGenerator::EmitLoadGuestRegisterPair(Reg first, HostReg first_host_reg, HostReg second_host_reg)
{
  m_emit->ldp(GetHostReg32(first_host_reg), GetHostReg32(second_host_reg),
              a64::MemOperand(GetCPUPtrReg(), State::GPRRegisterOffset(static_cast<uint32_t>(first))));
}

void CodeGenerator::EmitStoreGuestRegisterPair(Reg first, const Value& first_value, const Value& second_value)
{
  // Constants go through registers that nothing is kept in.
  const auto in_register = [this](const Value& value, const a64::WRegister& temp) {
    if (value.IsInHostRegister())
      return GetHostReg32(value.GetHostRegister());
    if (value.HasConstantValue(0))
      return a64::WRegister(a64::wzr);

    m_emit->Mov(temp, static_cast<uint32_t>(value.constant_value));
    return temp;
  };
  const a64::WRegister first_register = in_register(first_value, GetHostReg32(RARG1));
  const a64::WRegister second_register = in_register(second_value, GetHostReg32(RARG2));
  m_emit->stp(first_register, second_register,
              a64::MemOperand(GetCPUPtrReg(), State::GPRRegisterOffset(static_cast<uint32_t>(first))));
}

// How to reach a global: from RCPUPTR if it is part of the CPU state, otherwise through RSCRATCH.
a64::MemOperand CodeGenerator::GetGlobalOperand(const void* ptr, RegSize size)
{
  const ptrdiff_t offset = static_cast<const uint8_t*>(ptr) - reinterpret_cast<const uint8_t*>(&g_state);
  const uint32_t shift = (size == RegSize_8) ? 0 : ((size == RegSize_16) ? 1 : 2);
  if (offset >= 0 && offset < static_cast<ptrdiff_t>(sizeof(State)) &&
      a64::Assembler::IsImmLSScaled(static_cast<int64_t>(offset), shift))
  {
    return a64::MemOperand(GetCPUPtrReg(), static_cast<int64_t>(offset));
  }

  const uint32_t page_offset = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(ptr) & 0xFFFu);
  EmitLoadGlobalPage(RSCRATCH, ptr);
  if ((page_offset & ((1u << shift) - 1u)) == 0)
    return a64::MemOperand(GetHostReg64(RSCRATCH), page_offset);

  m_emit->add(GetHostReg64(RSCRATCH), GetHostReg64(RSCRATCH), page_offset);
  return a64::MemOperand(GetHostReg64(RSCRATCH));
}

// The states of the registers are two bits each in RPGXPSTATES, and those of the memory are bytes at RPGXPMEMORY. The
// usual way only looks at them. RARG1 to RARG3 are free between instructions.
static_assert(static_cast<uint8_t>(PGXP::ValueState::Integer) == 0 &&
              static_cast<uint8_t>(PGXP::ValueState::Unknown) == 1 &&
              static_cast<uint8_t>(PGXP::ValueState::Precise) == 2);
static constexpr uint32_t PGXP_HI = static_cast<uint32_t>(Reg::hi);

static uint32_t GetPGXPPreciseBit(uint32_t reg)
{
  return (reg >= PGXP_HI) ? (reg - PGXP_HI) : (PGXP::GetRegisterStateShift(reg) + 1u);
}

static uint64_t GetPGXPStateMask(uint32_t reg)
{
  return (reg >= PGXP_HI) ? (UINT64_C(1) << (reg - PGXP_HI)) : (UINT64_C(3) << PGXP::GetRegisterStateShift(reg));
}

static uint32_t GetPGXPRegisterOffset(uint32_t reg)
{
  return offsetof(State, pgxp.cpu_registers) + reg * sizeof(PGXP::PreciseValue);
}

static uint32_t GetPGXPGTERegisterOffset(uint32_t reg, bool control)
{
  return (control ? offsetof(State, pgxp.gte_control_registers) : offsetof(State, pgxp.gte_data_registers)) +
         ((!control && reg == 15) ? 14 : reg) * sizeof(PGXP::PreciseValue);
}

static bool HasPreciseMemory(VirtualMemoryAddress address)
{
  return (address & PHYSICAL_MEMORY_ADDRESS_MASK) < Bus::RAM_MIRROR_END ||
         (address & UINT32_C(0x7FFFFFFF) & DCACHE_LOCATION_MASK) == DCACHE_LOCATION;
}

static uint32_t GetPGXPMemoryIndex(VirtualMemoryAddress address)
{
  // The first RAM of all is near the start, where one instruction gets at it.
  const PhysicalMemoryAddress ram_address = address & UINT32_C(0x1FFFFFFF);
  const uint32_t segment = address >> 29;
  const bool is_ram = ram_address < Bus::RAM_MIRROR_END && (segment == 0 || segment == 4 || segment == 5);
  return (is_ram ? (ram_address & Bus::g_ram_mask) : address) >> 2;
}

// Uses RSCRATCH.
void CodeGenerator::EmitPGXPPendingStates(const PGXPPendingStates& pending)
{
  const a64::XRegister states = GetHostReg64(RPGXPSTATES), temp = GetHostReg64(RSCRATCH);
  const auto count_moves = [](uint64_t bits) {
    int count = 0;
    for (; bits != 0; bits >>= 16)
      count += (bits & 0xFFFFu) != 0;
    return count;
  };
  const auto for_each_register = [](uint64_t bits, const auto& function) {
    for (; bits != 0; bits &= bits - 1u)
      function(static_cast<uint32_t>(__builtin_ctzll(bits)));
  };

  if (pending.integer != 0)
  {
    // The bits of hi and lo are one register each, the others have two.
    const uint64_t others = pending.integer & ~UINT64_C(3) & UINT64_C(0x5555555555555555);
    const int count = __builtin_popcountll(others) + ((pending.integer & 3u) != 0);
    if (a64::Assembler::IsImmLogical(~pending.integer, a64::kXRegSize) || count > count_moves(pending.integer) + 1)
    {
      m_emit->Bic(states, states, pending.integer);
    }
    else
    {
      if ((pending.integer & 3u) != 0)
        m_emit->Bic(states, states, pending.integer & 3u);
      for_each_register(others, [&](uint32_t shift) { m_emit->Bic(states, states, UINT64_C(3) << shift); });
    }
  }

  const int count = __builtin_popcountll(pending.unknown);
  if (count > count_moves(pending.unknown) + 2)
  {
    m_emit->Mov(temp, pending.unknown);
    m_emit->bic(states, states, a64::Operand(temp, a64::LSL, 1));
    m_emit->orr(states, states, temp);
  }
  else if (count > 0)
  {
    for_each_register(pending.unknown,
                      [&](uint32_t shift) { m_emit->bfi(states, GetHostReg64(RPGXPMEMORY), shift, 2); });
  }
}

void CodeGenerator::FlushPGXPStates()
{
  EmitPGXPPendingStates(m_pgxp_pending);
  m_pgxp_pending = {};
}

void CodeGenerator::FlushPGXPState(uint32_t reg)
{
  const uint64_t mask = GetPGXPStateMask(reg);
  EmitPGXPPendingStates({m_pgxp_pending.integer & mask, m_pgxp_pending.unknown & mask});
  DropPendingPGXPState(reg);
}

void CodeGenerator::DropPendingPGXPState(uint32_t reg)
{
  m_pgxp_pending.integer &= ~GetPGXPStateMask(reg);
  if (reg < PGXP_HI)
    m_pgxp_pending.unknown &= ~GetPGXPStateMask(reg);
}

LabelType* CodeGenerator::AddPGXPFarCodeLabel()
{
  LabelType* const label = AddFarCodeLabel();
  m_pgxp_far_labels.emplace_back(label, m_pgxp_pending);
  return label;
}

// Far code goes back to code that still has them to write.
void CodeGenerator::EmitStorePGXPStates()
{
  EmitPGXPPendingStates(m_pgxp_pending);
  if (m_emit != &m_far_emitter)
    m_pgxp_pending = {};
  m_emit->Str(GetHostReg64(RPGXPSTATES), a64::MemOperand(GetCPUPtrReg(), offsetof(State, pgxp.register_states)));
}

void CodeGenerator::EmitLoadPGXPStates()
{
  m_emit->Ldr(GetHostReg64(RPGXPSTATES), a64::MemOperand(GetCPUPtrReg(), offsetof(State, pgxp.register_states)));
}

// Copies of a precise value. Each takes the word there is now in w1. If the value has another one, it is out of date and
// nothing is known.
//   copy:  from x0 to x2, leaves the state of the copy in w1
//   load:  from the memory with the index w0 to x2, the same
//   store: from x2 to the memory with the index w0, leaves 0 in w1 if there are no precise values
// They change nothing else than x0 to x3, RSCRATCH, v16 and the flags.
void CodeGenerator::EmitPGXPThunks()
{
  static constexpr int64_t WORD_OFFSET = offsetof(PGXP::PreciseValue, value);
  static_assert(WORD_OFFSET == 16 && sizeof(PGXP::PreciseValue) == (1 + 4) * 4);

  // Of the physical address, only the RAM has none of these bits. A precise value is there or in the scratchpad.
  static constexpr uint32_t NOT_RAM_BITS = (PHYSICAL_MEMORY_ADDRESS_MASK & ~(Bus::RAM_MIRROR_END - 1u)) >> 2;
  static constexpr uint32_t SCRATCHPAD_BIT = 21;
  static_assert((PGXP::MEMORY_STATE_INDEX_SCRATCHPAD & NOT_RAM_BITS & (1u << SCRATCHPAD_BIT)) != 0);
  static constexpr int64_t SCRATCHPAD_WORDS = DCACHE_SIZE / sizeof(uint32_t);
  static constexpr int64_t unknown = static_cast<int64_t>(PGXP::ValueState::Unknown);
  const int64_t precise = static_cast<int64_t>(PGXP::ValueState::Precise);
  const a64::Register index = a64::w0, word = a64::w1, state = a64::w1;
  const a64::Register position = a64::x3, scratch = GetHostReg32(RSCRATCH), scratch64 = GetHostReg64(RSCRATCH);
  const auto set_memory_state = [&]() {
    m_emit->Add(a64::x0, a64::x0, GetHostReg64(RPGXPMEMORY));
    m_emit->Strb(state, a64::MemOperand(a64::x0, -1));
  };
  const a64::MemOperand ram_mask(GetCPUPtrReg(), offsetof(State, pgxp.memory_ram_mask));
  const auto check_word = [&](const a64::Register& from, a64::Label* changed) {
    m_emit->Ldr(scratch, a64::MemOperand(from, WORD_OFFSET));
    m_emit->Cmp(scratch, word);
    m_emit->B(changed, a64::ne);
  };
  const auto copy_value = [&](const a64::Register& from, const a64::Register& to) {
    m_emit->Ldr(a64::q16, a64::MemOperand(from));
    m_emit->Str(word, a64::MemOperand(to, WORD_OFFSET));
    m_emit->Str(a64::q16, a64::MemOperand(to));
    m_emit->Mov(state, precise);
  };
  const auto get_pointer = [&]() {
    m_emit->Ldr(scratch64, a64::MemOperand(GetCPUPtrReg(), offsetof(State, pgxp.memory)));
    m_emit->Add(position, position, a64::Operand(position, a64::LSL, 2));
    m_emit->Add(position, scratch64, a64::Operand(position, a64::LSL, 2));
  };

  {
    s_pgxp_copy = GetCurrentCodePointer();
    a64::Label changed;
    check_word(a64::x0, &changed);
    copy_value(a64::x0, a64::x2);
    m_emit->Ret();
    m_emit->Bind(&changed);
    m_emit->Mov(state, unknown);
    m_emit->Ret();
  }

  {
    s_pgxp_load = GetCurrentCodePointer();
    a64::Label scratchpad, have_position, changed;
    m_emit->Ldr(scratch, ram_mask);
    m_emit->Tbnz(index, SCRATCHPAD_BIT, &scratchpad);
    m_emit->And(position.W(), index, scratch);
    m_emit->Bind(&have_position);
    get_pointer();
    check_word(position, &changed);
    copy_value(position, a64::x2);
    m_emit->Ret();
    m_emit->Bind(&changed);
    m_emit->Mov(state, unknown);
    set_memory_state();
    m_emit->Ret();
    // It comes after the RAM.
    m_emit->Bind(&scratchpad);
    m_emit->And(position.W(), index, SCRATCHPAD_WORDS - 1);
    m_emit->Add(position.W(), position.W(), scratch);
    m_emit->Add(position.W(), position.W(), 1);
    m_emit->B(&have_position);
  }

  {
    s_pgxp_store = GetCurrentCodePointer();
    a64::Label not_ram, have_position, changed, none;
    check_word(a64::x2, &changed);
    m_emit->Ldr(scratch, ram_mask);
    m_emit->Tst(index, NOT_RAM_BITS);
    m_emit->B(&not_ram, a64::ne);
    m_emit->And(position.W(), index, scratch);
    m_emit->Bind(&have_position);
    get_pointer();
    copy_value(a64::x2, position);
    set_memory_state();
    m_emit->Ret();
    m_emit->Bind(&changed);
    m_emit->Mov(state, unknown);
    set_memory_state();
    m_emit->Mov(state, 1);
    m_emit->Ret();
    m_emit->Bind(&not_ram);
    m_emit->And(position.W(), index, UINT32_C(0x7FFFFFFF) >> 2);
    m_emit->Sub(position.W(), position.W(), PGXP::MEMORY_STATE_INDEX_SCRATCHPAD);
    m_emit->Cmp(position.W(), SCRATCHPAD_WORDS);
    m_emit->B(&none, a64::hs);
    m_emit->Add(position.W(), position.W(), scratch);
    m_emit->Add(position.W(), position.W(), 1);
    m_emit->B(&have_position);
    m_emit->Bind(&none);
    m_emit->Mov(state, 0);
    m_emit->Ret();
  }
}

// The far code of an instruction. It goes on where the near code is now if there is no other place.
void CodeGenerator::EmitPGXPFarCode(LabelType* label, const PGXPCall& call, const void* resume)
{
  if (!label)
    return;
  const auto it = std::find_if(m_pgxp_far_labels.begin(), m_pgxp_far_labels.end(),
                               [label](const auto& entry) { return entry.first == label; });
  assert(it != m_pgxp_far_labels.end() && "not a label of AddPGXPFarCodeLabel()");
  const PGXPPendingStates pending = m_pgxp_pending;
  m_pgxp_pending = it->second;
  SwitchToFarCode();
  MoveFarCodeLabelHere(label);
  call();
  EmitReturnFromFarCode(resume);
  SwitchToNearCode();
  m_pgxp_pending = pending;
}

void CodeGenerator::ForgetPGXPStates()
{
  m_pgxp_known.fill(PGXPKnown::Nothing);
  m_pgxp_known[0] = PGXPKnown::Integer;
}

// Leaves the usual way if one of them is precise. Returns the label of it, or nullptr if none can be.
LabelType* CodeGenerator::EmitPGXPPreciseCheck(std::initializer_list<uint32_t> regs)
{
  LabelType* label = nullptr;
  uint32_t last = 0;
  for (const uint32_t reg : regs)
  {
    if (m_pgxp_known[reg] != PGXPKnown::Nothing || reg == last)
      continue;
    if (!label)
      label = AddPGXPFarCodeLabel();
    EmitBranchIfBitSetToFarCode(RPGXPSTATES, GetPGXPPreciseBit(reg), label);
    last = reg;
  }
  return label;
}

void CodeGenerator::EmitPGXPSetInteger(uint32_t reg, bool at_once)
{
  const uint64_t mask = GetPGXPStateMask(reg);
  const bool pending = (m_pgxp_pending.integer & mask) != 0;
  if (m_pgxp_known[reg] == PGXPKnown::Integer && !(at_once && pending))
    return;
  DropPendingPGXPState(reg);
  m_pgxp_known[reg] = PGXPKnown::Integer;
  if (at_once)
    m_emit->Bic(GetHostReg64(RPGXPSTATES), GetHostReg64(RPGXPSTATES), mask);
  else
    m_pgxp_pending.integer |= mask;
}

void CodeGenerator::EmitPGXPSetUnknown(uint32_t reg, bool at_once)
{
  const a64::XRegister states = GetHostReg64(RPGXPSTATES);
  const uint64_t mask = GetPGXPStateMask(reg), unknown = mask & (mask >> 1);
  const bool pending = ((m_pgxp_pending.integer | m_pgxp_pending.unknown) & mask) != 0;
  if (m_pgxp_known[reg] == PGXPKnown::Unknown && !(at_once && pending))
    return;
  if (!at_once)
  {
    DropPendingPGXPState(reg);
    m_pgxp_pending.unknown |= unknown;
  }
  else
  {
    m_emit->bfi(states, GetHostReg64(RPGXPMEMORY), PGXP::GetRegisterStateShift(reg), 2);
    DropPendingPGXPState(reg);
  }
  m_pgxp_known[reg] = PGXPKnown::Unknown;
}

// Of a source that isn't precise.
void CodeGenerator::EmitPGXPCopyState(uint32_t target, uint32_t source, bool at_once)
{
  if (target == source)
  {
    if (at_once)
      FlushPGXPState(target);
    return;
  }
  if (target >= PGXP_HI || source >= PGXP_HI || m_pgxp_known[source] == PGXPKnown::Integer)
  {
    EmitPGXPSetInteger(target, at_once);
    return;
  }
  if (m_pgxp_known[source] == PGXPKnown::Unknown)
  {
    EmitPGXPSetUnknown(target, at_once);
    return;
  }

  DropPendingPGXPState(target);
  const a64::XRegister state = GetHostReg64(RARG2);
  m_emit->Lsr(state, GetHostReg64(RPGXPSTATES), PGXP::GetRegisterStateShift(source));
  m_emit->Bfi(GetHostReg64(RPGXPSTATES), state, PGXP::GetRegisterStateShift(target), 2);
  m_pgxp_known[target] = PGXPKnown::NotPrecise;
}

void CodeGenerator::EmitPGXPCommitLoadDelay(Reg reg)
{
  const uint32_t target = static_cast<uint32_t>(reg);
  const a64::Register temp = GetHostReg32(RARG1);
  const a64::Register state = GetHostReg32(RARG2);
  const a64::MemOperand pending(GetCPUPtrReg(), offsetof(State, pgxp.load_delay.reg));
  FlushPGXPState(target); // it keeps the state it has if the load is cancelled
  LabelType* const precise = AddPGXPFarCodeLabel();
  a64::Label cancelled;
  m_emit->Ldr(temp, pending);
  m_emit->Cmp(temp, target);
  m_emit->B(&cancelled, a64::ne);
  m_emit->Ldrb(state, a64::MemOperand(GetCPUPtrReg(), offsetof(State, pgxp.load_delay.state)));
  m_emit->Mov(temp, static_cast<uint32_t>(Reg::count));
  m_emit->Str(temp, pending);
  EmitBranchIfBitSetToFarCode(RARG2, 1, precise);
  const void* const resume = GetCurrentNearCodePointer();
  m_emit->Bfi(GetHostReg64(RPGXPSTATES), GetHostReg64(RARG2), PGXP::GetRegisterStateShift(target), 2);
  m_emit->Bind(&cancelled);
  m_pgxp_known[target] = PGXPKnown::Nothing;

  EmitPGXPFarCode(precise, [&]() {
    const uint32_t source = offsetof(State, pgxp.load_delay.value);
    const uint32_t word_offset = offsetof(PGXP::PreciseValue, value);
    m_emit->Add(GetHostReg64(RARG1), GetCPUPtrReg(), source);
    m_emit->Add(GetHostReg64(RARG3), GetCPUPtrReg(), GetPGXPRegisterOffset(target));
    m_emit->Ldr(a64::q16, a64::MemOperand(GetHostReg64(RARG1)));
    m_emit->Ldr(temp, a64::MemOperand(GetHostReg64(RARG1), word_offset));
    m_emit->Str(a64::q16, a64::MemOperand(GetHostReg64(RARG3)));
    m_emit->Str(temp, a64::MemOperand(GetHostReg64(RARG3), word_offset));
  }, resume);
}

// An operation on integers makes an integer. If it loses some of the bits in lost_bits of the word, it is one for the
// function as well. With keep_unknown, nothing is known of the result if nothing is of any operand.
void CodeGenerator::EmitPGXPOperation(std::initializer_list<uint32_t> targets, uint32_t rs, uint32_t rt,
                                      bool keep_unknown, const Value* word, uint32_t lost_bits, const PGXPCall& call)
{
  const auto forget_targets = [&]() {
    for (const uint32_t target : targets)
      m_pgxp_known[target] = PGXPKnown::Nothing;
  };
  if (word && word->IsConstant() && IsPGXPStateUsed(*targets.begin()))
  {
    if ((static_cast<uint32_t>(word->constant_value) & lost_bits) != 0)
    {
      call();
      forget_targets();
      return;
    }
    lost_bits = 0;
  }

  const uint32_t target = *targets.begin();
  if (!IsPGXPStateUsed(target))
  {
    EmitPGXPSetInteger(target);
    return;
  }

  const PGXPKnown first = m_pgxp_known[rs], second = m_pgxp_known[rt];
  LabelType* const precise = EmitPGXPPreciseCheck({rs, rt});
  LabelType* fraction = nullptr;
  const void* no_fraction = nullptr;
  if (lost_bits != 0 && !(keep_unknown && first == PGXPKnown::Unknown))
  {
    fraction = AddPGXPFarCodeLabel();
    m_emit->Tst(GetHostReg32(*word), lost_bits);
    m_emit->B(fraction, a64::ne);
    no_fraction = GetCurrentNearCodePointer();
  }

  const bool far_code = precise || fraction;
  if (!keep_unknown || first == PGXPKnown::Integer || second == PGXPKnown::Integer)
  {
    if (targets.size() == 2 && far_code)
    {
      static_assert(static_cast<uint32_t>(Reg::lo) == PGXP_HI + 1);
      DropPendingPGXPState(PGXP_HI);
      DropPendingPGXPState(PGXP_HI + 1);
      m_emit->Bic(GetHostReg64(RPGXPSTATES), GetHostReg64(RPGXPSTATES), UINT64_C(3));
    }
    else
    {
      for (const uint32_t integer_target : targets)
        EmitPGXPSetInteger(integer_target, far_code);
    }
  }
  else if (rs == rt || second == PGXPKnown::Unknown)
  {
    EmitPGXPCopyState(target, rs, far_code);
  }
  else if (first == PGXPKnown::Unknown)
  {
    EmitPGXPCopyState(target, rt, far_code);
  }
  else
  {
    // An unknown state is a one, and an integer is a zero.
    DropPendingPGXPState(target);
    const a64::XRegister state = GetHostReg64(RARG2), states = GetHostReg64(RPGXPSTATES);
    m_emit->Lsr(state, states, PGXP::GetRegisterStateShift(rs));
    m_emit->And(state, state, a64::Operand(states, a64::LSR, PGXP::GetRegisterStateShift(rt)));
    m_emit->Bfi(states, state, PGXP::GetRegisterStateShift(target), 2);
    m_pgxp_known[target] = PGXPKnown::NotPrecise;
  }

  EmitPGXPFarCode(precise, call);
  if (fraction)
  {
    EmitPGXPFarCode(fraction, [&]() {
      if (keep_unknown && first != PGXPKnown::Integer)
      {
        a64::Label integer;
        m_emit->Tbz(GetHostReg64(RPGXPSTATES), PGXP::GetRegisterStateShift(rs), &integer);
        EmitBranch(no_fraction, false);
        m_emit->Bind(&integer);
      }
      call();
    });
  }
  if (far_code)
    forget_targets();
}

void CodeGenerator::EmitPGXPMove(uint32_t target, uint32_t source, const Value& value)
{
  if (target == source)
    return;
  if (!IsPGXPStateUsed(target))
  {
    EmitPGXPSetUnknown(target);
    return;
  }

  LabelType* const precise = EmitPGXPPreciseCheck({source});
  EmitPGXPCopyState(target, source, precise != nullptr);
  if (!precise)
    return;

  EmitPGXPFarCode(precise, [&]() {
    const a64::XRegister state = GetHostReg64(RARG2), states = GetHostReg64(RPGXPSTATES);
    m_emit->Add(GetHostReg64(RARG1), GetCPUPtrReg(), GetPGXPRegisterOffset(source));
    m_emit->Add(GetHostReg64(RARG3), GetCPUPtrReg(), GetPGXPRegisterOffset(target));
    EmitCopyValue(RARG2, value);
    EmitCall(s_pgxp_copy);
    if (target >= PGXP_HI)
    {
      m_emit->Lsr(state, state, 1);
      m_emit->Bfi(states, state, GetPGXPPreciseBit(target), 1);
    }
    else
    {
      m_emit->Bfi(states, state, PGXP::GetRegisterStateShift(target), 2);
    }
  });
  m_pgxp_known[target] = PGXPKnown::Nothing;
}

void CodeGenerator::EmitBranchIfPGXPPrecise(uint32_t reg, LabelType* label)
{
  m_emit->tbnz(GetHostReg64(RPGXPSTATES), GetPGXPPreciseBit(reg), label);
}

// Returns what has the state of a register in its lowest byte: RARG2 unless nothing is known of it.
a64::Register CodeGenerator::EmitPGXPReadState(uint32_t reg)
{
  if (m_pgxp_known[reg] == PGXPKnown::Unknown)
    return GetHostReg32(RPGXPMEMORY);
  m_emit->Ubfx(GetHostReg64(RARG2), GetHostReg64(RPGXPSTATES), PGXP::GetRegisterStateShift(reg), 2);
  return GetHostReg32(RARG2);
}

bool CodeGenerator::IsPGXPStateBaseUsedLater(Reg reg) const
{
  for (const CodeBlockInstruction* next = m_current_instruction + 1; next < m_block_end; next++)
  {
    // The bytes of loads have no state.
    if (next->instruction.i.rs == reg && next->instruction.op != InstructionOp::lb &&
        next->instruction.op != InstructionOp::lbu && CanUseHostBase(next->instruction))
    {
      return true;
    }

    uint32_t reads, writes;
    if (!GetInstructionRegisters(next->instruction, &reads, &writes) ||
        (writes & (UINT32_C(1) << static_cast<uint32_t>(reg))) != 0)
    {
      break;
    }
  }
  return false;
}

// Where the state of a word in the memory is. The upper half of a register with an address is always clear.
a64::MemOperand CodeGenerator::EmitPGXPMemoryState(const Value& address)
{
  const Reg reg = m_current_instruction->instruction.i.rs;
  const int64_t offset = GetOffset(m_current_instruction->instruction);
  const InstructionOp op = m_current_instruction->instruction.op;
  const bool has_host_base = (m_pgxp_access_base != HostReg_Invalid);

  // The pointer stays for the next access with the same register, but not in the place of one that is still needed.
  const bool can_use_pointer = (has_host_base || address.IsInHostRegister()) && CanUseHostBase(m_current_instruction->instruction) &&
                               (has_host_base || m_pgxp_state_base == reg || m_pgxp_state_base == Reg::count ||
                                !IsPGXPStateBaseUsedLater(m_pgxp_state_base));
  if (can_use_pointer)
  {
    const Value base = m_register_cache.ReadGuestRegister(reg);
    if ((offset & 3) == 0 && (op == InstructionOp::lw || op == InstructionOp::sw || op == InstructionOp::lwc2 || op == InstructionOp::swc2))
      m_pgxp_aligned_registers |= UINT32_C(1) << static_cast<uint32_t>(reg);
    if ((offset & 3) == 0 || (m_pgxp_aligned_registers & (UINT32_C(1) << static_cast<uint32_t>(reg))) != 0)
    {
      if (m_pgxp_state_base != reg)
      {
        m_pgxp_state_base = reg;
        m_emit->add(GetHostReg64(RARG4), GetHostReg64(RPGXPMEMORY),
                    a64::Operand(GetHostReg64(base.GetHostRegister()), a64::LSR, 2));
      }
      return a64::MemOperand(GetHostReg64(RARG4), (offset >> 2) - 1);
    }
    if (has_host_base)
      m_emit->Add(GetHostReg32(RARG1), GetHostReg32(base.GetHostRegister()), offset);
  }
  if (address.IsConstant())
  {
    const uint32_t index = GetPGXPMemoryIndex(static_cast<uint32_t>(address.constant_value));
    if (index < 4096)
      return a64::MemOperand(GetHostReg64(RPGXPMEMORY), static_cast<int64_t>(index) - 1);
    m_emit->Mov(GetHostReg32(RARG1), index);
    m_emit->add(GetHostReg64(RARG1), GetHostReg64(RARG1), GetHostReg64(RPGXPMEMORY));
    return a64::MemOperand(GetHostReg64(RARG1), -1);
  }

  const HostReg host_reg = has_host_base ? RARG1 : address.GetHostRegister();
  m_emit->add(GetHostReg64(RARG1), GetHostReg64(RPGXPMEMORY), a64::Operand(GetHostReg64(host_reg), a64::LSR, 2));
  return a64::MemOperand(GetHostReg64(RARG1), -1);
}

// The address of an access through a host base.
Value CodeGenerator::EmitPGXPSlowAddress()
{
  EmitSlowAddressFromHostBase(*m_current_instruction, m_pgxp_access_base, m_pgxp_access_is_scratchpad);
  return Value::FromHostReg(&m_register_cache, RARG4, RegSize_32);
}

void CodeGenerator::EmitPGXPMemoryIndex(const Value& address)
{
  if (m_pgxp_access_base != HostReg_Invalid)
  {
    m_emit->lsr(GetHostReg32(RARG1), GetHostReg32(EmitPGXPSlowAddress()), 2);
    return;
  }

  if (address.IsConstant())
    m_emit->Mov(GetHostReg32(RARG1), GetPGXPMemoryIndex(static_cast<uint32_t>(address.constant_value)));
  else
    m_emit->lsr(GetHostReg32(RARG1), GetHostReg32(address), 2);
}

// What a load brings goes to the register at once or waits there for the next instruction.
void CodeGenerator::EmitPGXPLoadedState(uint32_t rt, const a64::Register& state, bool now)
{
  if (now)
  {
    DropPendingPGXPState(rt);
    m_emit->Bfi(GetHostReg64(RPGXPSTATES), state.X(), PGXP::GetRegisterStateShift(rt), 2);
    m_pgxp_known[rt] = PGXPKnown::Nothing;
    return;
  }

  m_emit->Strb(state, a64::MemOperand(GetCPUPtrReg(), offsetof(State, pgxp.load_delay.state)));
  m_emit->Mov(GetHostReg32(RARG3), rt);
  m_emit->Str(GetHostReg32(RARG3), a64::MemOperand(GetCPUPtrReg(), offsetof(State, pgxp.load_delay.reg)));
}

void CodeGenerator::EmitPGXPLoadedInteger(uint32_t rt, bool now, bool at_once)
{
  if (now)
    EmitPGXPSetInteger(rt, at_once);
  else
    EmitPGXPLoadedState(rt, a64::wzr, false);
}

void CodeGenerator::EmitPGXPLoadByte(uint32_t rt, bool now)
{
  if (now)
  {
    EmitPGXPSetUnknown(rt);
    return;
  }

  EmitPGXPLoadedState(rt, GetHostReg32(RPGXPMEMORY), false);
}

void CodeGenerator::EmitPGXPLoadHalfWord(uint32_t rt, const Value& address, bool now, const PGXPCall& call)
{
  LabelType* const precise = AddPGXPFarCodeLabel();
  m_emit->Ldrb(GetHostReg32(RARG2), EmitPGXPMemoryState(address));
  EmitBranchIfBitSetToFarCode(RARG2, 1, precise);
  EmitPGXPLoadedInteger(rt, now, true);
  EmitPGXPFarCode(precise, call);
  m_pgxp_known[rt] = now ? PGXPKnown::Nothing : m_pgxp_known[rt];
}

static uint32_t GetPGXPLoadTarget(uint32_t rt, bool now)
{
  return now ? GetPGXPRegisterOffset(rt) : offsetof(State, pgxp.load_delay.value);
}

void CodeGenerator::EmitPGXPLoadWord(uint32_t rt, const Value& address, const Value& value, bool now)
{
  const a64::Register state = GetHostReg32(RARG2);
  LabelType* const precise = AddPGXPFarCodeLabel();
  m_emit->Ldrb(state, EmitPGXPMemoryState(address));
  EmitBranchIfBitSetToFarCode(RARG2, 1, precise);
  const void* const resume = GetCurrentNearCodePointer();
  EmitPGXPLoadedState(rt, state, now);

  EmitPGXPFarCode(precise, [&]() {
    EmitPGXPMemoryIndex(address);
    m_emit->Add(GetHostReg64(RARG3), GetCPUPtrReg(), GetPGXPLoadTarget(rt, now));
    EmitCopyValue(RARG2, value);
    EmitCall(s_pgxp_load);
  }, resume);
}

void CodeGenerator::EmitPGXPLoadGTE(uint32_t rt, uint32_t reg, bool control, const Value& value, bool now)
{
  if (reg == 31 || (!control && (reg == 28 || reg == 29)))
  {
    EmitPGXPLoadedInteger(rt, now, false);
    return;
  }

  const a64::Register state = GetHostReg32(RARG2);
  LabelType* const precise = AddPGXPFarCodeLabel();
  m_emit->Ldrb(state, GetPGXPGTEState(reg, control));
  EmitBranchIfBitSetToFarCode(RARG2, 1, precise);
  const void* const resume = GetCurrentNearCodePointer();
  EmitPGXPLoadedState(rt, state, now);

  EmitPGXPFarCode(precise, [&]() {
    m_emit->Add(GetHostReg64(RARG1), GetCPUPtrReg(), GetPGXPGTERegisterOffset(reg, control));
    m_emit->Add(GetHostReg64(RARG3), GetCPUPtrReg(), GetPGXPLoadTarget(rt, now));
    EmitCopyValue(RARG2, value);
    EmitCall(s_pgxp_copy);
  }, resume);
}

// To a register of the GTE. The value comes from a CPU register, or from the memory if there is an address. The ones
// that hold a half make an integer of anything that isn't precise.
void CodeGenerator::EmitPGXPStoreGTE(uint32_t reg, bool control, bool half, uint32_t source, const Value* address,
                                     const Value& value, const PGXPCall& call)
{
  a64::Register state = GetHostReg32(RARG2);
  LabelType* precise;
  if (address)
  {
    precise = AddPGXPFarCodeLabel();
    m_emit->Ldrb(state, EmitPGXPMemoryState(*address));
    EmitBranchIfBitSetToFarCode(RARG2, 1, precise);
  }
  else
  {
    precise = EmitPGXPPreciseCheck({source});
  }

  const bool integer = half || (!address && m_pgxp_known[source] == PGXPKnown::Integer);
  if (!address && !integer)
    state = EmitPGXPReadState(source);
  const void* const resume = GetCurrentNearCodePointer();
  m_emit->Strb(integer ? a64::Register(a64::wzr) : state, GetPGXPGTEState(reg, control));

  if (half)
  {
    EmitPGXPFarCode(precise, call);
    return;
  }
  EmitPGXPFarCode(precise, [&]() {
    if (!address)
      m_emit->Add(GetHostReg64(RARG1), GetCPUPtrReg(), GetPGXPRegisterOffset(source));
    else
      EmitPGXPMemoryIndex(*address);
    m_emit->Add(GetHostReg64(RARG3), GetCPUPtrReg(), GetPGXPGTERegisterOffset(reg, control));
    EmitCopyValue(RARG2, value);
    EmitCall(address ? s_pgxp_load : s_pgxp_copy);
  }, resume);
}

// A part of a word. An integer stays one with another integer in it.
void CodeGenerator::EmitPGXPStorePart(uint32_t rt, const Value& address, RegSize size, const PGXPCall& call)
{
  if (address.IsConstant() && !HasPreciseMemory(static_cast<uint32_t>(address.constant_value)))
    return;

  LabelType* precise = (size == RegSize_16) ? EmitPGXPPreciseCheck({rt}) : nullptr;
  if (!precise)
    precise = AddPGXPFarCodeLabel();
  const a64::MemOperand state = EmitPGXPMemoryState(address);
  m_emit->Ldrb(GetHostReg32(RARG2), state);
  EmitBranchIfBitSetToFarCode(RARG2, 1, precise);
  if (size == RegSize_16)
    m_emit->Strb(a64::wzr, state);
  EmitPGXPFarCode(precise, call);
}

// From a CPU register, or from one of the GTE. A pending write to the GPU needs no reset here: only a store to the GPU
// makes one, and it takes it at once.
void CodeGenerator::EmitPGXPStoreWord(uint32_t rt, bool from_gte, const Value& address, const Value& value,
                                      const PGXPCall& call)
{
  a64::Register state = GetHostReg32(RARG2);
  LabelType* precise = nullptr;
  bool integer;
  if (from_gte)
  {
    integer = (rt == 28 || rt == 29 || rt == 31);
    if (!integer)
    {
      precise = AddPGXPFarCodeLabel();
      m_emit->Ldrb(state, GetPGXPGTEState(rt, false));
      EmitBranchIfBitSetToFarCode(RARG2, 1, precise);
    }
  }
  else
  {
    precise = EmitPGXPPreciseCheck({rt});
    integer = (m_pgxp_known[rt] == PGXPKnown::Integer);
    if (!integer)
      state = EmitPGXPReadState(rt);
  }
  m_emit->Strb(integer ? a64::Register(a64::wzr) : state, EmitPGXPMemoryState(address));

  EmitPGXPFarCode(precise, [&]() {
    if (address.IsConstant() && !HasPreciseMemory(static_cast<uint32_t>(address.constant_value)))
    {
      call();
      return;
    }
    a64::Label done;
    EmitPGXPMemoryIndex(address);
    m_emit->Add(GetHostReg64(RARG3), GetCPUPtrReg(),
                from_gte ? GetPGXPGTERegisterOffset(rt, false) : GetPGXPRegisterOffset(rt));
    EmitCopyValue(RARG2, value);
    EmitCall(s_pgxp_store);
    m_emit->Cbnz(GetHostReg32(RARG2), &done);
    call();
    m_emit->Bind(&done);
  });
}

void CodeGenerator::EmitLoadGlobal(HostReg host_reg, RegSize size, const void* ptr)
{
  const a64::MemOperand operand = GetGlobalOperand(ptr, size);
  switch (size)
  {
    case RegSize_8:
      m_emit->Ldrb(GetHostReg8(host_reg), operand);
      break;

    case RegSize_16:
      m_emit->Ldrh(GetHostReg16(host_reg), operand);
      break;

    case RegSize_32:
      m_emit->Ldr(GetHostReg32(host_reg), operand);
      break;

    default:
      break;
  }
}

void CodeGenerator::EmitStoreGlobal(void* ptr, const Value& value)
{
  Value value_in_hr = GetValueInHostRegister(value);
  const a64::MemOperand operand = GetGlobalOperand(ptr, value.size);
  switch (value.size)
  {
    case RegSize_8:
      m_emit->Strb(GetHostReg8(value_in_hr), operand);
      break;

    case RegSize_16:
      m_emit->Strh(GetHostReg16(value_in_hr), operand);
      break;

    case RegSize_32:
      m_emit->Str(GetHostReg32(value_in_hr), operand);
      break;

    default:
      break;
  }
}

void CodeGenerator::EmitFlushInterpreterLoadDelay()
{
  // The argument registers are free here.
  const a64::MemOperand load_delay_reg(GetCPUPtrReg(), offsetof(State, load_delay_reg));
  a64::Label skip_flush;

  // if load_delay_reg == Reg::count goto skip_flush
  m_emit->Ldrb(GetHostReg32(RSCRATCH), load_delay_reg);
  m_emit->Cmp(GetHostReg32(RSCRATCH), static_cast<uint8_t>(Reg::count));
  m_emit->B(a64::eq, &skip_flush);

  // r[load_delay_reg] = load_delay_value
  m_emit->Ldr(a64::w1, a64::MemOperand(GetCPUPtrReg(), offsetof(State, load_delay_value)));
  EmitCommitLoadDelay();

  // load_delay_reg = Reg::count
  m_emit->Mov(a64::w1, static_cast<uint8_t>(Reg::count));
  m_emit->Strb(a64::w1, load_delay_reg);

  m_emit->Bind(&skip_flush);
}

void CodeGenerator::EmitMoveNextInterpreterLoadDelay()
{
  Value reg = m_register_cache.AllocateScratch(RegSize_32);
  Value value = m_register_cache.AllocateScratch(RegSize_32);

  const a64::MemOperand load_delay_reg(GetCPUPtrReg(), offsetof(State, load_delay_reg));
  const a64::MemOperand load_delay_value(GetCPUPtrReg(), offsetof(State, load_delay_value));
  const a64::MemOperand next_load_delay_reg(GetCPUPtrReg(), offsetof(State, next_load_delay_reg));
  const a64::MemOperand next_load_delay_value(GetCPUPtrReg(), offsetof(State, next_load_delay_value));

  m_emit->Ldrb(GetHostReg32(reg), next_load_delay_reg);
  m_emit->Ldr(GetHostReg32(value), next_load_delay_value);
  m_emit->Strb(GetHostReg32(reg), load_delay_reg);
  m_emit->Str(GetHostReg32(value), load_delay_value);
  m_emit->Mov(GetHostReg32(reg), static_cast<uint8_t>(Reg::count));
  m_emit->Strb(GetHostReg32(reg), next_load_delay_reg);
}

void CodeGenerator::EmitCancelInterpreterLoadDelayForReg(Reg reg)
{
  if (!m_load_delay_dirty)
    return;

  const a64::MemOperand load_delay_reg(GetCPUPtrReg(), offsetof(State, load_delay_reg));
  Value temp = m_register_cache.AllocateScratch(RegSize_8);

  a64::Label skip_cancel;

  // if load_delay_reg != reg goto skip_cancel
  m_emit->Ldrb(GetHostReg8(temp), load_delay_reg);
  m_emit->Cmp(GetHostReg8(temp), static_cast<uint8_t>(reg));
  m_emit->B(a64::ne, &skip_cancel);

  // load_delay_reg = Reg::count
  m_emit->Mov(GetHostReg8(temp), static_cast<uint8_t>(Reg::count));
  m_emit->Strb(GetHostReg8(temp), load_delay_reg);

  m_emit->Bind(&skip_cancel);
}

void CodeGenerator::EmitICacheCheckAndUpdate()
{
  if (GetSegmentForAddress(m_pc) >= Segment::KSEG1)
  {
    EmitAddTicks(m_block->uncached_fetch_ticks);
  }
  else
  {
    const auto& current_tag_reg = a64::w1;
    const auto& existing_tag_reg = a64::w2;

    VirtualMemoryAddress current_pc = m_pc & ICACHE_TAG_ADDRESS_MASK;
    m_emit->Mov(current_tag_reg, current_pc);

    for (uint32_t i = 0; i < m_block->icache_line_count; i++, current_pc += ICACHE_LINE_SIZE)
    {
      const TickCount fill_ticks = GetICacheFillTicks(current_pc);
      if (fill_ticks <= 0)
        continue;

      const uint32_t line = GetICacheLine(current_pc);
      const uint32_t offset = offsetof(State, icache_tags) + (line * sizeof(uint32_t));

      a64::Label cache_hit;
      m_emit->Ldr(existing_tag_reg, a64::MemOperand(GetCPUPtrReg(), offset));
      m_emit->Cmp(existing_tag_reg, current_tag_reg);
      m_emit->B(&cache_hit, a64::eq);

      m_emit->Str(current_tag_reg, a64::MemOperand(GetCPUPtrReg(), offset));
      EmitAddTicks(fill_ticks);
      m_emit->Bind(&cache_hit);

      if (i != (m_block->icache_line_count - 1))
        m_emit->Add(current_tag_reg, current_tag_reg, ICACHE_LINE_SIZE);
    }
  }
}

void CodeGenerator::EmitStallUntilGTEComplete()
{
  EmitAddTicks(m_delayed_cycles_add);
  m_delayed_cycles_add = 0;

  m_emit->ldr(GetHostReg32(RARG1), a64::MemOperand(GetCPUPtrReg(), offsetof(State, gte_done_after_downcount)));
  m_emit->cmp(GetHostReg32(RARG1), GetHostReg32(RTICKS));
  m_emit->csel(GetHostReg32(RTICKS), GetHostReg32(RARG1), GetHostReg32(RTICKS), a64::Condition::gt);
}

void CodeGenerator::EmitBranch(const void* address, bool allow_scratch)
{
  const int64_t jump_distance =
    static_cast<int64_t>(reinterpret_cast<intptr_t>(address) - reinterpret_cast<intptr_t>(GetCurrentCodePointer()));
  if (a64::Instruction::IsValidImmPCOffset(a64::UncondBranchType, jump_distance >> 2))
  {
    m_emit->b(jump_distance >> 2);
    return;
  }


  m_emit->Mov(GetHostReg64(RSCRATCH), reinterpret_cast<uintptr_t>(address));
  m_emit->br(GetHostReg64(RSCRATCH));
}

void CodeGenerator::EmitBranch(LabelType* label)
{
  m_emit->B(label);
}

static a64::Condition TranslateCondition(Condition condition, bool invert)
{
  switch (condition)
  {
    case Condition::Always:
      return a64::nv;

    case Condition::NotEqual:
    case Condition::NotZero:
      return invert ? a64::eq : a64::ne;

    case Condition::Equal:
    case Condition::Zero:
      return invert ? a64::ne : a64::eq;

    case Condition::Overflow:
      return invert ? a64::vc : a64::vs;

    case Condition::Greater:
      return invert ? a64::le : a64::gt;

    case Condition::GreaterEqual:
      return invert ? a64::lt : a64::ge;

    case Condition::Less:
      return invert ? a64::ge : a64::lt;

    case Condition::LessEqual:
      return invert ? a64::gt : a64::le;

    case Condition::Negative:
      return invert ? a64::pl : a64::mi;

    case Condition::PositiveOrZero:
      return invert ? a64::mi : a64::pl;

    case Condition::Above:
      return invert ? a64::ls : a64::hi;

    case Condition::AboveEqual:
      return invert ? a64::cc : a64::cs;

    case Condition::Below:
      return invert ? a64::cs : a64::cc;

    case Condition::BelowEqual:
      return invert ? a64::hi : a64::ls;

    default:
      return a64::nv;
  }
}

void CodeGenerator::EmitConditionalBranch(Condition condition, bool invert, HostReg value, RegSize size,
                                          LabelType* label)
{
  switch (condition)
  {
    case Condition::NotEqual:
    case Condition::Equal:
    case Condition::Overflow:
    case Condition::Greater:
    case Condition::GreaterEqual:
    case Condition::LessEqual:
    case Condition::Less:
    case Condition::Above:
    case Condition::AboveEqual:
    case Condition::Below:
    case Condition::BelowEqual:
      return;

    case Condition::Negative:
    case Condition::PositiveOrZero:
    {
      switch (size)
      {
        case RegSize_8:
          m_emit->tst(GetHostReg8(value), GetHostReg8(value));
          break;
        case RegSize_16:
          m_emit->tst(GetHostReg16(value), GetHostReg16(value));
          break;
        case RegSize_32:
          m_emit->tst(GetHostReg32(value), GetHostReg32(value));
          break;
        case RegSize_64:
          m_emit->tst(GetHostReg64(value), GetHostReg64(value));
          break;
        default:
          break;
      }

      EmitConditionalBranch(condition, invert, label);
      return;
    }

    case Condition::NotZero:
    case Condition::Zero:
    {
      const bool branch_if_nonzero = (condition == Condition::NotZero) ^ invert;
      switch (size)
      {
        case RegSize_8:
          m_emit->tst(GetHostReg32(value), 0xFF);
          m_emit->b(label, branch_if_nonzero ? a64::ne : a64::eq);
          break;
        case RegSize_16:
          m_emit->tst(GetHostReg32(value), 0xFFFF);
          m_emit->b(label, branch_if_nonzero ? a64::ne : a64::eq);
          break;
        case RegSize_32:
          if (branch_if_nonzero)
            m_emit->cbnz(GetHostReg32(value), label);
          else
            m_emit->cbz(GetHostReg32(value), label);
          break;
        case RegSize_64:
          if (branch_if_nonzero)
            m_emit->cbnz(GetHostReg64(value), label);
          else
            m_emit->cbz(GetHostReg64(value), label);
          break;
        default:
          break;
      }

      return;
    }

    case Condition::Always:
      m_emit->b(label);
      return;

    default:
      return;
  }
}

void CodeGenerator::EmitConditionalBranch(Condition condition, bool invert, HostReg lhs, const Value& rhs,
                                          LabelType* label)
{
  switch (condition)
  {
    case Condition::NotEqual:
    case Condition::Equal:
    case Condition::Overflow:
    case Condition::Greater:
    case Condition::GreaterEqual:
    case Condition::LessEqual:
    case Condition::Less:
    case Condition::Above:
    case Condition::AboveEqual:
    case Condition::Below:
    case Condition::BelowEqual:
    {
      EmitCmp(lhs, rhs);
      EmitConditionalBranch(condition, invert, label);
      return;
    }

    case Condition::Negative:
    case Condition::PositiveOrZero:
    case Condition::NotZero:
    case Condition::Zero:
      EmitConditionalBranch(condition, invert, lhs, rhs.size, label);
      return;
    case Condition::Always:
      m_emit->b(label);
      return;

    default:
      return;
  }
}

void CodeGenerator::EmitConditionalBranch(Condition condition, bool invert, LabelType* label)
{
  if (condition == Condition::Always)
    m_emit->b(label);
  else
    m_emit->b(label, TranslateCondition(condition, invert));
}

void CodeGenerator::EmitBranchIfBitClear(HostReg reg, RegSize size, uint8_t bit, LabelType* label)
{
  switch (size)
  {
    case RegSize_8:
    case RegSize_16:
    case RegSize_32:
      m_emit->tbz(GetHostReg32(reg), bit, label);
      break;

    default:
      break;
  }
}

void CodeGenerator::EmitBranchOnSign(HostReg reg, bool negative, LabelType* label)
{
  if (negative)
    m_emit->tbnz(GetHostReg32(reg), 31, label);
  else
    m_emit->tbz(GetHostReg32(reg), 31, label);
}

void CodeGenerator::EmitBindLabel(LabelType* label)
{
  m_emit->Bind(label);
}

void CodeGenerator::EmitLoadGlobalAddress(HostReg host_reg, const void* ptr)
{
  EmitLoadGlobalPage(host_reg, ptr);
  const uint32_t page_offset = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(ptr) & 0xFFFu);
  if (page_offset != 0)
    m_emit->add(GetHostReg64(host_reg), GetHostReg64(host_reg), page_offset);
}

void CodeGenerator::EmitLoadGlobalPage(HostReg host_reg, const void* ptr)
{
  const void* current_code_ptr_page = reinterpret_cast<const void*>(
    reinterpret_cast<uintptr_t>(GetCurrentCodePointer()) & ~static_cast<uintptr_t>(0xFFF));
  const void* ptr_page =
    reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(ptr) & ~static_cast<uintptr_t>(0xFFF));
  const int64_t page_displacement = GetPCDisplacement(current_code_ptr_page, ptr_page) >> 10;
  if (vixl::IsInt21(page_displacement))
    m_emit->adrp(GetHostReg64(host_reg), page_displacement);
  else
    m_emit->Mov(GetHostReg64(host_reg), reinterpret_cast<uintptr_t>(ptr_page));
}

CodeCache::DispatcherFunction CodeGenerator::CompileDispatcher(CodeBlock::HostCodePointer* out_compile_entry,
                                                               CodeBlock::HostCodePointer* out_invalid_entry)
{
  m_emit->sub(a64::sp, a64::sp, FUNCTION_STACK_SIZE);
  m_register_cache.ReserveCalleeSavedRegisters();
  const uint32_t stack_adjust = PrepareStackForCall();

  EmitLoadGlobalAddress(RCPUPTR, &g_state);
  if (g_settings.gpu_pgxp_enable)
  {
    EmitLoadPGXPStates();
    static_assert(static_cast<uint8_t>(PGXP::ValueState::Unknown) == 1);
    assert((reinterpret_cast<uintptr_t>(g_state.pgxp.memory_states) & 0xFFu) == 0);
    m_emit->Ldr(GetHostReg64(RPGXPMEMORY), a64::MemOperand(GetCPUPtrReg(), offsetof(State, pgxp.memory_states)));
    m_emit->Add(GetHostReg64(RPGXPMEMORY), GetHostReg64(RPGXPMEMORY), 1);
  }

  // the frame the blocks use
  m_emit->sub(a64::sp, a64::sp, FUNCTION_STACK_SIZE);

  a64::Label frame_done_loop;
  a64::Label exit_dispatcher;
  m_emit->Bind(&frame_done_loop);

  // if frame_done goto exit_dispatcher
  m_emit->ldrb(a64::w8, a64::MemOperand(GetHostReg64(RCPUPTR), offsetof(State, frame_done)));
  m_emit->tbnz(a64::w8, 0, &exit_dispatcher);

  // x8 <- sr
  a64::Label no_interrupt;
  m_emit->ldr(a64::w8, a64::MemOperand(GetHostReg64(RCPUPTR), offsetof(State, cop0_regs.sr.bits)));

  // if Iec == 0 then goto no_interrupt
  m_emit->tbz(a64::w8, 0, &no_interrupt);

  // x9 <- cause
  // x8 (sr) & cause
  m_emit->ldr(a64::w9, a64::MemOperand(GetHostReg64(RCPUPTR), offsetof(State, cop0_regs.cause.bits)));
  m_emit->and_(a64::w8, a64::w8, a64::w9);

  // ((sr & cause) & 0xff00) == 0 goto no_interrupt
  m_emit->tst(a64::w8, 0xFF00);
  m_emit->b(&no_interrupt, a64::eq);

  // we have an interrupt
  const bool pgxp = g_settings.gpu_pgxp_enable;
  if (pgxp)
    EmitStorePGXPStates();
  EmitCall(reinterpret_cast<const void*>(&DispatchInterrupt));
  if (pgxp)
    EmitLoadPGXPStates();

  // no interrupt or we just serviced it
  m_emit->Bind(&no_interrupt);

  // TimingEvents::UpdateCPUDowncount:
  // downcount <- time of the first event - current time
  EmitLoadGlobalAddress(8, &TimingEvents::g_queue);
  m_emit->ldr(a64::w9, a64::MemOperand(a64::x8, offsetof(TimingEvents::Queue, time)));
  m_emit->ldr(a64::x8, a64::MemOperand(a64::x8, offsetof(TimingEvents::Queue, head)));
  m_emit->ldr(a64::w8, a64::MemOperand(a64::x8, offsetof(TimingEvent, m_run_time)));
  m_emit->sub(a64::w8, a64::w8, a64::w9);
  m_emit->ldr(a64::w9, a64::MemOperand(GetHostReg64(RCPUPTR), offsetof(State, downcount)));
  m_emit->ldr(a64::w10, a64::MemOperand(GetHostReg64(RCPUPTR), offsetof(State, gte_done_after_downcount)));
  m_emit->str(a64::w8, a64::MemOperand(GetHostReg64(RCPUPTR), offsetof(State, downcount)));
  m_emit->sub(a64::w9, a64::w9, a64::w8);
  m_emit->add(a64::w10, a64::w10, a64::w9);
  m_emit->str(a64::w10, a64::MemOperand(GetHostReg64(RCPUPTR), offsetof(State, gte_done_after_downcount)));
  EmitLoadTicks();
  EmitCopyPinnedRegisters(false);

  // Blocks keep the fastmem base up to date themselves, but what ran above may have changed it.
  EmitUpdateFastmemBase();

  // main dispatch loop, while pending_ticks < downcount
  a64::Label main_loop;
  a64::Label downcount_hit;
  m_emit->Bind(&main_loop);
  s_dispatcher_return_address = GetCurrentCodePointer();
  m_emit->tbz(GetHostReg32(RTICKS), 31, &downcount_hit);
  m_emit->ldr(GetHostReg32(RSCRATCH), a64::MemOperand(GetHostReg64(RCPUPTR), offsetof(State, regs.pc)));
  EmitBlockLookup(RSCRATCH, true);

  // The lookup table points here where there is no compiled block, and blocks go here with a load delay. The function returns the block to run, or null if it
  // has interpreted the code instead.
  const auto emit_missing_block = [this, pgxp, &main_loop](auto* function, bool stores_pc) {
    // The table is used as if there were a check for a load delay in front of what it points to.
    static_assert(LOAD_DELAY_CHECK_SIZE == 3 * a64::kInstructionSize);
    for (uint32_t i = 0; i < 3; i++)
      m_emit->nop();
    void* const entry = GetCurrentCodePointer();
    if (stores_pc)
    {
      m_emit->lsl(a64::w1, a64::w1, 2);
      m_emit->str(a64::w1, a64::MemOperand(GetHostReg64(RCPUPTR), offsetof(State, regs.pc)));
    }
    if (pgxp)
      EmitStorePGXPStates();
    EmitCopyPinnedRegisters(true);
    EmitCallWithTicks(reinterpret_cast<const void*>(function));
    EmitCopyPinnedRegisters(false);
    if (pgxp)
      EmitLoadPGXPStates();
    EmitUpdateFastmemBase();
    m_emit->cbz(a64::x0, &main_loop);
    m_emit->br(a64::x0);
    return reinterpret_cast<CodeBlock::HostCodePointer>(entry);
  };
  *out_compile_entry = emit_missing_block(&CodeCache::CompileOrInterpretBlock, true);
  *out_invalid_entry = emit_missing_block(&CodeCache::InterpretInvalidBlock, true);
  s_load_delay_entry = reinterpret_cast<void*>(emit_missing_block(&CodeCache::FinishLoadDelay, false));

  // end while
  m_emit->Bind(&downcount_hit);

  // check events then for frame done
  EmitStoreTicks();
  EmitCopyPinnedRegisters(true);
  m_emit->ldr(a64::w8, a64::MemOperand(GetHostReg64(RCPUPTR), offsetof(State, pending_ticks)));
  EmitLoadGlobalAddress(9, &TimingEvents::g_queue);
  m_emit->ldr(a64::w10, a64::MemOperand(a64::x9, offsetof(TimingEvents::Queue, time)));
  m_emit->ldr(a64::x9, a64::MemOperand(a64::x9, offsetof(TimingEvents::Queue, head)));
  m_emit->ldr(a64::w9, a64::MemOperand(a64::x9, offsetof(TimingEvent, m_run_time)));
  m_emit->sub(a64::w9, a64::w9, a64::w10);
  m_emit->cmp(a64::w8, a64::w9);
  m_emit->b(&frame_done_loop, a64::lt);
  EmitCall(reinterpret_cast<const void*>(&TimingEvents::RunEvents));
  m_emit->b(&frame_done_loop);

  // all done
  m_emit->Bind(&exit_dispatcher);
  if (pgxp)
    EmitStorePGXPStates();
  m_emit->add(a64::sp, a64::sp, FUNCTION_STACK_SIZE);
  RestoreStackAfterCall(stack_adjust);
  m_register_cache.PopCalleeSavedRegisters(true);
  m_emit->add(a64::sp, a64::sp, FUNCTION_STACK_SIZE);
  m_emit->ret();
  if (pgxp)
    EmitPGXPThunks();
  EmitPinnedRegisterThunks();

  CodeBlock::HostCodePointer ptr;
  uint32_t code_size;
  FinalizeBlock(&ptr, &code_size);
  return reinterpret_cast<CodeCache::DispatcherFunction>(ptr);
}

} // namespace CPU::Recompiler
