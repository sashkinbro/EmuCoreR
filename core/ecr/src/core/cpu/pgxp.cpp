/***************************************************************************
 *   Original copyright notice from PGXP code from Beetle PSX.             *
 *   Copyright (C) 2016 by iCatButler                                      *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program; if not, write to the                         *
 *   Free Software Foundation, Inc.,                                       *
 *   51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.           *
 ***************************************************************************/

#include "core/cpu/pgxp.h"
#include "common/memory/memory_arena.h"
#include "common/io/state_wrapper.h"
#include "core/cpu/cpu_core.h"
#include "core/cpu/gte_types.h"
#include "core/system/bus.h"
#include "core/system/settings.h"
#include <algorithm>
#include <arm_neon.h>
#include <array>
#include <cassert>
#include <cmath>
#include <cstring>
#include <limits>
#include <sys/mman.h>
namespace PGXP {

// GPU vertex coordinates are 11-bit signed, so a 2048x2048 window covers the
// entire drawable range on both axes. The previous 4096x4096 cache was four
// times larger than it needed to be.
inline constexpr uint32_t VERTEX_CACHE_WIDTH = 0x400 * 2, VERTEX_CACHE_HEIGHT = 0x400 * 2,
                     VERTEX_CACHE_SIZE = VERTEX_CACHE_WIDTH * VERTEX_CACHE_HEIGHT;

// PGXP memory mirrors the console RAM plus the scratchpad, sized from the
// RAM configuration the bus actually booted with (2MB or 8MB).
static uint32_t s_mem_value_count = 0;
static uint32_t s_mem_scratch_offset = 0;
static uint32_t s_mem_allocated_count = 0;

#define NONE 0
#define ALL 0xFFFFFFFF
#define VALID 1
#define VALID_0 (VALID << 0)
#define VALID_1 (VALID << 8)
#define VALID_2 (VALID << 16)
#define VALID_3 (VALID << 24)
#define VALID_01 (VALID_0 | VALID_1)
#define VALID_012 (VALID_0 | VALID_1 | VALID_2)
#define VALID_ALL (VALID_0 | VALID_1 | VALID_2 | VALID_3)

// Byte 2 marks a tracked Z, byte 3 marks it as imprecise (came through an
// operation whose effect on the depth value is unknown).
#define VALID_Z VALID_2
#define TAINTED_Z VALID_3

// Depth values are normalized to the GTE's 16-bit Z range before reaching the
// GPU, so the depth buffer and the perspective divide share one scale.
static constexpr float PGXP_MAX_Z = 65535.0f;

typedef PreciseValue PGXP_value;

typedef union
{
  struct
  {
    uint8_t l, h, h2, h3;
  } b;
  struct
  {
    uint16_t l, h;
  } w;
  struct
  {
    int8_t l, h, h2, h3;
  } sb;
  struct
  {
    int16_t l, h;
  } sw;
  uint32_t d;
  int32_t sd;
} psx_value;

static void PGXP_CacheVertex(int16_t sx, int16_t sy, const PGXP_value& vertex);

static void MakeValid(PGXP_value* pV, uint32_t psxV);
static void Validate(PGXP_value* pV, uint32_t psxV);

static float f16Sign(double in);
static double f16Overflow(double in);

static PGXP_value IntegerValue(uint32_t raw);

static const PGXP_value PGXP_value_invalid = {0.f, 0.f, 0.f, {0}, 0};
static const PGXP_value PGXP_value_zero = {0.f, 0.f, 0.f, {VALID_01}, 0};
static constexpr uint32_t NO_LOAD_DELAY = static_cast<uint32_t>(CPU::Reg::count);
static DelayedLoad s_next_load_delay;

static constexpr Data& s_data = CPU::g_state.pgxp;
static constexpr PGXP_value (&CPU_reg)[NUM_CPU_REGISTERS] = s_data.cpu_registers;
static constexpr DelayedLoad& s_load_delay = s_data.load_delay;
static constexpr PGXP_value*& Mem = s_data.memory;
static PGXP_value CP0_reg[32];

// GTE registers
static constexpr PGXP_value (&GTE_data_reg)[NUM_GTE_REGISTERS] = s_data.gte_data_registers;
static constexpr PGXP_value (&GTE_ctrl_reg)[NUM_GTE_REGISTERS] = s_data.gte_control_registers;
static constexpr ValueState (&GTE_data_state)[NUM_GTE_REGISTERS] = s_data.gte_data_states;
static constexpr ValueState (&GTE_ctrl_state)[NUM_GTE_REGISTERS] = s_data.gte_control_states;

static void ResetLoadDelay()
{
  s_load_delay = {NO_LOAD_DELAY, ValueState::Integer, PGXP_value_invalid};
  s_next_load_delay = s_load_delay;
}

static PGXP_value* vertexCache = nullptr;

struct GPUVertexSnapshot
{
  PGXP_value value;
  uint32_t token;
};
static_assert(sizeof(GPUVertexSnapshot) == 24);
static constexpr uint32_t GPU_VERTEX_TOKEN_BASE = 0x1e000000u;
static constexpr uint32_t GPU_VERTEX_SEQUENCE_MASK = 0x00ffffffu;
static std::array<GPUVertexSnapshot, GPU_VERTEX_SNAPSHOT_COUNT> s_gpu_vertices{};
static uint32_t s_gpu_vertex_sequence = 0;
static PGXP_value s_gpu_write = PGXP_value_invalid;

static void ResetGPUVertices()
{
  s_gpu_vertices.fill({});
  s_gpu_write = PGXP_value_invalid;
  // A reset abandons old handles, even if native GPU words remain queued.
  s_gpu_vertex_sequence = (s_gpu_vertex_sequence + GPU_VERTEX_SNAPSHOT_COUNT) & GPU_VERTEX_SEQUENCE_MASK;
}

static bool DoGPUVertices(StateWrapper& sw)
{
  if (sw.GetVersion() < 57)
  {
    if (sw.IsReading())
      ResetGPUVertices();
    return !sw.HasError();
  }

  if (sw.IsReading())
  {
    s_gpu_vertices.fill({});
    s_gpu_write = PGXP_value_invalid;
  }
  sw.Do(&s_gpu_vertex_sequence);
  if (sw.HasError() || s_gpu_vertex_sequence > GPU_VERTEX_SEQUENCE_MASK)
    return false;

  // Only populated slots are serialized, keeping empty runahead states small.
  std::array<GPUVertexSnapshot, 64> values;
  for (uint32_t base = 0; base < GPU_VERTEX_SNAPSHOT_COUNT; base += 64)
  {
    uint64_t mask = 0;
    uint32_t count = 0;
    if (sw.IsWriting())
    {
      for (uint32_t offset = 0; offset < 64; offset++)
      {
        const auto& entry = s_gpu_vertices[base + offset];
        if ((entry.value.flags & VALID_01) == VALID_01)
        {
          mask |= uint64_t(1) << offset;
          values[count++] = entry;
        }
      }
    }
    sw.Do(&mask);
    if (sw.IsReading())
    {
      for (uint32_t offset = 0; offset < 64; offset++)
        count += static_cast<uint32_t>((mask >> offset) & 1u);
    }
    sw.DoBytes(values.data(), sizeof(GPUVertexSnapshot) * count);
    if (sw.HasError())
      return false;
    if (sw.IsReading())
    {
      uint32_t index = 0;
      for (uint32_t offset = 0; offset < 64; offset++)
      {
        if ((mask & (uint64_t(1) << offset)) == 0)
          continue;
        const auto& entry = values[index++];
        if ((entry.token & 0xff000000u) != GPU_VERTEX_TOKEN_BASE ||
            (entry.token & (GPU_VERTEX_SNAPSHOT_COUNT - 1u)) != base + offset)
          return false;
        s_gpu_vertices[base + offset] = entry;
      }
    }
  }
  return !sw.HasError();
}

ALWAYS_INLINE_RELEASE void MakeValid(PGXP_value* pV, uint32_t psxV)
{
  if (VALID_01 != (pV->flags & VALID_01))
  {
    if ((pV->flags & VALID_01) == 0)
    {
      pV->z = 0.f;
      pV->flags &= ~(VALID_Z | TAINTED_Z);
    }
    if ((pV->flags & VALID_0) == 0)
      pV->x = static_cast<float>(static_cast<int16_t>(static_cast<uint16_t>(psxV)));
    if ((pV->flags & VALID_1) == 0)
      pV->y = static_cast<float>(static_cast<int16_t>(static_cast<uint16_t>(psxV >> 16)));
    pV->flags |= VALID_01;
    pV->value = psxV;
  }
}

ALWAYS_INLINE_RELEASE void Validate(PGXP_value* pV, uint32_t psxV)
{
  // assume pV is not NULL
  if (pV->value != psxV)
    pV->flags = 0;
}

ALWAYS_INLINE_RELEASE static bool IsSameFloat(float a, float b)
{
  return std::memcmp(&a, &b, sizeof(a)) == 0; // not the same for -0
}

// Writes the coordinates with the flags at once. They are often copied as a whole right after, and a load can't take its
// data from several stores that are still on their way.
ALWAYS_INLINE_RELEASE static void StoreValue(PGXP_value& target, const PGXP_value& value)
{
  static_assert(offsetof(PGXP_value, x) == 0 && offsetof(PGXP_value, y) == 4 && offsetof(PGXP_value, z) == 8 &&
                offsetof(PGXP_value, flags) == 12);
  float32x4_t coordinates = vdupq_n_f32(value.x);
  coordinates = vsetq_lane_f32(value.y, coordinates, 1);
  coordinates = vsetq_lane_f32(value.z, coordinates, 2);
  vst1q_u32(reinterpret_cast<uint32_t*>(&target), vsetq_lane_u32(value.flags, vreinterpretq_u32_f32(coordinates), 3));
  target.value = value.value;
}

// What describes the value best.
ALWAYS_INLINE_RELEASE static ValueState GetState(const PGXP_value& value)
{
  if (value.flags == 0)
    return ValueState::Unknown;
  if (value.flags == VALID_01 && IsSameFloat(value.x, static_cast<float>(static_cast<int16_t>(value.value))) &&
      IsSameFloat(value.y, static_cast<float>(static_cast<int16_t>(value.value >> 16))))
  {
    return ValueState::Integer;
  }
  return ValueState::Precise;
}

// The value of something that has none here.
ALWAYS_INLINE_RELEASE static PGXP_value GetPlainValue(ValueState state, uint32_t raw)
{
  if (state == ValueState::Integer)
    return IntegerValue(raw);
  return {0.f, 0.f, 0.f, {0}, raw};
}

// A value and its state in two places, as the registers of the GTE have them. An old value is forgotten.
ALWAYS_INLINE_RELEASE static PGXP_value ReadValue(ValueState& state, const PGXP_value& value, uint32_t raw)
{
  if (state == ValueState::Precise)
  {
    if (value.value == raw)
      return value;
    state = ValueState::Unknown;
  }
  return GetPlainValue(state, raw);
}

ALWAYS_INLINE_RELEASE static void WriteValue(ValueState& state, PGXP_value& value, const PGXP_value& source)
{
  state = GetState(source);
  if (state == ValueState::Precise)
    StoreValue(value, source);
}

ALWAYS_INLINE_RELEASE static ValueState GetRegisterState(uint32_t reg)
{
  if (reg >= 32)
    return ((s_data.register_states >> (reg - 32)) & 1u) ? ValueState::Precise : ValueState::Integer;
  return (reg != 0) ? static_cast<ValueState>((s_data.register_states >> (reg * 2)) & 3u) : ValueState::Integer;
}

ALWAYS_INLINE_RELEASE static void SetRegisterState(uint32_t reg, ValueState state)
{
  if (reg >= 32)
  {
    const uint64_t bit = UINT64_C(1) << (reg - 32);
    s_data.register_states = (s_data.register_states & ~bit) | ((state == ValueState::Precise) ? bit : 0);
  }
  else if (reg != 0)
  {
    s_data.register_states =
      (s_data.register_states & ~(UINT64_C(3) << (reg * 2))) | (static_cast<uint64_t>(state) << (reg * 2));
  }
}

// The operand of an instruction.
ALWAYS_INLINE_RELEASE static PGXP_value ReadRegister(uint32_t reg, uint32_t raw)
{
  ValueState state = GetRegisterState(reg);
  if (state == ValueState::Precise)
  {
    if (CPU_reg[reg].value == raw)
      return CPU_reg[reg];
    state = ValueState::Unknown;
    SetRegisterState(reg, state);
  }
  return GetPlainValue(state, raw);
}

// r0 stays the integer it is.
ALWAYS_INLINE_RELEASE static void WriteRegister(uint32_t reg, const PGXP_value& value)
{
  if (reg == 0)
    return;
  const ValueState state = GetState(value);
  SetRegisterState(reg, state);
  if (state == ValueState::Precise)
    StoreValue(CPU_reg[reg], value);
}

ALWAYS_INLINE_RELEASE static void WriteInteger(uint32_t reg)
{
  SetRegisterState(reg, ValueState::Integer);
}

static constexpr uint32_t REG_HI = static_cast<uint32_t>(CPU::Reg::hi);
static constexpr uint32_t REG_LO = static_cast<uint32_t>(CPU::Reg::lo);

enum class ZState : uint8_t
{
  Missing,
  Tainted,
  Precise,
};

ALWAYS_INLINE_RELEASE ZState GetZState(const PGXP_value& v)
{
  if ((v.flags & VALID_Z) == 0)
    return ZState::Missing;

  return (v.flags & TAINTED_Z) ? ZState::Tainted : ZState::Precise;
}

ALWAYS_INLINE_RELEASE void ClearZ(PGXP_value& v)
{
  v.flags &= ~(VALID_Z | TAINTED_Z);
}

ALWAYS_INLINE_RELEASE void SetZ(PGXP_value& v, float z, bool tainted)
{
  v.z = z;
  v.flags = (v.flags & ~(VALID_Z | TAINTED_Z)) | VALID_Z | (tainted ? TAINTED_Z : 0u);
}

ALWAYS_INLINE_RELEASE void CopyZState(PGXP_value& dst, const PGXP_value& src)
{
  dst.z = src.z;
  dst.flags = (dst.flags & ~(VALID_Z | TAINTED_Z)) | (src.flags & (VALID_Z | TAINTED_Z));
}

ALWAYS_INLINE_RELEASE void TaintZ(PGXP_value& v)
{
  if (v.flags & VALID_Z)
    v.flags |= TAINTED_Z;
}

// Keep the best available Z: a precise one beats an imprecise one, and any
// tracked Z beats none.
ALWAYS_INLINE_RELEASE void AdoptZ(PGXP_value& dst, const PGXP_value& src)
{
  const ZState src_state = GetZState(src);
  if (src_state == ZState::Missing)
    return;

  const ZState dst_state = GetZState(dst);
  if (dst_state == ZState::Precise || (dst_state == ZState::Tainted && src_state == ZState::Tainted))
    return;

  CopyZState(dst, src);
}

// Z for add/sub: the tracked depth belongs to the vertex the value came from,
// not to the packed components, so it must not be summed. Keep the first
// operand's Z and fall back to the second only when the first has none.
ALWAYS_INLINE_RELEASE void CombineZ(PGXP_value& dst, const PGXP_value& a, const PGXP_value& b)
{
  dst.flags &= ~(VALID_Z | TAINTED_Z);
  AdoptZ(dst, a);
  AdoptZ(dst, b);
}

// What is left of a component in 16.16 bits with a sign.
ALWAYS_INLINE_RELEASE float f16Sign(double in)
{
  // The conversion ends at 2^47. Only a division or a large shift gets there, and only the low bits survive.
  if (!(std::fabs(in) < 70368744177664.0))
  {
    if (!std::isfinite(in))
      return 0.f;
    in = std::fmod(in, 65536.0);
  }
  return vcvts_n_f32_s32(static_cast<int32_t>(vcvtd_n_s64_f64(in, 16)), 16);
}
// The functions below take both components at once. They are for sums of two values, which never get near the limits above.
ALWAYS_INLINE_RELEASE static float32x2_t GetCoordinates(const PGXP_value& v)
{
  return vset_lane_f32(v.y, vdup_n_f32(v.x), 1);
}

ALWAYS_INLINE_RELEASE static float32x2_t MakeLowUnsigned(float32x2_t coordinates)
{
  const uint32x2_t range = vcreate_u32(0x47800000u); // 65536.0f and 0
  return vadd_f32(coordinates, vreinterpret_f32_u32(vand_u32(vcltz_f32(coordinates), range)));
}

// The high component gets the carry first, which is a whole number.
ALWAYS_INLINE_RELEASE static void SetSignedSum(PGXP_value& ret, float32x2_t a, float32x2_t b, int32_t carry)
{
  const float32x2_t with_carry = vadd_f32(b, vcvt_f32_s32(vset_lane_s32(carry, vdup_n_s32(0), 1)));
  const int64x2_t sum = vcvtq_n_s64_f64(vcvt_f64_f32(vadd_f32(a, with_carry)), 16);
  const float32x2_t result = vcvt_n_f32_s32(vmovn_s64(sum), 16);
  ret.x = vget_lane_f32(result, 0);
  ret.y = vget_lane_f32(result, 1);
}
ALWAYS_INLINE_RELEASE double f16Overflow(double in)
{
  if (!std::isfinite(in))
    return 0.0;
  if (in >= 0.0 && in < 65536.0)
    return 0.0;
  return std::floor(std::trunc(in) / 65536.0);
}

ALWAYS_INLINE_RELEASE static ValueState& GetMemoryState(uint32_t addr)
{
  static_assert(sizeof(ValueState) == 1);
  return reinterpret_cast<ValueState*>(s_data.memory_states)[addr >> 2];
}

// Null where there are no precise values.
ALWAYS_INLINE_RELEASE static PGXP_value* GetPtr(uint32_t addr)
{
  const uint32_t paddr = (addr & CPU::PHYSICAL_MEMORY_ADDRESS_MASK);
  if (paddr < Bus::RAM_MIRROR_END)
    return &Mem[(paddr & Bus::g_ram_mask) >> 2];

  // in KUSEG and KSEG0
  if ((addr & UINT32_C(0x7FFFFFFF) & CPU::DCACHE_LOCATION_MASK) == CPU::DCACHE_LOCATION)
    return &Mem[s_mem_scratch_offset + ((addr & CPU::DCACHE_OFFSET_MASK) >> 2)];

  return nullptr;
}

// The one of the word at addr if it is precise.
ALWAYS_INLINE_RELEASE static PGXP_value* GetPreciseMemory(uint32_t addr)
{
  return (GetMemoryState(addr) == ValueState::Precise) ? GetPtr(addr) : nullptr;
}

// The word that is really in the memory.
static uint32_t ReadRealWord(uint32_t addr)
{
  const uint32_t paddr = addr & CPU::PHYSICAL_MEMORY_ADDRESS_MASK;
  const uint8_t* const word = (paddr < Bus::RAM_MIRROR_END) ?
                                &Bus::g_ram[paddr & Bus::g_ram_mask & ~3u] :
                                &CPU::g_state.dcache[addr & CPU::DCACHE_OFFSET_MASK & ~3u];
  uint32_t value;
  std::memcpy(&value, word, sizeof(value));
  return value;
}

ALWAYS_INLINE_RELEASE static PGXP_value ReadMemory(uint32_t addr, uint32_t value)
{
  ValueState& state = GetMemoryState(addr);
  const PGXP_value* const memory = GetPreciseMemory(addr);
  if (!memory)
    return GetPlainValue(state, value);
  return ReadValue(state, *memory, value);
}

ALWAYS_INLINE_RELEASE static PGXP_value ReadMemory16(uint32_t addr, uint32_t value)
{
  PGXP_value* const memory = GetPreciseMemory(addr);
  if (!memory)
    return IntegerValue(value);

  const uint32_t shift = (addr & 2u) * 8u;
  const uint32_t valid_mask = shift ? VALID_1 : VALID_0;
  if (static_cast<uint16_t>(memory->value >> shift) != static_cast<uint16_t>(value))
  {
    memory->flags &= ~valid_mask;
    if (memory->flags == 0)
      GetMemoryState(addr) = ValueState::Unknown;
  }
  const float component = shift ? memory->y : memory->x;
  const bool precise = (memory->flags & valid_mask) != 0 && std::isfinite(component);
  PGXP_value dest = *memory;
  dest.x = precise ? component : static_cast<float>(static_cast<int16_t>(value));
  // Sign/zero extension is an integer CPU operation. Fractional coordinates
  // can cross zero while their native halfword retains a different sign.
  dest.y = static_cast<float>(static_cast<int16_t>(value >> 16));
  dest.value = value;
  dest.flags |= VALID_01;
  if (precise)
    TaintZ(dest);
  else
    ClearZ(dest);
  return dest;
}

// The state is kept for every address, as generated code doesn't look at it. Precise values are not.
ALWAYS_INLINE_RELEASE static void WriteMemory(uint32_t addr, const PGXP_value& value)
{
  ValueState state = GetState(value);
  if (state == ValueState::Precise)
  {
    if (PGXP_value* const memory = GetPtr(addr))
      StoreValue(*memory, value);
    else
      state = ValueState::Unknown;
  }
  GetMemoryState(addr) = state;
}

ALWAYS_INLINE_RELEASE static void WriteWord(uint32_t addr, const PGXP_value& value)
{
  if ((addr & CPU::PHYSICAL_MEMORY_ADDRESS_MASK) == 0x1f801810u)
  {
    const uint32_t segment = addr >> 29;
    if (segment == 5 || ((segment == 0 || segment == 4) && !CPU::g_state.cop0_regs.sr.Isc))
      s_gpu_write = value;
  }
  WriteMemory(addr, value);
}

ALWAYS_INLINE_RELEASE static void WriteMemory16(uint32_t addr, const PGXP_value& src)
{
  if (!GetPtr(addr))
  {
    GetMemoryState(addr) = ValueState::Unknown;
    return;
  }

  const PGXP_value* const memory = GetPreciseMemory(addr);
  PGXP_value dest = memory ? *memory : GetPlainValue(GetMemoryState(addr), ReadRealWord(addr));
  const uint32_t other_valid = (addr & 2u) ? VALID_0 : VALID_1;
  const bool conflicting_depth =
    (dest.flags & other_valid) != 0 && (dest.flags & src.flags & VALID_Z) != 0 && dest.z != src.z;
  const uint16_t half = static_cast<uint16_t>(src.value);
  if ((addr & 2u) != 0)
  {
    dest.y = src.x;
    dest.compFlags[1] = src.compFlags[0];
    dest.value = (dest.value & UINT32_C(0x0000FFFF)) | (static_cast<uint32_t>(half) << 16);
  }
  else
  {
    dest.x = src.x;
    dest.compFlags[0] = src.compFlags[0];
    dest.value = (dest.value & UINT32_C(0xFFFF0000)) | static_cast<uint32_t>(half);
  }

  if (conflicting_depth)
    ClearZ(dest);
  else if ((src.flags & VALID_Z) != 0)
    CopyZState(dest, src);
  TaintZ(dest);
  WriteMemory(addr, dest);
}

// The pages come zeroed again when they are next used, which few of them are.
static void ClearVertexCache()
{
  if (vertexCache && madvise(vertexCache, sizeof(PGXP_value) * VERTEX_CACHE_SIZE, MADV_DONTNEED) != 0)
    std::memset(vertexCache, 0, sizeof(PGXP_value) * VERTEX_CACHE_SIZE);
}

static void ClearRegisters()
{
  s_data.register_states = 0;
  for (uint32_t reg = 1; reg < 32; reg++)
    SetRegisterState(reg, ValueState::Unknown);
  std::memset(CP0_reg, 0, sizeof(CP0_reg));
  std::memset(GTE_data_state, static_cast<int>(ValueState::Unknown), sizeof(GTE_data_state));
  std::memset(GTE_ctrl_state, static_cast<int>(ValueState::Unknown), sizeof(GTE_ctrl_state));
}

// The states of all addresses, with those of the RAM and the scratchpad as often as these are there.
static constexpr size_t MEMORY_STATES_SIZE = size_t(1) << MEMORY_STATE_INDEX_BITS;
static constexpr size_t MEMORY_STATES_RAM_SIZE = Bus::RAM_MIRROR_END / sizeof(uint32_t);
static_assert(MEMORY_STATE_INDEX_SCRATCHPAD == CPU::DCACHE_LOCATION / sizeof(uint32_t));

// An access can start from a base on the other side of address 0. Its offset leads no further than this.
static constexpr size_t MEMORY_STATES_GUARD_SIZE = 64 * 1024;
static_assert(MEMORY_STATES_GUARD_SIZE >= 0x8000 / sizeof(uint32_t) && MEMORY_STATES_GUARD_SIZE % HOST_PAGE_SIZE == 0);
static Common::MemoryArena s_memory_states_arena;

static void ClearMemory()
{
  if (!Mem)
    return;
  const int state = static_cast<int>(ValueState::Unknown);
  std::memset(s_data.memory_states, state, s_mem_scratch_offset);
  std::memset(s_data.memory_states + MEMORY_STATE_INDEX_SCRATCHPAD, state, CPU::DCACHE_SIZE / sizeof(uint32_t));
}

static void FreeMemory()
{
  std::free(Mem);
  Mem = nullptr;
  if (s_data.memory_states)
  {
    Common::MemoryArena::ReleaseReservation(s_data.memory_states - MEMORY_STATES_GUARD_SIZE,
                                            MEMORY_STATES_SIZE + MEMORY_STATES_GUARD_SIZE * 2);
  }
  s_data.memory_states = nullptr;
  s_memory_states_arena.Destroy();
  s_mem_allocated_count = 0;
}

static bool AllocateMemoryStates(size_t ram_states)
{
  void* const reservation = Common::MemoryArena::Reserve(MEMORY_STATES_SIZE + MEMORY_STATES_GUARD_SIZE * 2);
  if (!reservation)
    return false;
  uint8_t* const states = static_cast<uint8_t*>(reservation) + MEMORY_STATES_GUARD_SIZE;
  s_data.memory_states = states;

  // The arena has the states of the RAM, of the scratchpad and of the end of the address space. Of the others only the
  // pages that the software uses take memory.
  const size_t scratchpad_offset = ram_states;
  const size_t end_offset = scratchpad_offset + MEMORY_STATES_GUARD_SIZE;
  if (!s_memory_states_arena.Create(end_offset + MEMORY_STATES_GUARD_SIZE, true, false) ||
      !Common::MemoryArena::SetPageProtection(states, MEMORY_STATES_SIZE, true, true, false))
  {
    return false;
  }
  const auto map = [](size_t offset, size_t size, uint8_t* where) {
    return s_memory_states_arena.CreateViewPtr(offset, size, true, false, where) != nullptr;
  };
  if (!map(0, MEMORY_STATES_GUARD_SIZE, states + MEMORY_STATES_SIZE) ||
      !map(end_offset, MEMORY_STATES_GUARD_SIZE, states + MEMORY_STATES_SIZE - MEMORY_STATES_GUARD_SIZE) ||
      !map(end_offset, MEMORY_STATES_GUARD_SIZE, states - MEMORY_STATES_GUARD_SIZE))
  {
    return false;
  }
  for (const uint32_t segment : {UINT32_C(0x00000000), UINT32_C(0x80000000), UINT32_C(0xA0000000)})
  {
    uint8_t* const segment_states = states + segment / sizeof(uint32_t);
    for (size_t offset = 0; offset < MEMORY_STATES_RAM_SIZE; offset += ram_states)
    {
      if (!map(0, ram_states, segment_states + offset))
        return false;
    }
    if (!map(scratchpad_offset, HOST_PAGE_SIZE, segment_states + MEMORY_STATE_INDEX_SCRATCHPAD))
      return false;
  }
  return true;
}

// Sizes the precise values by the RAM the bus actually booted with, which can be 2 or 8 MB.
static void EnsureMemory()
{
  const uint32_t ram_size = (Bus::g_ram_size != 0) ? Bus::g_ram_size : Bus::RAM_8MB_SIZE;
  s_mem_scratch_offset = ram_size / 4;
  s_data.memory_ram_mask = s_mem_scratch_offset - 1u;
  s_mem_value_count = s_mem_scratch_offset + (CPU::DCACHE_SIZE / 4);

  if (Mem && s_mem_allocated_count != s_mem_value_count)
    FreeMemory();
  if (Mem)
    return;

  Mem = static_cast<PGXP_value*>(std::calloc(s_mem_value_count, sizeof(PGXP_value)));
  if (!Mem || !AllocateMemoryStates(s_mem_scratch_offset))
  {
    std::fprintf(stderr, "Failed to allocate PGXP memory\n");
    std::abort();
  }
  s_mem_allocated_count = s_mem_value_count;
  ClearMemory();
}

void InvalidateMemory(uint32_t ram_address, uint32_t word_count)
{
  if (!Mem)
    return;
  const int state = static_cast<int>(ValueState::Unknown);
  const uint32_t first = (ram_address & Bus::g_ram_mask) / sizeof(uint32_t);
  const uint32_t count = std::min(word_count, s_mem_scratch_offset - first);
  std::memset(s_data.memory_states + first, state, count);
  std::memset(s_data.memory_states, state, std::min(word_count - count, first)); // after the end of the RAM
}

void Initialize(bool gpu_restarts)
{
  ResetLoadDelay();
  ResetGPUVertices();
  ClearRegisters();

  EnsureMemory();
  ClearMemory();

  if (gpu_restarts)
    s_gpu_vertex_sequence = 0;

  if (g_settings.gpu_pgxp_vertex_cache && !vertexCache)
  {
    void* const cache = mmap(nullptr, sizeof(PGXP_value) * VERTEX_CACHE_SIZE, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (cache != MAP_FAILED)
      vertexCache = static_cast<PGXP_value*>(cache);
    else
      g_settings.gpu_pgxp_vertex_cache = false;
  }
  else
  {
    ClearVertexCache();
  }
}

void Reset()
{
  ResetLoadDelay();
  ResetGPUVertices();
  ClearRegisters();

  ClearMemory();
  ClearVertexCache();
}

void Shutdown()
{
  ResetLoadDelay();
  ResetGPUVertices();
  if (vertexCache)
  {
    munmap(vertexCache, sizeof(PGXP_value) * VERTEX_CACHE_SIZE);
    vertexCache = nullptr;
  }
  FreeMemory();
  ClearRegisters();
}

void OnStateWithoutPGXPLoaded()
{
  // the state may have another size of RAM
  if (g_settings.gpu_pgxp_enable)
    EnsureMemory();
  Reset();
}

// Save states hold every value with its coordinates, in an order that has grown. There the ones nothing is known of have no
// flags. raw is the word it has now, for one that has none of its own.
static void DoValue(StateWrapper& sw, ValueState& state, PGXP_value& value, uint32_t raw)
{
  PGXP_value whole = (state == ValueState::Precise) ? value : GetPlainValue(state, raw);
  sw.DoBytes(&whole, sizeof(whole));
  if (sw.IsReading())
    WriteValue(state, value, whole);
}

static void DoRegisters(StateWrapper& sw)
{
  for (uint32_t reg = 0; reg < NUM_CPU_REGISTERS; reg++)
  {
    ValueState state = GetRegisterState(reg);
    DoValue(sw, state, CPU_reg[reg], CPU::g_state.regs.r[reg]);
    if (sw.IsReading())
      SetRegisterState(reg, state);
  }
  sw.DoBytes(CP0_reg, sizeof(CP0_reg));
  for (uint32_t reg = 0; reg < NUM_GTE_REGISTERS; reg++)
  {
    const uint32_t source = (reg == 15) ? 14 : reg;
    DoValue(sw, GTE_data_state[source], GTE_data_reg[source], CPU::g_state.gte_regs.r32[source]);
  }
  for (uint32_t reg = 0; reg < NUM_GTE_REGISTERS; reg++)
    DoValue(sw, GTE_ctrl_state[reg], GTE_ctrl_reg[reg], CPU::g_state.gte_regs.r32[32 + reg]);
}

static void DoMemoryValues(StateWrapper& sw)
{
  std::array<PGXP_value, 256> values;
  static_assert(CPU::DCACHE_SIZE / sizeof(uint32_t) == values.size());
  for (uint32_t base = 0; base < s_mem_value_count; base += static_cast<uint32_t>(values.size()))
  {
    const bool ram = base < s_mem_scratch_offset;
    ValueState* const states = reinterpret_cast<ValueState*>(s_data.memory_states) +
                               (ram ? base : (MEMORY_STATE_INDEX_SCRATCHPAD + base - s_mem_scratch_offset));
    if (sw.IsWriting())
    {
      std::array<uint32_t, 256> words;
      static_assert(sizeof(words) == CPU::DCACHE_SIZE);
      std::memcpy(words.data(), ram ? &Bus::g_ram[base * sizeof(uint32_t)] : CPU::g_state.dcache.data(), sizeof(words));
      for (uint32_t i = 0; i < values.size(); i++)
        values[i] = (states[i] == ValueState::Precise) ? Mem[base + i] : GetPlainValue(states[i], words[i]);
    }
    sw.DoBytes(values.data(), sizeof(values));
    if (sw.IsReading())
    {
      for (uint32_t i = 0; i < values.size(); i++)
        WriteValue(states[i], Mem[base + i], values[i]);
    }
  }
}

static bool DoLoadDelay(StateWrapper& sw)
{
  if (sw.GetVersion() < 58)
  {
    if (sw.IsReading())
    {
      ResetLoadDelay();
      // Older states wrote precision at issue time. Neither the old visible
      // value nor the pending geometry can be recovered reliably.
      for (CPU::Reg reg : {CPU::g_state.load_delay_reg, CPU::g_state.next_load_delay_reg})
      {
        if (static_cast<uint32_t>(reg) < 32)
          SetRegisterState(static_cast<uint32_t>(reg), ValueState::Unknown);
      }
    }
    return !sw.HasError();
  }
  for (DelayedLoad* load : {&s_load_delay, &s_next_load_delay})
  {
    if (sw.IsWriting() && load->reg == NO_LOAD_DELAY)
    {
      // What the last load has left behind says nothing, and depends on how the code was compiled.
      DelayedLoad none = {NO_LOAD_DELAY, ValueState::Integer, PGXP_value_invalid};
      sw.Do(&none.reg);
      DoValue(sw, none.state, none.value, 0);
      continue;
    }

    sw.Do(&load->reg);
    DoValue(sw, load->state, load->value,
            (load == &s_load_delay) ? CPU::g_state.load_delay_value : CPU::g_state.next_load_delay_value);
    if (sw.HasError() || (load->reg != NO_LOAD_DELAY && (load->reg == 0 || load->reg >= 32)))
      return false;
  }
  return true;
}

bool DoState(StateWrapper& sw)
{
  bool has_state = g_settings.gpu_pgxp_enable;
  sw.Do(&has_state);

  if (!has_state)
  {
    if (sw.IsReading())
      OnStateWithoutPGXPLoaded();

    return !sw.HasError();
  }

  EnsureMemory();
  DoRegisters(sw);
  DoMemoryValues(sw);

  // The vertex cache is a derived lookup table; let it rebuild instead of
  // serializing another cache-sized buffer into every state.
  if (sw.IsReading())
    ClearVertexCache();

  return DoGPUVertices(sw) && DoLoadDelay(sw);
}

bool DoMemoryState(StateWrapper& sw)
{
  bool has_state = g_settings.gpu_pgxp_enable;
  sw.Do(&has_state);
  if (!has_state)
  {
    if (sw.IsReading())
      OnStateWithoutPGXPLoaded();
    return !sw.HasError();
  }

  EnsureMemory();
  if (sw.IsReading())
    Reset();
  DoRegisters(sw);

  // The states of the whole memory, and then only the values that are precise.
  sw.DoBytes(s_data.memory_states, s_mem_scratch_offset);
  sw.DoBytes(s_data.memory_states + MEMORY_STATE_INDEX_SCRATCHPAD, CPU::DCACHE_SIZE / sizeof(uint32_t));
  if (sw.HasError())
    return false;
  const auto do_values = [&sw](const uint8_t* states, PGXP_value* values, uint32_t count) {
    constexpr uint64_t PRECISE = UINT64_C(0x0101010101010101) * static_cast<uint8_t>(ValueState::Precise);
    for (uint32_t base = 0; base < count; base += sizeof(uint64_t))
    {
      uint64_t eight;
      std::memcpy(&eight, &states[base], sizeof(eight));
      for (eight &= PRECISE; eight != 0; eight &= eight - 1)
        sw.DoBytes(&values[base + static_cast<uint32_t>(__builtin_ctzll(eight)) / 8u], sizeof(PGXP_value));
    }
  };
  do_values(s_data.memory_states, Mem, s_mem_scratch_offset);
  do_values(s_data.memory_states + MEMORY_STATE_INDEX_SCRATCHPAD, Mem + s_mem_scratch_offset,
            CPU::DCACHE_SIZE / sizeof(uint32_t));
  return DoGPUVertices(sw) && DoLoadDelay(sw);
}

// Instruction register decoding
#define op(_instr) (_instr >> 26) // The op part of the instruction register
#define func(_instr) ((_instr)&0x3F) // The funct part of the instruction register
#define sa(_instr) ((_instr >> 6) & 0x1F) // The sa part of the instruction register
#define rd(_instr) ((_instr >> 11) & 0x1F) // The rd part of the instruction register
#define rt(_instr) ((_instr >> 16) & 0x1F) // The rt part of the instruction register
#define rs(_instr) ((_instr >> 21) & 0x1F) // The rs part of the instruction register
#define imm(_instr) (_instr & 0xFFFF) // The immediate part of the instruction register

#define SX0 (GTE_data_reg[12].x)
#define SY0 (GTE_data_reg[12].y)
#define SX1 (GTE_data_reg[13].x)
#define SY1 (GTE_data_reg[13].y)
#define SX2 (GTE_data_reg[14].x)
#define SY2 (GTE_data_reg[14].y)

#define SXY0 (GTE_data_reg[12])
#define SXY1 (GTE_data_reg[13])
#define SXY2 (GTE_data_reg[14])

void GTE_PushDataFIFO(uint32_t first, uint32_t count)
{
  // Called before the native FIFO moves, so each source can be validated
  // against its current bits before its precision follows it to the left.
  for (uint32_t offset = 1; offset < count; offset++)
  {
    const uint32_t source = first + offset;
    if (GTE_data_state[source] == ValueState::Precise)
      GTE_data_reg[source - 1] = ReadValue(GTE_data_state[source], GTE_data_reg[source], CPU::g_state.gte_regs.dr32[source]);
    GTE_data_state[source - 1] = GTE_data_state[source];
  }
  GTE_data_state[first + count - 1] = ValueState::Integer;
}

// For a FIFO that has moved on already
ALWAYS_INLINE_RELEASE static void FinishDataFIFO(uint32_t first, uint32_t end, uint32_t count)
{
  for (uint32_t index = first; index < end; index++)
  {
    const uint32_t source = index + count;
    GTE_data_state[index] = (source < end) ? GTE_data_state[source] : ValueState::Integer;
    if (GTE_data_state[index] == ValueState::Precise)
    {
      GTE_data_reg[index] = GTE_data_reg[source];
      ReadValue(GTE_data_state[index], GTE_data_reg[index], CPU::g_state.gte_regs.dr32[index]);
    }
  }
}

void GTE_FinishProjection(uint32_t vertices)
{
  FinishDataFIFO(16, 20, vertices);
  // IR0 to IR3 and MAC0 to MAC3
  for (const uint32_t index : {8u, 24u})
    std::memset(&GTE_data_state[index], static_cast<int>(ValueState::Integer), 4);
}

void GTE_FinishColors(uint32_t count)
{
  FinishDataFIFO(20, 23, count);
  // IR1 to IR3 and MAC1 to MAC3
  for (const uint32_t index : {9u, 25u})
    std::memset(&GTE_data_state[index], static_cast<int>(ValueState::Integer), 3);
}

static void PushSXY()
{
  SXY0 = SXY1;
  SXY1 = SXY2;
  GTE_data_state[12] = GTE_data_state[13];
  GTE_data_state[13] = GTE_data_state[14];
}

void GTE_PushSXYZ2f(float x, float y, float z, uint32_t v)
{
  // push values down FIFO
  PushSXY();

  uint32_t flags = (std::isfinite(x) && std::isfinite(y)) ? VALID_01 : 0;
  if (std::isfinite(z) && z > 0.f)
    flags |= VALID_Z;
  const PGXP_value vertex = {x, y, z, {flags}, v};
  StoreValue(SXY2, vertex);
  GTE_data_state[14] = ValueState::Precise;

  if (g_settings.gpu_pgxp_vertex_cache)
    PGXP_CacheVertex(static_cast<int16_t>(static_cast<uint16_t>(v)), static_cast<int16_t>(static_cast<uint16_t>(v >> 16)), vertex);
}

void GTE_SetSXYZ(float32x4_t x, float32x4_t y, float32x4_t z, const uint32_t* sxy)
{
  const float32x4_t flags = vreinterpretq_f32_u32(vdupq_n_u32(VALID_012));
  const float32x4_t xz_low = vzip1q_f32(x, z), xz_high = vzip2q_f32(x, z);
  const float32x4_t yf_low = vzip1q_f32(y, flags), yf_high = vzip2q_f32(y, flags);
  const float32x4_t vertices[3] = {vzip1q_f32(xz_low, yf_low), vzip2q_f32(xz_low, yf_low), vzip1q_f32(xz_high, yf_high)};
  for (uint32_t i = 0; i < 3; i++)
  {
    PGXP_value& target = GTE_data_reg[12 + i];
    vst1q_f32(&target.x, vertices[i]);
    target.value = sxy[i];
    GTE_data_state[12 + i] = ValueState::Precise;
  }
}

#define VX(n) (psxRegs.CP2D.p[n << 1].sw.l)
#define VY(n) (psxRegs.CP2D.p[n << 1].sw.h)
#define VZ(n) (psxRegs.CP2D.p[(n << 1) + 1].sw.l)

int GTE_NCLIP_valid(uint32_t sxy0, uint32_t sxy1, uint32_t sxy2)
{
  if (GTE_data_state[12] != ValueState::Precise || GTE_data_state[13] != ValueState::Precise ||
      GTE_data_state[14] != ValueState::Precise || SXY0.value != sxy0 || SXY1.value != sxy1 || SXY2.value != sxy2)
  {
    return 0;
  }
  // Only use the precise NCLIP when all three vertices carry a tracked Z.
  // Screen-space coordinates pushed by the game itself have no Z, and
  // feeding them through the precise path makes culling drift from the
  // hardware result.
  if ((SXY0.flags & SXY1.flags & SXY2.flags & VALID_012) != VALID_012)
    return 0;
  for (const PGXP_value* vertex : {&SXY0, &SXY1, &SXY2})
  {
    if (!std::isfinite(vertex->x) || !std::isfinite(vertex->y) ||
        !std::isfinite(vertex->z) || vertex->z <= 0.f)
      return 0;
  }
  return 1;
}

double GTE_NCLIP()
{
  // Translate before taking the cross product to avoid cancellation near
  // the screen edges. Preserve the sign of even a subpixel-sized triangle
  // when the GTE converts the result to an integer for backface culling.
  const double ax = double(SX1) - double(SX0);
  const double ay = double(SY1) - double(SY0);
  const double bx = double(SX2) - double(SX0);
  const double by = double(SY2) - double(SY0);
  const double area = ax * by - ay * bx;
  if (area > 0.0 && area < 1.0)
    return 1.0;
  if (area < 0.0 && area > -1.0)
    return -1.0;
  return area;
}

static PGXP_value NormalizeHalfRegister(PGXP_value value, bool sign)
{
  const uint16_t half = static_cast<uint16_t>(value.value);
  const bool precise = (value.flags & VALID_0) != 0 && std::isfinite(value.x);
  value.value = sign ? static_cast<uint32_t>(static_cast<int16_t>(half)) : uint32_t(half);
  if (!precise)
    value.x = static_cast<float>(static_cast<int16_t>(half));
  value.y = static_cast<float>(static_cast<int16_t>(value.value >> 16));
  value.flags |= VALID_01;
  if (precise)
    TaintZ(value);
  else
    ClearZ(value);
  return value;
}

static void PGXP_MTC2_int(PGXP_value value, uint32_t reg)
{
  switch (reg)
  {
    case 1: case 3: case 5: case 8: case 9: case 10: case 11:
      value = NormalizeHalfRegister(value, true);
      break;
    case 7: case 16: case 17: case 18: case 19:
      value = NormalizeHalfRegister(value, false);
      break;
    case 15:
      // push FIFO
      PushSXY();
      reg = 14;
      break;

    case 28:
      // Packed color writes expand into three integer IR channels. They do
      // not preserve geometry formerly stored in those arithmetic registers.
      for (const uint32_t index : {9u, 10u, 11u, 28u})
        GTE_data_state[index] = ValueState::Integer;
      return;
    case 29:
    case 31:
      return;
  }

  WriteValue(GTE_data_state[reg], GTE_data_reg[reg], value);
}

////////////////////////////////////
// Data transfer tracking
////////////////////////////////////

// 28, 29 and 31 are worked out from others, and 15 is another name of 14.
static PGXP_value ReadGTEDataRegister(uint32_t reg, uint32_t value)
{
  if (reg == 28 || reg == 29 || reg == 31)
    return IntegerValue(value);
  if (reg == 15)
    reg = 14;
  return ReadValue(GTE_data_state[reg], GTE_data_reg[reg], value);
}

void CPU_MTC2(uint32_t instr, uint32_t rdVal, uint32_t rtVal)
{
  // GTE_D[Rd] = CPU[Rt]
  PGXP_MTC2_int(ReadRegister(rt(instr), rtVal), rd(instr));
}

void CPU_CTC2(uint32_t instr, uint32_t rdVal, uint32_t rtVal)
{
  // GTE_C[Rd] = CPU[Rt]
  PGXP_value value = ReadRegister(rt(instr), rtVal);
  switch (rd(instr))
  {
    case 4: case 12: case 20: case 26: case 27: case 29: case 30:
      value = NormalizeHalfRegister(value, true);
      break;
    case 31:
    {
      GTE::FLAGS flags{rtVal & 0x7ffff000u};
      flags.UpdateError();
      value = IntegerValue(flags.bits);
    }
    break;
  }
  WriteValue(GTE_ctrl_state[rd(instr)], GTE_ctrl_reg[rd(instr)], value);
}

////////////////////////////////////
// Memory Access
////////////////////////////////////
void CPU_LWC2(uint32_t instr, uint32_t rtVal, uint32_t addr)
{
  // GTE_D[Rt] = Mem[addr]
  PGXP_MTC2_int(ReadMemory(addr, rtVal), rt(instr));
}

void CPU_SWC2(uint32_t instr, uint32_t rtVal, uint32_t addr)
{
  s_gpu_write = PGXP_value_invalid;
  //  Mem[addr] = GTE_D[Rt]
  WriteWord(addr, ReadGTEDataRegister(rt(instr), rtVal));
}

ALWAYS_INLINE_RELEASE void PGXP_CacheVertex(int16_t sx, int16_t sy, const PGXP_value& vertex)
{
  if (sx >= -0x400 && sx <= 0x3ff && sy >= -0x400 && sy <= 0x3ff)
  {
    // Write vertex into cache
    vertexCache[(sy + 0x400) * VERTEX_CACHE_WIDTH + (sx + 0x400)] = vertex;
  }
}

static ALWAYS_INLINE_RELEASE PGXP_value* PGXP_GetCachedVertex(short sx, short sy)
{
  if (sx >= -0x400 && sx <= 0x3ff && sy >= -0x400 && sy <= 0x3ff)
  {
    // Return pointer to cache entry
    return &vertexCache[(sy + 0x400) * VERTEX_CACHE_WIDTH + (sx + 0x400)];
  }

  return nullptr;
}

static ALWAYS_INLINE_RELEASE float TruncateVertexPosition(float p)
{
  const int32_t int_part = static_cast<int32_t>(p);
  const float int_part_f = static_cast<float>(int_part);
  // Sign-extend the low 11 bits via shift idiom. Do the left shift in
  // unsigned space to avoid C++<20 UB on negative int_part (the GPU
  // truncates positions to an 11-bit signed range, so int_part is
  // routinely negative).
  return static_cast<float>(static_cast<int16_t>(static_cast<uint32_t>(int_part) << 5) >> 5) + (p - int_part_f);
}

static ALWAYS_INLINE_RELEASE bool IsWithinTolerance(float precise_x, float precise_y, int int_x, int int_y)
{
  const float tolerance = g_settings.gpu_pgxp_tolerance;
  if (tolerance < 0.0f)
    return true;

  return (std::abs(precise_x - static_cast<float>(int_x)) <= tolerance &&
          std::abs(precise_y - static_cast<float>(int_y)) <= tolerance);
}

static uint32_t CaptureGPUValue(const PGXP_value* source, uint32_t raw)
{
  if (source->value != raw || (source->flags & VALID_01) != VALID_01 ||
      !std::isfinite(source->x) || !std::isfinite(source->y))
    return INVALID_GPU_VERTEX_TOKEN;
  if ((source->flags & VALID_Z) == 0 && source->x == float(int16_t(raw)) && source->y == float(int16_t(raw >> 16)))
    return INVALID_GPU_VERTEX_TOKEN;

  const uint32_t token = GPU_VERTEX_TOKEN_BASE | s_gpu_vertex_sequence;
  s_gpu_vertex_sequence = (s_gpu_vertex_sequence + 1u) & GPU_VERTEX_SEQUENCE_MASK;
  auto& entry = s_gpu_vertices[token & (GPU_VERTEX_SNAPSHOT_COUNT - 1u)];
  entry.value = *source;
  entry.token = token;
  return token;
}

uint32_t CaptureGPUVertex(uint32_t address, uint32_t value)
{
  const PGXP_value* const source = GetPreciseMemory(address);
  return source ? CaptureGPUValue(source, value) : INVALID_GPU_VERTEX_TOKEN;
}

void PrefetchGPUVertices(uint32_t address)
{
  __builtin_prefetch(&s_data.memory_states[(address & Bus::g_ram_mask) >> 2]);
}

void CaptureGPUVertices(uint64_t* out, const uint32_t* words, uint32_t address, uint32_t increment, uint32_t count)
{
  // There are too many values for the cache, so they are fetched all at once.
  for (uint32_t i = 0; i < count; i++)
  {
    const uint32_t index = ((address + i * increment) & Bus::g_ram_mask) >> 2;
    if (s_data.memory_states[index] == static_cast<uint8_t>(ValueState::Precise))
      __builtin_prefetch(&Mem[index]);
  }

  for (uint32_t i = 0; i < count; i++)
  {
    // Most of the words are commands, colours and textures.
    const uint32_t index = (address & Bus::g_ram_mask) >> 2;
    const bool precise = s_data.memory_states[index] == static_cast<uint8_t>(ValueState::Precise);
    const uint32_t token = precise ? CaptureGPUValue(&Mem[index], words[i]) : INVALID_GPU_VERTEX_TOKEN;
    out[i] = (static_cast<uint64_t>(token) << 32) | words[i];
    address += increment;
  }
}

uint32_t ConsumeGPUWrite(uint32_t value)
{
  const PGXP_value pending = s_gpu_write;
  DiscardGPUWrite();
  return CaptureGPUValue(&pending, value);
}

void DiscardGPUWrite()
{
  s_gpu_write = PGXP_value_invalid;
}

bool GetPreciseVertex(uint32_t addr, uint32_t value, int x, int y, int xOffs, int yOffs, float* out_x, float* out_y, float* out_w)
{
  *out_x = static_cast<float>(x);
  *out_y = static_cast<float>(y);
  *out_w = 1.f;

  // also not true for NaN
  const auto fits_integer = [](float f) { return f >= -2147483648.0f && f < 2147483648.0f; };
  auto use_vertex = [&](const PGXP_value* v, bool allow_depth) {
    if (!v || (v->flags & VALID_01) != VALID_01 || v->value != value ||
        !fits_integer(v->x) || !fits_integer(v->y))
      return false;

    const float px = TruncateVertexPosition(v->x) + static_cast<float>(xOffs);
    const float py = TruncateVertexPosition(v->y) + static_cast<float>(yOffs);
    if (!IsWithinTolerance(px, py, x, y))
      return false;

    *out_x = px;
    *out_y = py;
    if (allow_depth && (v->flags & VALID_Z) != 0 && std::isfinite(v->z) && v->z > 0.f)
      *out_w = v->z / PGXP_MAX_Z;
    return true;
  };

  const PGXP_value* vert = nullptr;
  if ((addr & 0xff000000u) == GPU_VERTEX_TOKEN_BASE)
  {
    const auto& entry = s_gpu_vertices[addr & (GPU_VERTEX_SNAPSHOT_COUNT - 1u)];
    if (entry.token == addr)
      vert = &entry.value;
  }
  if (use_vertex(vert, true))
    return (vert->flags & VALID_Z) != 0 && std::isfinite(vert->z) && vert->z > 0.f;

  if (g_settings.gpu_pgxp_vertex_cache && vertexCache)
  {
    const short psx_x = (short)(value & 0xFFFFu);
    const short psx_y = (short)(value >> 16);

    // Look in cache for valid vertex
    vert = PGXP_GetCachedVertex(psx_x, psx_y);
    // A coordinate-only cache cannot identify which of several vertices
    // sharing an integer position supplied this polygon's depth.
    if (use_vertex(vert, false))
      return false;
  }

  // no valid value can be found anywhere, use the native PSX data
  *out_x = static_cast<float>(x);
  *out_y = static_cast<float>(y);
  *out_w = 1.0f;
  return false;
}

// Instruction register decoding
#define op(_instr) (_instr >> 26) // The op part of the instruction register
#define func(_instr) ((_instr)&0x3F) // The funct part of the instruction register
#define sa(_instr) ((_instr >> 6) & 0x1F) // The sa part of the instruction register
#define rd(_instr) ((_instr >> 11) & 0x1F) // The rd part of the instruction register
#define rt(_instr) ((_instr >> 16) & 0x1F) // The rt part of the instruction register
#define rs(_instr) ((_instr >> 21) & 0x1F) // The rs part of the instruction register
#define imm(_instr) (_instr & 0xFFFF) // The immediate part of the instruction register
#define imm_sext(_instr)                                                                                               \
  static_cast<int32_t>(static_cast<int16_t>(_instr & 0xFFFF)) // The immediate part of the instruction register

// LWL/LWR merge bytes of an aligned memory word into a register. Keep the
// tracked halves that are fully overwritten by memory so the common
// lwl+lwr unaligned load pattern keeps its precision.
static PGXP_value MergeLoad(uint32_t instr, uint32_t rtVal, uint32_t addr, ValueState old_state,
                            const PGXP_value& old_value)
{
  const uint32_t off = addr & UINT32_C(3);
  const bool left = (op(instr) == 0x22u);
  const uint32_t first = left ? (3u - off) : 0u; // first register byte from memory
  const uint32_t last = left ? 3u : (3u - off);  // last register byte from memory

  // The bytes of an integer that stay are in the new value.
  PGXP_value ret = (old_state == ValueState::Precise) ? old_value : GetPlainValue(old_state, rtVal);
  PGXP_value loaded = PGXP_value_invalid;
  if (GetPtr(addr))
  {
    const PGXP_value* const memory = GetPreciseMemory(addr);
    loaded = memory ? *memory : GetPlainValue(GetMemoryState(addr), ReadRealWord(addr));
  }
  const uint32_t shift = (left ? 3u - off : off) * 8u;
  const uint32_t memory_mask = left ? (UINT32_MAX >> shift) : (UINT32_MAX << shift);
  const uint32_t memory_bits = left ? (rtVal >> shift) : (rtVal << shift);
  // DMA and other non-CPU writers do not update the precision mirror. Check
  // the actual bytes transferred by this load before reusing their metadata.
  if ((loaded.value & memory_mask) != (memory_bits & memory_mask))
    loaded.flags = 0;
  const uint32_t register_mask = left ? (UINT32_MAX << shift) : (UINT32_MAX >> shift);
  if ((ret.value & ~register_mask) != (rtVal & ~register_mask))
    ret.flags = 0;

  for (uint32_t half = 0; half < 2; half++)
  {
    const uint32_t b0 = half * 2u;
    const bool covered = (first <= b0 && last >= b0 + 1u);
    const bool touched = (first <= b0 + 1u && last >= b0);

    if (covered)
    {
      // Register byte b0 maps to this aligned memory byte; the pair forms a
      // trackable memory half only when that byte is the even one.
      const int32_t mem_byte = left ? (static_cast<int32_t>(b0) - static_cast<int32_t>(3u - off))
                                    : (static_cast<int32_t>(b0) + static_cast<int32_t>(off));
      if ((mem_byte & 1) == 0 && loaded.compFlags[mem_byte >> 1] == VALID)
      {
        const float value = (mem_byte >> 1) ? loaded.y : loaded.x;
        if (half == 0)
          ret.x = value;
        else
          ret.y = value;
        ret.compFlags[half] = loaded.compFlags[mem_byte >> 1];
      }
      else
      {
        ret.compFlags[half] = NONE;
      }
    }
    else if (touched)
    {
      ret.compFlags[half] = NONE;
    }
  }

  if (first == 0u && last == 3u)
    CopyZState(ret, loaded);
  else if ((ret.flags & loaded.flags & VALID_Z) != 0 && ret.z != loaded.z)
    ClearZ(ret);
  else
    AdoptZ(ret, loaded);

  ret.value = rtVal;
  return ret;
}

// SWL/SWR merge bytes of a register into an aligned memory word.
static void MergeStore(uint32_t instr, uint32_t memVal, uint32_t addr)
{
  if (!GetPtr(addr))
  {
    GetMemoryState(addr) = ValueState::Unknown;
    return;
  }
  const PGXP_value* const memory = GetPreciseMemory(addr);
  PGXP_value value = memory ? *memory : GetPlainValue(GetMemoryState(addr), ReadRealWord(addr));
  PGXP_value* const mem = &value;

  const uint32_t off = addr & UINT32_C(3);
  const bool left = (op(instr) == 0x2Au);
  const uint32_t first = left ? 0u : off; // first memory byte from the register
  const uint32_t last = left ? off : 3u;  // last memory byte from the register

  const uint32_t shift = (left ? 3u - off : off) * 8u;
  const uint32_t source_mask = left ? (UINT32_MAX << shift) : (UINT32_MAX >> shift);
  const uint32_t source_bits = left ? (memVal << shift) : (memVal >> shift);
  const ValueState src_state = GetRegisterState(rt(instr));
  PGXP_value src = (src_state == ValueState::Precise) ? CPU_reg[rt(instr)] : GetPlainValue(src_state, source_bits);
  if ((src.value & source_mask) != (source_bits & source_mask))
    src.flags = 0;
  const uint32_t memory_mask = left ? (UINT32_MAX >> shift) : (UINT32_MAX << shift);
  if ((mem->value & ~memory_mask) != (memVal & ~memory_mask))
    mem->flags = 0;

  for (uint32_t half = 0; half < 2; half++)
  {
    const uint32_t b0 = half * 2u;
    const bool covered = (first <= b0 && last >= b0 + 1u);
    const bool touched = (first <= b0 + 1u && last >= b0);

    if (covered)
    {
      // Memory byte b0 comes from this source register byte.
      const int32_t src_byte = left ? (static_cast<int32_t>(3u - off) + static_cast<int32_t>(b0))
                                    : (static_cast<int32_t>(b0) - static_cast<int32_t>(off));
      if ((src_byte & 1) == 0 && src.compFlags[src_byte >> 1] == VALID)
      {
        const float component = (src_byte >> 1) ? src.y : src.x;
        if (half == 0)
          mem->x = component;
        else
          mem->y = component;
        mem->compFlags[half] = src.compFlags[src_byte >> 1];
      }
      else
      {
        mem->compFlags[half] = NONE;
      }
    }
    else if (touched)
    {
      mem->compFlags[half] = NONE;
    }
  }

  if (first == 0u && last == 3u)
    CopyZState(*mem, src);
  else if ((mem->flags & src.flags & VALID_Z) != 0 && mem->z != src.z)
    ClearZ(*mem);
  else
    AdoptZ(*mem, src);

  mem->value = memVal;
  WriteMemory(addr, value);
}

static ALWAYS_INLINE_RELEASE PGXP_value GetLoadedValue(uint32_t instr, uint32_t value, uint32_t addr)
{
  switch (op(instr))
  {
    case 0x21u:
    case 0x25u:
      return ReadMemory16(addr, value);
    case 0x23u:
      return ReadMemory(addr, value);
    case 0x10u:
    {
      if (!g_settings.UsingPGXPCPUMode())
        return PGXP_value_invalid;
      const uint32_t src = rd(instr);
      Validate(&CP0_reg[src], value);
      PGXP_value result = CP0_reg[src];
      result.value = value;
      return result;
    }
    case 0x12u:
    {
      const uint32_t src = rd(instr);
      if (rs(instr) != 2u)
        return ReadGTEDataRegister(src, value);
      return (src == 31u) ? IntegerValue(value) : ReadValue(GTE_ctrl_state[src], GTE_ctrl_reg[src], value);
    }
    default:
      return PGXP_value_invalid;
  }
}

static void StageLoad(DelayedLoad& load, uint32_t target, const PGXP_value& value)
{
  load.reg = target;
  WriteValue(load.state, load.value, value);
}

static void FinishLoad(const DelayedLoad& load)
{
  SetRegisterState(load.reg, load.state);
  if (load.state == ValueState::Precise)
    CPU_reg[load.reg] = load.value;
}

void CPU_LoadDelay(uint32_t instr, uint32_t value, uint32_t addr)
{
  const uint32_t target = rt(instr);
  if (target == 0)
    return;
  const uint32_t opcode = op(instr);
  // Merged loads forward a previous pending load, while ordinary readers
  // still see the old register until the following instruction finishes.
  if (opcode == 0x22u || opcode == 0x26u)
  {
    const bool pending = (s_load_delay.reg == target);
    StageLoad(s_next_load_delay, target,
              MergeLoad(instr, value, addr, pending ? s_load_delay.state : GetRegisterState(target),
                        pending ? s_load_delay.value : CPU_reg[target]));
    return;
  }

  StageLoad(s_next_load_delay, target, GetLoadedValue(instr, value, addr));
}

void CPU_LoadDelayAndUpdate(uint32_t instr, uint32_t value, uint32_t addr)
{
  const uint32_t target = rt(instr);
  const uint32_t opcode = op(instr);
  if (opcode == 0x22u || opcode == 0x26u)
  {
    if (target != 0)
    {
      CPU_LoadDelay(instr, value, addr);
      if (s_load_delay.reg == target)
        s_load_delay.reg = NO_LOAD_DELAY;
    }
    CPU_UpdateLoadDelay();
    return;
  }

  if (s_load_delay.reg < 32 && s_load_delay.reg != target)
    FinishLoad(s_load_delay);

  s_next_load_delay.reg = NO_LOAD_DELAY;
  if (target == 0)
  {
    s_load_delay.reg = NO_LOAD_DELAY;
    return;
  }

  StageLoad(s_load_delay, target, GetLoadedValue(instr, value, addr));
}

void CPU_CommitLoadDelay()
{
  if (s_load_delay.reg < 32)
    FinishLoad(s_load_delay);
  s_load_delay.reg = NO_LOAD_DELAY;
}

void CPU_UpdateLoadDelay()
{
  CPU_CommitLoadDelay();
  if (s_next_load_delay.reg < 32)
  {
    s_load_delay = s_next_load_delay;
    s_next_load_delay.reg = NO_LOAD_DELAY;
  }
}

void CPU_FlushLoadDelay()
{
  CPU_CommitLoadDelay();
  s_next_load_delay.reg = NO_LOAD_DELAY;
}

void CPU_CancelLoadDelay(uint32_t reg)
{
  if (s_load_delay.reg == reg)
    s_load_delay.reg = NO_LOAD_DELAY;
}

void CPU_LoadNow(uint32_t instr, uint32_t value, uint32_t addr)
{
  WriteRegister(rt(instr), GetLoadedValue(instr, value, addr));
}

void CPU_FinishLoadDelay(uint32_t replaced_reg)
{
  if (s_load_delay.reg == replaced_reg)
    s_load_delay.reg = NO_LOAD_DELAY;
  else
    CPU_CommitLoadDelay();
}

void CPU_SB(uint32_t instr, uint8_t rtVal, uint32_t addr)
{
  s_gpu_write = PGXP_value_invalid;
  PGXP_value* const memory = GetPreciseMemory(addr);
  if (!memory)
    return;
  const uint32_t shift = (addr & 3u) * 8u;
  const uint32_t mask = 0xffu << shift;
  const bool same = (memory->value & mask) == (uint32_t(rtVal) << shift);
  memory->value = (memory->value & ~mask) | (uint32_t(rtVal) << shift);
  if (same)
    return;
  memory->flags &= ~((addr & 2u) ? VALID_1 : VALID_0);
  if ((memory->flags & VALID_01) == 0)
    GetMemoryState(addr) = ValueState::Unknown;
  else
    TaintZ(*memory);
}

void CPU_SH(uint32_t instr, uint16_t rtVal, uint32_t addr)
{
  s_gpu_write = PGXP_value_invalid;
  const uint32_t reg = rt(instr);
  bool precise = (GetRegisterState(reg) == ValueState::Precise);
  if (precise)
  {
    PGXP_value& source = CPU_reg[reg];
    if (static_cast<uint16_t>(source.value) != rtVal)
    {
      source.flags &= ~VALID_0;
      if (source.flags == 0)
        SetRegisterState(reg, ValueState::Unknown);
    }
    precise = (source.flags & VALID_0) != 0 && std::isfinite(source.x);
  }
  if (!precise && !GetPreciseMemory(addr))
  {
    // Another half doesn't make more of the word than it was, but it is one from the CPU.
    GetMemoryState(addr) = ValueState::Integer;
    return;
  }
  PGXP_value source = precise ? CPU_reg[reg] : IntegerValue(rtVal);
  source.value = rtVal;
  WriteMemory16(addr, source);
}

void CPU_SW(uint32_t instr, uint32_t rtVal, uint32_t addr)
{
  s_gpu_write = PGXP_value_invalid;
  // Mem[Rs + Im] = Rt
  const uint32_t opcode = op(instr);
  if (opcode == 0x2Au || opcode == 0x2Eu)
  {
    MergeStore(instr, rtVal, addr);
    return;
  }

  WriteWord(addr, ReadRegister(rt(instr), rtVal));
}

static void CPU_MOVE(uint32_t rd_and_rs, uint32_t rsVal)
{
  const uint32_t Rs = (rd_and_rs & 0xFFu);
  const uint32_t Rd = (rd_and_rs >> 8);
  const PGXP_value value = ReadRegister(Rs, rsVal);
  if (Rd != Rs)
    WriteRegister(Rd, value);
}

void CPU_InvalidateRegister(uint32_t reg)
{
  // The results of the CPU are only coordinates when it is followed.
  SetRegisterState(reg, g_settings.UsingPGXPCPUMode() ? ValueState::Integer : ValueState::Unknown);
}

void CPU_MemoryALU(uint32_t instr, uint32_t rsVal, uint32_t rtVal)
{
  uint32_t dest;
  uint32_t source = 32;
  uint32_t source_value = 0;
  auto copy_rs = [&]() { source = rs(instr); source_value = rsVal; };
  auto copy_rt = [&]() { source = rt(instr); source_value = rtVal; };
  auto integer_operand = [&](uint32_t reg, uint32_t raw, uint32_t expected) {
    if (raw != expected)
      return false;
    const PGXP_value value = ReadRegister(reg, raw);
    return (value.flags & VALID_Z) == 0 && // an unknown value has no flags at all
           ((value.flags & VALID_0) == 0 || value.x == float(int16_t(raw))) &&
           ((value.flags & VALID_1) == 0 || value.y == float(int16_t(raw >> 16)));
  };
  switch (op(instr))
  {
    case 0:
      dest = rd(instr);
      switch (instr & 63u)
      {
        case 0: case 2: case 3:
          if (((instr >> 6) & 31u) == 0)
            copy_rt();
          break;
        case 4: case 6: case 7:
          if ((rsVal & 31u) == 0)
            copy_rt();
          break;
        case 0x20: case 0x21: case 0x25: case 0x26:
          if ((instr & 63u) == 0x26 && rs(instr) == rt(instr))
            break; // always zero, so no copy
          if ((instr & 63u) == 0x25 && rs(instr) == rt(instr))
            copy_rs();
          else if (rs(instr) == 0)
            copy_rt();
          else if (rt(instr) == 0 || integer_operand(rt(instr), rtVal, 0))
            copy_rs();
          else if (integer_operand(rs(instr), rsVal, 0))
            copy_rt();
          break;
        case 0x22: case 0x23:
          if (rt(instr) == 0 || integer_operand(rt(instr), rtVal, 0))
            copy_rs();
          break;
        case 0x24:
          if (rs(instr) == rt(instr))
            copy_rs();
          else if (rs(instr) == 0 || rt(instr) == 0)
            break; // always zero too
          else if (integer_operand(rt(instr), rtVal, 0xffffffffu))
            copy_rs();
          else if (integer_operand(rs(instr), rsVal, 0xffffffffu))
            copy_rt();
          break;
        case 9: case 0x10: case 0x12: case 0x27: case 0x2a: case 0x2b:
          break;
        default:
          return;
      }
      break;
    case 8: case 9: case 0xd: case 0xe:
      dest = rt(instr);
      if (imm(instr) == 0)
        copy_rs();
      break;
    case 0xa: case 0xb: case 0xc: case 0xf:
      dest = rt(instr);
      break;
    case 3:
      dest = 31;
      break;
    case 1:
      if ((rt(instr) & 0x1eu) != 0x10u)
        return;
      dest = 31;
      break;
    default:
      return;
  }
  if (dest == 0)
    return;
  if (source < 32)
    CPU_MOVE((dest << 8) | source, source_value);
  else
    CPU_InvalidateRegister(dest);
}

void CPU_ADDI(uint32_t instr, uint32_t rsVal)
{
  // Rt = Rs + Imm (signed)
  const uint32_t dest = rt(instr);
  if (dest == 0)
    return;

  if (rs(instr) == 0)
  {
    // Adding to the hardwired zero register is a constant load; do not read
    // the tracked value of r0, which the CPU itself never writes.
    WriteInteger(dest);
    return;
  }

  psx_value tempImm;
  PGXP_value ret;

  ret = ReadRegister(rs(instr), rsVal);
  if ((ret.flags & VALID_ALL) == 0)
  {
    WriteRegister(dest, PGXP_value_invalid);
    return;
  }

  tempImm.d = imm(instr);
  tempImm.sd = (tempImm.sd << 16) >> 16; // sign extend

  if (tempImm.d != 0)
  {
    const int32_t carry = static_cast<int32_t>(((rsVal & 0xffffu) + tempImm.w.l) >> 16);
    const int32x2_t added = vset_lane_s32(tempImm.sw.h, vdup_n_s32(tempImm.w.l), 1);
    SetSignedSum(ret, MakeLowUnsigned(GetCoordinates(ret)), vcvt_f32_s32(added), carry);
  }

  ret.value = rsVal + imm_sext(instr);
  WriteRegister(dest, ret);
}

void CPU_ANDI(uint32_t instr, uint32_t rsVal)
{
  // Rt = Rs & Imm
  const uint32_t rtVal = rsVal & imm(instr);
  psx_value vRt;
  PGXP_value ret;

  ret = ReadRegister(rs(instr), rsVal);
  if (ret.flags == 0 && imm(instr) != 0)
    ret = IntegerValue(rsVal);

  vRt.d = rtVal;

  ret.y = 0.f; // remove upper 16-bits

  switch (imm(instr))
  {
    case 0:
      // if 0 then x == 0
      ret = PGXP_value_zero;
      break;
    case 0xFFFF:
      // if saturated then x == x
      break;
    default:
      // otherwise x is low precision value
      if ((rtVal & 0xffffu) != (rsVal & 0xffffu) || ret.compFlags[0] != VALID)
        ret.x = vRt.sw.l;
      ret.flags |= VALID_0;
  }

  ret.flags |= VALID_1;

  ret.value = rtVal;
  WriteRegister(rt(instr), ret);
}

void CPU_ORI(uint32_t instr, uint32_t rsVal)
{
  // Rt = Rs | Imm
  const uint32_t rtVal = rsVal | imm(instr);
  psx_value vRt;
  PGXP_value ret;

  ret = ReadRegister(rs(instr), rsVal);
  if (ret.flags == 0 && imm(instr) != 0)
    ret = IntegerValue(rsVal);

  vRt.d = rtVal;

  switch (imm(instr))
  {
    case 0:
      // if 0 then x == x
      break;
    default:
      // otherwise x is low precision value
      if (rtVal != rsVal || ret.compFlags[0] != VALID)
        ret.x = vRt.sw.l;
      ret.flags |= VALID_0;
  }

  ret.value = rtVal;
  WriteRegister(rt(instr), ret);
}

void CPU_XORI(uint32_t instr, uint32_t rsVal)
{
  // Rt = Rs ^ Imm
  const uint32_t rtVal = rsVal ^ imm(instr);
  psx_value vRt;
  PGXP_value ret;

  ret = ReadRegister(rs(instr), rsVal);
  if (ret.flags == 0 && imm(instr) != 0)
    ret = IntegerValue(rsVal);

  vRt.d = rtVal;

  switch (imm(instr))
  {
    case 0:
      // if 0 then x == x
      break;
    default:
      // otherwise x is low precision value
      ret.x = vRt.sw.l;
      ret.flags |= VALID_0;
  }

  ret.value = rtVal;
  WriteRegister(rt(instr), ret);
}

void CPU_SLTI(uint32_t instr, uint32_t rsVal)
{
  WriteInteger(rt(instr));
}

void CPU_SLTIU(uint32_t instr, uint32_t rsVal)
{
  WriteInteger(rt(instr));
}

////////////////////////////////////
// Load Upper
////////////////////////////////////
void CPU_LUI(uint32_t instr)
{
  // Rt = Imm << 16
  WriteInteger(rt(instr));
}

////////////////////////////////////
// Register Arithmetic
////////////////////////////////////

// The sum or the difference of two values without anything precise. It takes one integer to make another.
ALWAYS_INLINE_RELEASE static bool AddPlainValues(uint32_t dest, uint32_t first, uint32_t second)
{
  const ValueState a = GetRegisterState(first), b = GetRegisterState(second);
  if (a == ValueState::Precise || b == ValueState::Precise)
    return false;
  SetRegisterState(dest, (a == b) ? a : ValueState::Integer);
  return true;
}

void CPU_ADD(uint32_t instr, uint32_t rsVal, uint32_t rtVal)
{
  // Rd = Rs + Rt (signed)
  const uint32_t dest = rd(instr);
  if (dest == 0 || AddPlainValues(dest, rs(instr), rt(instr)))
    return;

  PGXP_value a = ReadRegister(rs(instr), rsVal), b = ReadRegister(rt(instr), rtVal);
  PGXP_value ret;
  if (((a.flags | b.flags) & VALID_ALL) == 0)
  {
    WriteRegister(dest, PGXP_value_invalid);
    return;
  }

  if (rtVal != 0)
  {
    // iCB: Only require one valid input
    if (((b.flags & VALID_01) != VALID_01) != ((a.flags & VALID_01) != VALID_01))
    {
      MakeValid(&a, rsVal);
      MakeValid(&b, rtVal);
    }

    ret = a;
    const int32_t carry = static_cast<int32_t>(((rsVal & 0xffffu) + (rtVal & 0xffffu)) >> 16);
    SetSignedSum(ret, MakeLowUnsigned(GetCoordinates(a)), MakeLowUnsigned(GetCoordinates(b)), carry);

    // Carry the tracked depth from the operands.
    CombineZ(ret, a, b);

    ret.halfFlags[0] &= b.halfFlags[0];
  }
  else
  {
    if (a.flags == 0)
      a = IntegerValue(rsVal); // like with any other integer
    ret = a;
  }

  ret.value = rsVal + rtVal;

  WriteRegister(dest, ret);
}

void CPU_SUB(uint32_t instr, uint32_t rsVal, uint32_t rtVal)
{
  // Rd = Rs - Rt (signed)
  const uint32_t dest = rd(instr);
  if (dest == 0 || AddPlainValues(dest, rs(instr), rt(instr)))
    return;

  PGXP_value a = ReadRegister(rs(instr), rsVal), b = ReadRegister(rt(instr), rtVal);
  PGXP_value ret;
  if (((a.flags | b.flags) & VALID_ALL) == 0)
  {
    WriteRegister(dest, PGXP_value_invalid);
    return;
  }

  if (rtVal == 0)
  {
    // Subtracting zero is a plain move; keep the tracked value untouched.
    if (a.flags == 0)
      a = IntegerValue(rsVal);
    ret = a;
    ret.value = rsVal;
    WriteRegister(dest, ret);
    return;
  }

  // iCB: Only require one valid input
  if (((b.flags & VALID_01) != VALID_01) != ((a.flags & VALID_01) != VALID_01))
  {
    MakeValid(&a, rsVal);
    MakeValid(&b, rtVal);
  }

  ret = a;
  const int32_t carry = ((rsVal & 0xffffu) < (rtVal & 0xffffu)) ? 1 : 0;
  SetSignedSum(ret, MakeLowUnsigned(GetCoordinates(a)), vneg_f32(MakeLowUnsigned(GetCoordinates(b))), -carry);

  // Carry the tracked depth from the operands.
  CombineZ(ret, a, b);

  ret.halfFlags[0] &= b.halfFlags[0];

  ret.value = rsVal - rtVal;

  WriteRegister(dest, ret);
}

enum class BitwiseOperation { And, Or, Xor, Nor };

static void CPU_BITWISE(uint32_t instr, uint32_t rdVal, uint32_t rsVal, uint32_t rtVal, BitwiseOperation operation)
{
  const PGXP_value rs_value = ReadRegister(rs(instr), rsVal), rt_value = ReadRegister(rt(instr), rtVal);
  PGXP_value ret = PGXP_value_zero;
  const PGXP_value* sources[2] = {};
  for (uint32_t half = 0; half < 2; half++)
  {
    const uint16_t a = static_cast<uint16_t>(rsVal >> (half * 16));
    const uint16_t b = static_cast<uint16_t>(rtVal >> (half * 16));
    const uint16_t result = static_cast<uint16_t>(rdVal >> (half * 16));
    const PGXP_value* source = nullptr;
    bool constant = false;
    switch (operation)
    {
      case BitwiseOperation::And:
        if (b == 0xffffu)
          source = &rs_value;
        else if (a == 0xffffu)
          source = &rt_value;
        else
          constant = (a == 0 || b == 0);
        break;
      case BitwiseOperation::Or:
        if (b == 0)
          source = &rs_value;
        else if (a == 0)
          source = &rt_value;
        else
          constant = (a == 0xffffu || b == 0xffffu);
        break;
      case BitwiseOperation::Xor:
        if (rs(instr) == rt(instr))
          constant = true;
        else if (b == 0)
          source = &rs_value;
        else if (a == 0)
          source = &rt_value;
        break;
      case BitwiseOperation::Nor:
        constant = true;
        break;
    }
    if (!source && !constant && result != 0)
    {
      if (result == a)
        source = &rs_value;
      else if (result == b)
        source = &rt_value;
    }
    const bool precise = source && source->compFlags[half] == VALID;
    const float component = precise ? (half == 0 ? source->x : source->y) :
                                     static_cast<float>(static_cast<int16_t>(result));
    if (half == 0)
      ret.x = component;
    else
      ret.y = component;
    if (precise)
      sources[half] = source;
  }

  // Depth follows the components actually retained by the mask. Combining
  // coordinates from different depths does not establish a new perspective.
  if (!(sources[0] && sources[1] && (sources[0]->flags & sources[1]->flags & VALID_Z) != 0 &&
        sources[0]->z != sources[1]->z))
  {
    for (const PGXP_value* source : sources)
    {
      if (source)
        AdoptZ(ret, *source);
    }
  }
  ret.value = rdVal;
  WriteRegister(rd(instr), ret);
}

void CPU_AND_(uint32_t instr, uint32_t rsVal, uint32_t rtVal)
{
  // Rd = Rs & Rt
  const uint32_t rdVal = rsVal & rtVal;
  CPU_BITWISE(instr, rdVal, rsVal, rtVal, BitwiseOperation::And);
}

void CPU_OR_(uint32_t instr, uint32_t rsVal, uint32_t rtVal)
{
  // Rd = Rs | Rt
  const uint32_t rdVal = rsVal | rtVal;
  CPU_BITWISE(instr, rdVal, rsVal, rtVal, BitwiseOperation::Or);
}

void CPU_XOR_(uint32_t instr, uint32_t rsVal, uint32_t rtVal)
{
  // Rd = Rs ^ Rt
  const uint32_t rdVal = rsVal ^ rtVal;
  CPU_BITWISE(instr, rdVal, rsVal, rtVal, BitwiseOperation::Xor);
}

void CPU_NOR(uint32_t instr, uint32_t rsVal, uint32_t rtVal)
{
  // Rd = Rs NOR Rt
  const uint32_t rdVal = ~(rsVal | rtVal);
  CPU_BITWISE(instr, rdVal, rsVal, rtVal, BitwiseOperation::Nor);
}

void CPU_SLT(uint32_t instr, uint32_t rsVal, uint32_t rtVal)
{
  WriteInteger(rd(instr));
}

void CPU_SLTU(uint32_t instr, uint32_t rsVal, uint32_t rtVal)
{
  WriteInteger(rd(instr));
}

////////////////////////////////////
// Register mult/div
////////////////////////////////////

static PGXP_value IntegerValue(uint32_t raw)
{
  return {static_cast<float>(static_cast<int16_t>(raw)),
          static_cast<float>(static_cast<int16_t>(raw >> 16)), 0.f, {VALID_01}, raw};
}

static bool IsIntegerValue(const PGXP_value& value)
{
  return (value.flags & (VALID_01 | VALID_Z)) == VALID_01 &&
         value.x == static_cast<float>(static_cast<int16_t>(value.value)) &&
         value.y == static_cast<float>(static_cast<int16_t>(value.value >> 16));
}

static void Multiply(PGXP_value a, PGXP_value b, uint32_t rsVal, uint32_t rtVal, bool sign, PGXP_value& hi,
                     PGXP_value& lo)
{
  MakeValid(&a, rsVal);
  MakeValid(&b, rtVal);
  const uint64_t product = sign ?
    static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(rsVal)) *
                          static_cast<int64_t>(static_cast<int32_t>(rtVal))) : uint64_t(rsVal) * rtVal;
  lo = IntegerValue(static_cast<uint32_t>(product));
  hi = IntegerValue(static_cast<uint32_t>(product >> 32));
  const bool integer_a = IsIntegerValue(a), integer_b = IsIntegerValue(b);
  if (!std::isfinite(a.x) || !std::isfinite(a.y) || !std::isfinite(b.x) || !std::isfinite(b.y) ||
      (integer_a && integer_b) || (integer_a && rsVal == 0) || (integer_b && rtVal == 0))
    return;
  if ((integer_a && rsVal == 1) || (integer_b && rtVal == 1))
  {
    lo = integer_a && rsVal == 1 ? b : a;
    return;
  }

