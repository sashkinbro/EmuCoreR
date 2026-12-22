#pragma once
#include "core/cpu/cpu_types.h"

#include "vixl/aarch64/constants-aarch64.h"
#include "vixl/aarch64/macro-assembler-aarch64.h"

namespace CPU {

namespace Recompiler {

class CodeGenerator;
class RegisterCache;

enum RegSize : uint8_t
{
  RegSize_8,
  RegSize_16,
  RegSize_32,
  RegSize_64,
};

enum class Condition : uint8_t
{
  Always,
  NotEqual,
  Equal,
  Overflow,
  Greater,
  GreaterEqual,
  LessEqual,
  Less,
  Negative,
  PositiveOrZero,
  Above,      // unsigned variant of Greater
  AboveEqual, // unsigned variant of GreaterEqual
  Below,      // unsigned variant of Less
  BelowEqual, // unsigned variant of LessEqual

  NotZero,
  Zero
};

using HostReg = unsigned;
using CodeEmitter = vixl::aarch64::MacroAssembler;
using LabelType = vixl::aarch64::Label;
constexpr uint32_t HostReg_Count = vixl::aarch64::kNumberOfRegisters;
constexpr HostReg HostReg_Invalid = static_cast<HostReg>(HostReg_Count);
constexpr RegSize HostPointerSize = RegSize_64;

// A reasonable "maximum" number of bytes per instruction.
constexpr uint32_t MAX_NEAR_HOST_BYTES_PER_INSTRUCTION = 64;
constexpr uint32_t MAX_FAR_HOST_BYTES_PER_INSTRUCTION = 128;

// Alignment of code stoarge.
constexpr uint32_t CODE_STORAGE_ALIGNMENT = HOST_PAGE_SIZE;

struct LoadStoreBackpatchInfo
{
  void* host_pc;            // pointer to instruction which will fault
  void* host_slowmem_pc;    // pointer to slowmem callback code
  uint32_t host_code_size;       // size of the fastmem load as well as the add for cycles
  HostReg address_host_reg; // register containing the guest address to load/store
  HostReg value_host_reg;   // register containing the source/destination
  PhysicalMemoryAddress guest_pc;
  uint32_t fault_count;
};

} // namespace Recompiler

} // namespace CPU
