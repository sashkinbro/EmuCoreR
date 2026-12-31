#pragma once
#include <cstdint>

// How PGXP keeps its values, for its own code and for the code the recompiler generates.
namespace PGXP {

/// What is known of a register or of a word in the memory. Hardly any of them needs a PreciseValue.
enum class ValueState : uint8_t
{
  /// Both coordinates are exactly the halves of the word, and there is no depth. The word itself is where it always is.
  Integer = 0,
  /// The same when it is drawn as it is. But next to a half with a fraction this one isn't a coordinate, and a shift
  /// doesn't turn the bits it moves out into a fraction.
  Unknown = 1,
  /// There is a PreciseValue.
  Precise = 2
};

struct PreciseValue
{
  float x;
  float y;
  float z;
  union
  {
    uint32_t flags;
    uint8_t compFlags[4];
    uint16_t halfFlags[2];
  };
  uint32_t value; // the word it belongs to: another one in its place means that it is out of date
};

struct DelayedLoad
{
  uint32_t reg; // CPU::Reg::count if there is none
  ValueState state;
  PreciseValue value;
};

inline constexpr uint32_t NUM_CPU_REGISTERS = 34; // with hi and lo
inline constexpr uint32_t NUM_GTE_REGISTERS = 32;

/// The memory has a byte with a ValueState for every word of the whole address space, so generated code gets from the
/// base of an access to the state in one step. The RAM and the scratchpad are there in every segment and mirror.
inline constexpr uint32_t MEMORY_STATE_INDEX_BITS = 30;
inline constexpr uint32_t MEMORY_STATE_INDEX_SCRATCHPAD = UINT32_C(0x1F800000) >> 2;

/// Where the state of a register other than hi and lo is.
inline constexpr uint32_t GetRegisterStateShift(uint32_t reg)
{
  return reg * 2u;
}

/// Part of the CPU's state, so that generated code gets at everything with one instruction.
struct Data
{
  /// Two bits for each CPU register, starting with those of r1 at bit 2. As r0 needs none, bit 0 and bit 1 tell whether
  /// hi and lo are precise. Generated code has this in a register of its own.
  uint64_t register_states = 0;
  uint8_t* memory_states = nullptr; // this one, too
  PreciseValue* memory = nullptr; // for every word of the RAM and of the scratchpad behind it
  uint32_t memory_ram_mask = 0;   // of an index
  ValueState gte_data_states[NUM_GTE_REGISTERS] = {}; // 15 has the one of 14
  ValueState gte_control_states[NUM_GTE_REGISTERS] = {};
  PreciseValue cpu_registers[NUM_CPU_REGISTERS] = {};
  PreciseValue gte_data_registers[NUM_GTE_REGISTERS] = {};
  PreciseValue gte_control_registers[NUM_GTE_REGISTERS] = {};
  DelayedLoad load_delay = {};
};

} // namespace PGXP