  const double ax = double(a.x) + ((rsVal & 0x8000u) ? 65536.0 : 0.0);
  const double bx = double(b.x) + ((rtVal & 0x8000u) ? 65536.0 : 0.0);
  const double ay = double(a.y) + (!sign && (rsVal & 0x80000000u) ? 65536.0 : 0.0);
  const double by = double(b.y) + (!sign && (rtVal & 0x80000000u) ? 65536.0 : 0.0);
  const int64_t raw_ax = rsVal & 0xffffu, raw_bx = rtVal & 0xffffu;
  const int64_t raw_ay = sign ? static_cast<int16_t>(rsVal >> 16) : int64_t(rsVal >> 16);
  const int64_t raw_by = sign ? static_cast<int16_t>(rtVal >> 16) : int64_t(rtVal >> 16);
  const int64_t carry_x = (raw_ax * raw_bx) >> 16;
  const int64_t raw_y = carry_x + raw_ax * raw_by + raw_ay * raw_bx;
  const int64_t carry_y = raw_y >> 16;
  const int64_t raw_high = carry_y + raw_ay * raw_by;

  // Only native bits cross a component boundary. Fractional geometry stays
  // in the component being scaled instead of causing an early carry in Y.
  lo.x = f16Sign(ax * bx);
  lo.y = f16Sign(double(carry_x) + ax * by + ay * bx);
  hi.x = f16Sign(double(carry_y) + ay * by);
  hi.y = f16Sign(double(raw_high >> 16));
  // Multiplication is commutative: an exact scale must not hide the vertex
  // depth merely because the scale was encoded as the first operand.
  if (!((a.flags & b.flags & VALID_Z) != 0 && a.z != b.z))
  {
    CombineZ(lo, a, b);
    CopyZState(hi, lo);
    TaintZ(lo);
    TaintZ(hi);
  }
}

