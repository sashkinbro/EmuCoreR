#include "core/cpu/cpu_core.h"
#include "core/cpu/cpu_core_private.h"
#include "core/cpu/recompiler/cpu_recompiler_code_generator.h"
#include "core/system/settings.h"

namespace CPU::Recompiler {

void CodeGenerator::EmitLoadGuestRegister(HostReg host_reg, Reg guest_reg)
{
  if (m_register_cache.IsPinned(guest_reg))
    EmitCopyValue(host_reg, Value::FromHostReg(&m_register_cache, m_register_cache.GetPinnedHostRegister(guest_reg), RegSize_32));
  else
    EmitLoadCPUStructField(host_reg, RegSize_32, State::GPRRegisterOffset(static_cast<uint32_t>(guest_reg)));
}

void CodeGenerator::EmitStoreGuestRegister(Reg guest_reg, const Value& value)
{
  if (m_register_cache.IsPinned(guest_reg))
    EmitCopyValue(m_register_cache.GetPinnedHostRegister(guest_reg), value);
  else
    EmitStoreCPUStructField(State::GPRRegisterOffset(static_cast<uint32_t>(guest_reg)), value);
}

void CodeGenerator::EmitStoreInterpreterLoadDelay(Reg reg, const Value& value)
{
  EmitStoreCPUStructField(offsetof(State, load_delay_reg), Value::FromConstantU8(static_cast<uint8_t>(reg)));
  EmitStoreCPUStructField(offsetof(State, load_delay_value), value);
  m_load_delay_dirty = true;
}

bool CodeGenerator::CanUseScratchpadRegion(const SpeculativeValue& address_spec) const
{
  return address_spec && *address_spec < UINT32_C(0xA0000000) &&
         (*address_spec & DCACHE_LOCATION_MASK & UINT32_C(0x7FFFFFFF)) == DCACHE_LOCATION &&
         g_settings.cpu_fastmem_rewrite && !g_settings.cpu_recompiler_memory_exceptions &&
         Bus::GetScratchpadBase(false) != nullptr;
}

bool CodeGenerator::CanEmitScratchpadAccess(const Value& address, const SpeculativeValue& address_spec) const
{
  // With memory exceptions the alignment has to be checked as well.
  return address_spec && (*address_spec & DCACHE_LOCATION_MASK) == DCACHE_LOCATION && !address.IsConstant() &&
         !g_settings.cpu_recompiler_memory_exceptions;
}

Value CodeGenerator::AllocateLoadResult(RegSize size)
{
  return (m_load_result_reg != HostReg_Invalid) ? Value::FromHostReg(&m_register_cache, m_load_result_reg, size) :
                                                  m_register_cache.AllocateScratch(size);
}

Value CodeGenerator::EmitLoadGuestMemory(const CodeBlockInstruction& cbi, const Value& address,
                                         const SpeculativeValue& address_spec, RegSize size,
                                         bool sign_extend /* = false */)
{
  if (address.IsConstant() && !SpeculativeIsCacheIsolated())
  {
    const MemoryAccessSize access_size =
      (size == RegSize_8) ? MemoryAccessSize::Byte :
                            ((size == RegSize_16) ? MemoryAccessSize::HalfWord : MemoryAccessSize::Word);
    TickCount read_ticks;
    void* ptr =
      GetDirectReadMemoryPointer(static_cast<uint32_t>(address.constant_value), access_size, &read_ticks);
    if (ptr)
    {
      Value result = AllocateLoadResult(size);

      if (g_settings.IsUsingFastmem() && g_settings.cpu_fastmem_mode == CPUFastmemMode::MMap &&
          Bus::IsRAMAddress(CPU::VirtualAddressToPhysical(static_cast<uint32_t>(address.constant_value))))
      {
        // Shorter than loading the pointer. RAM can be read at any time through the fastmem base, code pages and an
        // isolated cache included, so this never faults.
        // have to mask away the high bits for mirrors, since we don't map them in fastmem
        EmitLoadGuestRAMFastmem(Value::FromConstantU32(static_cast<uint32_t>(address.constant_value) & Bus::g_ram_mask),
                                size, result, sign_extend);
      }
      else
      {
        EmitLoadGlobal(result.GetHostRegister(), size, ptr);
        if (sign_extend && size < RegSize_32)
          EmitSignExtend(result.GetHostRegister(), RegSize_32, result.GetHostRegister(), size);
      }

      if (size < RegSize_32)
        result.size = RegSize_32;
      if (const TickCount* bios_ticks = Bus::GetBIOSReadTicksPointer(static_cast<uint32_t>(address.constant_value), access_size))
      {
        // Software can change the BIOS timing after this block was compiled, so it is read when the code runs.
        PrepareForUnknownTicks();
        Value ticks = m_register_cache.AllocateScratch(RegSize_32);
        EmitLoadGlobal(ticks.GetHostRegister(), RegSize_32, bios_ticks);
        EmitAddTicks(ticks);
      }
      else
      {
        m_delayed_cycles_add += read_ticks;
      }
      return result;
    }
  }

  PrepareForUnknownTicks();

  // The functions return errors in the upper half, which there are none of otherwise. The whole register is used as an
  // address later, so nothing may be left there.
  Value result = AllocateLoadResult(g_settings.cpu_recompiler_memory_exceptions ? HostPointerSize : RegSize_32);

  const bool use_fastmem =
    (address_spec ? Bus::CanUseFastmemForAddress(*address_spec) : true) && !SpeculativeIsCacheIsolated();

  if (g_settings.IsUsingFastmem() && use_fastmem && g_settings.cpu_fastmem_rewrite)
  {
    EmitLoadGuestMemoryFastmem(cbi, address, size, result, sign_extend, false);
  }
  else if (!address.IsConstant() && CanUseScratchpadRegion(address_spec) && !SpeculativeIsCacheIsolated())
  {
    EmitLoadGuestMemoryFastmem(cbi, address, size, result, sign_extend, true);
  }
  else if (CanEmitScratchpadAccess(address, address_spec))
  {
    EmitLoadGuestMemoryScratchpad(cbi, address, size, result, sign_extend);
  }
  else
  {
    AddPendingCycles();
    m_register_cache.FlushCallerSavedGuestRegisters(true, true);
    EmitLoadGuestMemorySlowmem(cbi, address, size, result, false, sign_extend);
  }

  // Downcast to ignore upper 56/48/32 bits. This should be a noop.
  if (size <= RegSize_32)
  {
    result.size = RegSize_32;
  }
  else if (result.size != size)
  {
    ConvertValueSizeInPlace(&result, size, false);
  }

  return result;
}

void CodeGenerator::EmitStoreGuestMemory(const CodeBlockInstruction& cbi, const Value& address,
                                         const SpeculativeValue& address_spec, RegSize size, const Value& value)
{
  if (address.IsConstant() && !SpeculativeIsCacheIsolated())
  {
    void* ptr = GetDirectWriteMemoryPointer(
      static_cast<uint32_t>(address.constant_value),
      (size == RegSize_8) ? MemoryAccessSize::Byte :
                            ((size == RegSize_16) ? MemoryAccessSize::HalfWord : MemoryAccessSize::Word));
    if (ptr)
    {
      if (value.size != size)
        EmitStoreGlobal(ptr, value.ViewAsSize(size));
      else
        EmitStoreGlobal(ptr, value);

      return;
    }
  }

  const bool use_fastmem =
    (address_spec ? Bus::CanUseFastmemForAddress(*address_spec) : true) && !SpeculativeIsCacheIsolated();

  if (g_settings.IsUsingFastmem() && use_fastmem && g_settings.cpu_fastmem_rewrite)
  {
    EmitStoreGuestMemoryFastmem(cbi, address, size, value, false);
  }
  else if (!address.IsConstant() && CanUseScratchpadRegion(address_spec) && !SpeculativeIsCacheIsolated())
  {
    EmitStoreGuestMemoryFastmem(cbi, address, size, value, true);
  }
  else if (CanEmitScratchpadAccess(address, address_spec))
  {
    EmitStoreGuestMemoryScratchpad(cbi, address, size, value);
  }
  else
  {
    AddPendingCycles();
    m_register_cache.FlushCallerSavedGuestRegisters(true, true);
    EmitStoreGuestMemorySlowmem(cbi, address, size, value, false);
  }
}

} // namespace CPU::Recompiler