static void CPU_MULTIPLY(uint32_t instr, uint32_t rsVal, uint32_t rtVal, bool sign)
{
  PGXP_value hi, lo;
  Multiply(ReadRegister(rs(instr), rsVal), ReadRegister(rt(instr), rtVal), rsVal, rtVal, sign, hi, lo);
  WriteRegister(REG_HI, hi);
  WriteRegister(REG_LO, lo);
}

void CPU_MULT(uint32_t instr, uint32_t rsVal, uint32_t rtVal)
{
  CPU_MULTIPLY(instr, rsVal, rtVal, true);
}

void CPU_MULTU(uint32_t instr, uint32_t rsVal, uint32_t rtVal)
{
  CPU_MULTIPLY(instr, rsVal, rtVal, false);
}

static void Divide(PGXP_value num, PGXP_value denom, uint32_t numerator, uint32_t denominator, bool sign, PGXP_value& hi,
                   PGXP_value& lo)
{
  MakeValid(&num, numerator);
  MakeValid(&denom, denominator);

  const bool overflow = sign && numerator == 0x80000000u && denominator == 0xffffffffu;
  uint32_t quotient, remainder;
  if (denominator == 0)
  {
    quotient = sign && static_cast<int32_t>(numerator) < 0 ? 1u : 0xffffffffu;
    remainder = numerator;
  }
  else if (overflow)
  {
    quotient = numerator;
    remainder = 0;
  }
  else if (sign)
  {
    quotient = static_cast<uint32_t>(static_cast<int32_t>(numerator) / static_cast<int32_t>(denominator));
    remainder = static_cast<uint32_t>(static_cast<int32_t>(numerator) % static_cast<int32_t>(denominator));
  }
  else
  {
    quotient = numerator / denominator;
    remainder = numerator % denominator;
  }
  lo = IntegerValue(quotient);
  hi = IntegerValue(remainder);

  if (overflow || !std::isfinite(num.x) || !std::isfinite(num.y) ||
      !std::isfinite(denom.x) || !std::isfinite(denom.y) || (IsIntegerValue(num) && IsIntegerValue(denom)))
    return;
  // Exceptional results are defined by the integer hardware. HI retains the
  // unchanged dividend on division by zero; LO does not inherit its depth.
  if (denominator == 0)
  {
    hi = num;
    return;
  }
  if (denominator == 1 && IsIntegerValue(denom))
  {
    lo = num;
    return;
  }
  if (sign && denominator == 0xffffffffu && IsIntegerValue(denom))
  {
    lo.x = f16Sign(-double(num.x));
    lo.y = f16Sign(-double(num.y) - ((numerator & 0xffffu) != 0 ? 1.0 : 0.0));
    CopyZState(lo, num);
    TaintZ(lo);
    return;
  }

  // Unsigned conversion follows the native sign bits, including fractional
  // components that cross zero without changing their associated integer.
  const double n = double(num.x) + ((numerator & 0x8000u) ? 65536.0 : 0.0) +
    (double(num.y) + (!sign && (numerator & 0x80000000u) ? 65536.0 : 0.0)) * 65536.0;
  const double d = double(denom.x) + ((denominator & 0x8000u) ? 65536.0 : 0.0) +
    (double(denom.y) + (!sign && (denominator & 0x80000000u) ? 65536.0 : 0.0)) * 65536.0;
  if (d == 0.0 || !std::isfinite(n) || !std::isfinite(d))
    return;
  const double precise_lo = n / d;
  const double precise_hi = std::fmod(n, d);
  // A precision divisor near zero can produce an unbounded quotient while
  // the real CPU result remains a finite 32-bit value. Keep that real result.
  if (!std::isfinite(precise_lo) || !std::isfinite(precise_hi) || std::abs(precise_lo) >= 4294967296.0)
    return;
  lo.x = f16Sign(precise_lo);
  lo.y = f16Sign(f16Overflow(precise_lo));
  hi.x = f16Sign(precise_hi);
  hi.y = f16Sign(f16Overflow(precise_hi));
  CopyZState(lo, num);
  CopyZState(hi, num);
  TaintZ(lo);
  TaintZ(hi);
}

static void CPU_DIVIDE(uint32_t instr, uint32_t numerator, uint32_t denominator, bool sign)
{
  PGXP_value hi, lo;
  Divide(ReadRegister(rs(instr), numerator), ReadRegister(rt(instr), denominator), numerator, denominator, sign, hi, lo);
  WriteRegister(REG_HI, hi);
  WriteRegister(REG_LO, lo);
}

void CPU_DIV(uint32_t instr, uint32_t rsVal, uint32_t rtVal)
{
  CPU_DIVIDE(instr, rsVal, rtVal, true);
}

void CPU_DIVU(uint32_t instr, uint32_t rsVal, uint32_t rtVal)
{
  CPU_DIVIDE(instr, rsVal, rtVal, false);
}

////////////////////////////////////
// Shift operations
////////////////////////////////////
enum class ShiftOperation { Left, LogicalRight, ArithmeticRight };

ALWAYS_INLINE_RELEASE static double GetPowerOfTwo(int exponent)
{
  const uint64_t bits = static_cast<uint64_t>(1023 + exponent) << 52;
  double value;
  std::memcpy(&value, &bits, sizeof(value));
  return value;
}

static void CPU_SHIFT(uint32_t instr, uint32_t rtVal, uint32_t shift, ShiftOperation operation)
{
  const uint32_t dest = rd(instr);
  if (dest == 0)
    return;

  PGXP_value source = ReadRegister(rt(instr), rtVal);
  if (shift == 0)
  {
    WriteRegister(dest, source);
    return;
  }

  if ((source.flags & VALID_ALL) == 0)
  {
    if (shift < 16)
    {
      WriteRegister(dest, PGXP_value_invalid);
      return;
    }
    source = IntegerValue(rtVal);
  }

  const bool left = operation == ShiftOperation::Left;
  const bool arithmetic = operation == ShiftOperation::ArithmeticRight;
  PGXP_value result = PGXP_value_invalid;
  result.value = left ? rtVal << shift : arithmetic ?
    static_cast<uint32_t>(static_cast<int32_t>(rtVal) >> shift) : rtVal >> shift;
  result.x = static_cast<float>(static_cast<int16_t>(static_cast<uint16_t>(result.value)));
  result.y = static_cast<float>(static_cast<int16_t>(static_cast<uint16_t>(result.value >> 16)));

  const bool valid_x = (source.flags & VALID_0) != 0 && std::isfinite(source.x);
  const bool valid_y = (source.flags & VALID_1) != 0 && std::isfinite(source.y);
  // Use the native sign bit for unsigned conversion. A subpixel coordinate
  // may cross zero while its associated integer component still equals zero.
  const double unsigned_x = double(source.x) + ((rtVal & 0x8000u) ? 65536.0 : 0.0);
  const double unsigned_y = double(source.y) + ((rtVal & 0x80000000u) ? 65536.0 : 0.0);
  bool retained_precision = false;
  if (shift < 16)
  {
    const double scale = GetPowerOfTwo(left ? static_cast<int>(shift) : -static_cast<int>(shift));
    if (valid_x)
    {
      // Bits crossing the halfword boundary are integer bits. Multiplying
      // fractional Y into X would manufacture a large unrelated coordinate.
      const uint32_t carry = (rtVal >> 16) & ((uint32_t(1) << shift) - 1u);
      result.x = f16Sign(left ? unsigned_x * scale :
        unsigned_x * scale + double(carry << (16 - shift)));
      result.flags |= VALID_0;
      retained_precision = true;
    }
    if (valid_y)
    {
      const uint32_t carry = (rtVal & 0xffffu) >> (16 - shift);
      result.y = f16Sign(left ? double(source.y) * scale + carry :
        (arithmetic ? double(source.y) : unsigned_y) * scale);
      result.flags |= VALID_1;
      retained_precision = true;
    }
  }
  else if (left)
  {
    result.x = 0.f;
    result.flags |= VALID_0;
    if (valid_x)
    {
      result.y = f16Sign(double(source.x) * GetPowerOfTwo(static_cast<int>(shift) - 16));
      result.flags |= VALID_1;
      retained_precision = true;
    }
  }
  else
  {
    // The upper result contains only zero or sign bits. The low component
    // now comes entirely from the original high half, including its fraction.
    result.flags |= VALID_1;
    if (valid_y)
    {
      result.x = f16Sign((arithmetic ? double(source.y) : unsigned_y) *
                          GetPowerOfTwo(16 - static_cast<int>(shift)));
      result.flags |= VALID_0;
      retained_precision = true;
    }
  }
  if (retained_precision)
  {
    CopyZState(result, source);
    TaintZ(result);
  }
  WriteRegister(dest, result);
}

void CPU_SLL(uint32_t instr, uint32_t rtVal)
{
  CPU_SHIFT(instr, rtVal, sa(instr), ShiftOperation::Left);
}

void CPU_SRL(uint32_t instr, uint32_t rtVal)
{
  CPU_SHIFT(instr, rtVal, sa(instr), ShiftOperation::LogicalRight);
}

void CPU_SRA(uint32_t instr, uint32_t rtVal)
{
  CPU_SHIFT(instr, rtVal, sa(instr), ShiftOperation::ArithmeticRight);
}

void CPU_SLLV(uint32_t instr, uint32_t rtVal, uint32_t rsVal)
{
  CPU_SHIFT(instr, rtVal, rsVal & 31u, ShiftOperation::Left);
}

void CPU_SRLV(uint32_t instr, uint32_t rtVal, uint32_t rsVal)
{
  CPU_SHIFT(instr, rtVal, rsVal & 31u, ShiftOperation::LogicalRight);
}

void CPU_SRAV(uint32_t instr, uint32_t rtVal, uint32_t rsVal)
{
  CPU_SHIFT(instr, rtVal, rsVal & 31u, ShiftOperation::ArithmeticRight);
}

void CPU_MFHI(uint32_t instr, uint32_t hiVal)
{
  // Rd = Hi
  WriteRegister(rd(instr), ReadRegister(REG_HI, hiVal));
}

void CPU_MTHI(uint32_t instr, uint32_t rsVal)
{
  WriteRegister(REG_HI, ReadRegister(rs(instr), rsVal));
}

void CPU_MFLO(uint32_t instr, uint32_t loVal)
{
  // Rd = Lo
  WriteRegister(rd(instr), ReadRegister(REG_LO, loVal));
}

void CPU_MTLO(uint32_t instr, uint32_t rsVal)
{
  WriteRegister(REG_LO, ReadRegister(rs(instr), rsVal));
}

void CPU_MTC0(uint32_t instr, uint32_t rdVal, uint32_t rtVal)
{
  // CP0[Rd] = CPU[Rt]
  CP0_reg[rd(instr)] = ReadRegister(rt(instr), rtVal);
  // Not all bits of these registers can be written.
  if (rdVal != rtVal)
    CP0_reg[rd(instr)].flags = 0;
  CP0_reg[rd(instr)].value = rdVal;
}

} // namespace PGXP
