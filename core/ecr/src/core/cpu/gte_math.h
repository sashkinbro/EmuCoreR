#pragma once
#include "core/cpu/gte_types.h"
#include <algorithm>
#include <arm_neon.h>
#include <cstdint>
#include <iterator>

// The usual cases of the GTE's arithmetic for vector instructions: results with 12 bits of fraction (sf = 1) and
// translations that can't overflow 44 bits at any step. Each function says whether it could do its work and changes
// nothing otherwise; gte.cpp has the plain code for all the rest. oracles/gte_oracle.cpp compares the two.
namespace GTE::Math {

enum : uint32_t
{
  FLAG_IR1_SATURATED = 1u << 24,
  FLAG_IR2_SATURATED = 1u << 23,
  FLAG_IR3_SATURATED = 1u << 22,
  FLAG_COLOR_R_SATURATED = 1u << 21,
  FLAG_COLOR_G_SATURATED = 1u << 20,
  FLAG_COLOR_B_SATURATED = 1u << 19,
  FLAG_SZ_SATURATED = 1u << 18,
  FLAG_DIVIDE_OVERFLOW = 1u << 17,
  FLAG_MAC0_OVERFLOW = 1u << 16,
  FLAG_MAC0_UNDERFLOW = 1u << 15,
  FLAG_SX2_SATURATED = 1u << 14,
  FLAG_SY2_SATURATED = 1u << 13,
  FLAG_IR0_SATURATED = 1u << 12,
};

inline constexpr uint8_t s_unr_table[257] = {
  0xFF, 0xFD, 0xFB, 0xF9, 0xF7, 0xF5, 0xF3, 0xF1, 0xEF, 0xEE, 0xEC, 0xEA, 0xE8, 0xE6, 0xE4, 0xE3, //
  0xE1, 0xDF, 0xDD, 0xDC, 0xDA, 0xD8, 0xD6, 0xD5, 0xD3, 0xD1, 0xD0, 0xCE, 0xCD, 0xCB, 0xC9, 0xC8, //  00h..3Fh
  0xC6, 0xC5, 0xC3, 0xC1, 0xC0, 0xBE, 0xBD, 0xBB, 0xBA, 0xB8, 0xB7, 0xB5, 0xB4, 0xB2, 0xB1, 0xB0, //
  0xAE, 0xAD, 0xAB, 0xAA, 0xA9, 0xA7, 0xA6, 0xA4, 0xA3, 0xA2, 0xA0, 0x9F, 0x9E, 0x9C, 0x9B, 0x9A, //
  0x99, 0x97, 0x96, 0x95, 0x94, 0x92, 0x91, 0x90, 0x8F, 0x8D, 0x8C, 0x8B, 0x8A, 0x89, 0x87, 0x86, //
  0x85, 0x84, 0x83, 0x82, 0x81, 0x7F, 0x7E, 0x7D, 0x7C, 0x7B, 0x7A, 0x79, 0x78, 0x77, 0x75, 0x74, //  40h..7Fh
  0x73, 0x72, 0x71, 0x70, 0x6F, 0x6E, 0x6D, 0x6C, 0x6B, 0x6A, 0x69, 0x68, 0x67, 0x66, 0x65, 0x64, //
  0x63, 0x62, 0x61, 0x60, 0x5F, 0x5E, 0x5D, 0x5D, 0x5C, 0x5B, 0x5A, 0x59, 0x58, 0x57, 0x56, 0x55, //
  0x54, 0x53, 0x53, 0x52, 0x51, 0x50, 0x4F, 0x4E, 0x4D, 0x4D, 0x4C, 0x4B, 0x4A, 0x49, 0x48, 0x48, //
  0x47, 0x46, 0x45, 0x44, 0x43, 0x43, 0x42, 0x41, 0x40, 0x3F, 0x3F, 0x3E, 0x3D, 0x3C, 0x3C, 0x3B, //  80h..BFh
  0x3A, 0x39, 0x39, 0x38, 0x37, 0x36, 0x36, 0x35, 0x34, 0x33, 0x33, 0x32, 0x31, 0x31, 0x30, 0x2F, //
  0x2E, 0x2E, 0x2D, 0x2C, 0x2C, 0x2B, 0x2A, 0x2A, 0x29, 0x28, 0x28, 0x27, 0x26, 0x26, 0x25, 0x24, //
  0x24, 0x23, 0x22, 0x22, 0x21, 0x20, 0x20, 0x1F, 0x1E, 0x1E, 0x1D, 0x1D, 0x1C, 0x1B, 0x1B, 0x1A, //
  0x19, 0x19, 0x18, 0x18, 0x17, 0x16, 0x16, 0x15, 0x15, 0x14, 0x14, 0x13, 0x12, 0x12, 0x11, 0x11, //  C0h..FFh
  0x10, 0x0F, 0x0F, 0x0E, 0x0E, 0x0D, 0x0D, 0x0C, 0x0C, 0x0B, 0x0A, 0x0A, 0x09, 0x09, 0x08, 0x08, //
  0x07, 0x07, 0x06, 0x06, 0x05, 0x05, 0x04, 0x04, 0x03, 0x03, 0x02, 0x02, 0x01, 0x01, 0x00, 0x00, //
  0x00 // <-- one extra table entry (for "(d-7FC0h)/80h"=100h)
};

/// The three columns of a matrix. Reads three halfwords past its end, which are other registers.
ALWAYS_INLINE int16x4x3_t LoadColumns(const int16_t (*matrix)[3])
{
  return vld3_s16(&matrix[0][0]);
}

ALWAYS_INLINE int32x4_t Load3(const int32_t* values)
{
  return vcombine_s32(vld1_s32(values), vld1_lane_s32(&values[2], vdup_n_s32(0), 0));
}

ALWAYS_INLINE void Store3(uint32_t* registers, int32x4_t values)
{
  vst1_u32(registers, vreinterpret_u32_s32(vget_low_s32(values)));
  vst1q_lane_s32(reinterpret_cast<int32_t*>(&registers[2]), values, 2);
}

/// Whether all values are within -2^30 and 2^30 - 1. The products of a matrix add less than 2^20 to that.
ALWAYS_INLINE bool HaveRoom(int32x4_t values)
{
  return vminvq_s32(vaddq_s32(values, vdupq_n_s32(0x40000000))) >= 0;
}

/// V0, V1 or V2, with a halfword that means nothing at the end.
ALWAYS_INLINE int16x4_t LoadVector(const Regs& regs, uint32_t index)
{
  return vreinterpret_s16_u32(vld1_u32(&regs.dr32[index * 2]));
}

ALWAYS_INLINE int32x4_t LoadIR32(const Regs& regs)
{
  return Load3(reinterpret_cast<const int32_t*>(&regs.dr32[9]));
}

ALWAYS_INLINE int16x4_t LoadIR(const Regs& regs)
{
  return vmovn_s32(LoadIR32(regs));
}

/// (matrix * vector) >> 12, with anything in the last lane.
ALWAYS_INLINE int32x4_t Multiply(const int16x4x3_t& columns, int16x4_t vector)
{
  const int32x4_t x = vmull_lane_s16(columns.val[0], vector, 0);
  const int32x4_t y = vmull_lane_s16(columns.val[1], vector, 1);
  const int32x4_t z = vmull_lane_s16(columns.val[2], vector, 2);
  const int64x2_t low = vaddw_s32(vaddl_s32(vget_low_s32(x), vget_low_s32(y)), vget_low_s32(z));
  const int64x2_t high = vaddw_high_s32(vaddl_high_s32(x, y), z);
  return vshrn_high_n_s64(vshrn_n_s64(low, 12), high, 12);
}

/// Limits the values as IR1 to IR3 and collects the bits for the flags.
ALWAYS_INLINE int32x4_t SaturateIR(int32x4_t mac, bool lm, uint32x4_t& flags)
{
  alignas(16) static constexpr uint32_t bits[4] = {FLAG_IR1_SATURATED, FLAG_IR2_SATURATED, FLAG_IR3_SATURATED, 0};
  int32x4_t ir = vmovl_s16(vqmovn_s32(mac));
  ir = vmaxq_s32(ir, vdupq_n_s32(lm ? 0 : -0x8000));
  flags = vorrq_u32(flags, vbicq_u32(vld1q_u32(bits), vceqq_s32(ir, mac)));
  return ir;
}

ALWAYS_INLINE void StoreMACAndIR(Regs& regs, int32x4_t mac, int32x4_t ir, uint32x4_t flags)
{
  Store3(&regs.dr32[25], mac);
  Store3(&regs.dr32[9], ir);
  regs.FLAG.bits |= vaddvq_u32(flags);
}

ALWAYS_INLINE void SetMACAndIR(Regs& regs, int32x4_t mac, bool lm)
{
  uint32x4_t flags = vdupq_n_u32(0);
  const int32x4_t ir = SaturateIR(mac, lm, flags);
  StoreMACAndIR(regs, mac, ir, flags);
}

/// MAC, IR = (translation * 1000h + matrix * vector) >> 12. The translation can be null.
ALWAYS_INLINE bool Transform(Regs& regs, const int16_t (*matrix)[3], const int32_t* translation, int16x4_t vector, bool lm)
{
  const int32x4_t offset = translation ? Load3(translation) : vdupq_n_s32(0);
  if (translation && !HaveRoom(offset))
    return false;

  SetMACAndIR(regs, vaddq_s32(Multiply(LoadColumns(matrix), vector), offset), lm);
  return true;
}

/// RGBC * IR * 10h.
ALWAYS_INLINE int32x4_t MultiplyColor(const Regs& regs)
{
  const uint8x8_t bytes = vreinterpret_u8_u32(vdup_n_u32(regs.dr32[6] & 0xFFFFFFu));
  const int32x4_t color = vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(vmovl_u8(bytes))));
  return vshlq_n_s32(vmulq_s32(color, LoadIR32(regs)), 4);
}

/// MAC, IR = (base * 1000h + IR * IR0) >> 12. GPL has the last MAC as its base, and GPF nothing.
ALWAYS_INLINE bool AddScaledIR(Regs& regs, bool has_base, bool lm)
{
  const int32x4_t base = has_base ? Load3(&regs.MAC1) : vdupq_n_s32(0);
  if (has_base && !HaveRoom(base))
    return false;

  SetMACAndIR(regs, vaddq_s32(base, vshrq_n_s32(vmull_n_s16(LoadIR(regs), regs.IR0), 12)), lm);
  return true;
}

/// Collects the flags and gives the next colour of the FIFO, from MAC / 10h. The code is in the highest byte.
ALWAYS_INLINE uint32_t PackColor(int32x4_t mac, uint32_t code, uint32x4_t& flags)
{
  alignas(16) static constexpr uint32_t bits[4] = {FLAG_COLOR_R_SATURATED, FLAG_COLOR_G_SATURATED,
                                                   FLAG_COLOR_B_SATURATED, 0};
  const int32x4_t value = vshrq_n_s32(mac, 4);
  const int32x4_t color = vminq_s32(vmaxq_s32(value, vdupq_n_s32(0)), vdupq_n_s32(0xFF));
  flags = vorrq_u32(flags, vbicq_u32(vld1q_u32(bits), vceqq_s32(color, value)));
  const uint16x4_t halves = vmovn_u32(vreinterpretq_u32_s32(color));
  const uint8x8_t bytes = vmovn_u16(vcombine_u16(halves, halves));
  return (vget_lane_u32(vreinterpret_u32_u8(bytes), 0) & 0xFFFFFFu) | (code & 0xFF000000u);
}

ALWAYS_INLINE uint32_t ColorFromMAC(Regs& regs)
{
  uint32x4_t flags = vdupq_n_u32(0);
  const uint32_t color = PackColor(Load3(&regs.MAC1), regs.dr32[6], flags);
  regs.FLAG.bits |= vaddvq_u32(flags);
  return color;
}

/// What the commands for colours do after the products with the matrices.
enum class Shading
{
  Light, // nothing
  Color, // times RGBC
  Depth  // times RGBC, and then towards the far colour
};

/// The commands that give colours to vertices, with sf = 1: NCS, NCT, NCCS, NCCT, NCDS, NCDT, and CC and CDP, which have
/// no vertices but start from IR. Values stay in registers from one step to the next.
template<Shading SHADING, uint32_t NUM_VERTICES>
ALWAYS_INLINE bool Shade(Regs& regs, bool lm)
{
  const int32x4_t background = Load3(regs.BK);
  const int32x4_t far_color = Load3(regs.FC);
  if (!HaveRoom(background) || (SHADING == Shading::Depth && !HaveRoom(far_color)))
    return false;

  const int16x4x3_t light_color = LoadColumns(regs.LCM);
  const uint32_t code = regs.dr32[6];
  const int32x4_t color =
    vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(vmovl_u8(vreinterpret_u8_u32(vdup_n_u32(code & 0xFFFFFFu))))));
  uint32x4_t flags = vdupq_n_u32(0);
  int32x4_t mac, ir;
  uint32_t colors[(NUM_VERTICES == 3) ? 3 : 1];
  for (uint32_t i = 0; i < std::size(colors); i++)
  {
    if constexpr (NUM_VERTICES != 0)
      ir = SaturateIR(Multiply(LoadColumns(regs.LLM), LoadVector(regs, i)), lm, flags);
    else
      ir = vmovl_s16(LoadIR(regs));

    mac = vaddq_s32(Multiply(light_color, vmovn_s32(ir)), background);
    ir = SaturateIR(mac, lm, flags);
    if constexpr (SHADING != Shading::Light)
    {
      const int32x4_t in = vshlq_n_s32(vmulq_s32(color, ir), 4);
      if constexpr (SHADING == Shading::Depth)
      {
        const int32x4_t difference = SaturateIR(vaddq_s32(far_color, vshrq_n_s32(vnegq_s32(in), 12)), false, flags);
        mac = vshrq_n_s32(vmlaq_n_s32(in, difference, regs.IR0), 12);
      }
      else
      {
        mac = vshrq_n_s32(in, 12);
      }
      ir = SaturateIR(mac, lm, flags);
    }
    colors[i] = PackColor(mac, code, flags);
  }

  if constexpr (NUM_VERTICES == 3)
  {
    std::copy_n(colors, 3, &regs.dr32[20]);
  }
  else
  {
    regs.dr32[20] = regs.dr32[21];
    regs.dr32[21] = regs.dr32[22];
    regs.dr32[22] = colors[0];
  }
  regs.FLAG.bits = 0;
  StoreMACAndIR(regs, mac, ir, flags);
  regs.FLAG.UpdateError();
  return true;
}

/// DPCS, DPCT, DCPL and INTPL with sf = 1: from a value towards the far colour.
template<typename Input>
ALWAYS_INLINE bool InterpolateToFarColor(Regs& regs, uint32_t count, bool lm, const Input& input)
{
  const int32x4_t far_color = Load3(regs.FC);
  if (!HaveRoom(far_color))
    return false;

  uint32x4_t flags = vdupq_n_u32(0);
  int32x4_t mac, ir;
  const uint32_t code = regs.dr32[6];
  for (uint32_t i = 0; i < count; i++)
  {
    const int32x4_t in = input();
    const int32x4_t difference = SaturateIR(vaddq_s32(far_color, vshrq_n_s32(vnegq_s32(in), 12)), false, flags);
    mac = vshrq_n_s32(vmlaq_n_s32(in, difference, regs.IR0), 12);
    ir = SaturateIR(mac, lm, flags);
    const uint32_t color = PackColor(mac, code, flags);
    regs.dr32[20] = regs.dr32[21];
    regs.dr32[21] = regs.dr32[22];
    regs.dr32[22] = color;
  }
  regs.FLAG.bits = 0;
  StoreMACAndIR(regs, mac, ir, flags);
  regs.FLAG.UpdateError();
  return true;
}

/// A colour of 8 bits for each part, times 10000h.
ALWAYS_INLINE int32x4_t ExpandColor(uint32_t color)
{
  const uint8x8_t bytes = vreinterpret_u8_u32(vdup_n_u32(color & 0xFFFFFFu));
  return vreinterpretq_s32_u32(vshll_n_u16(vget_low_u16(vmovl_u8(bytes)), 16));
}

/// The division of the GTE: (lhs * 10000h / rhs), with a table for the first step.
ALWAYS_INLINE uint32_t Divide(uint32_t lhs, uint32_t rhs, uint32_t& flags)
{
  if (rhs * 2 <= lhs)
  {
    flags |= FLAG_DIVIDE_OVERFLOW;
    return 0x1FFFF;
  }

  // The divisor isn't zero here.
  const uint32_t shift = static_cast<uint32_t>(__builtin_clz(rhs)) - 16;
  lhs <<= shift;
  rhs <<= shift;

  const uint32_t divisor = rhs | 0x8000;
  const int32_t x = static_cast<int32_t>(0x101 + static_cast<uint32_t>(s_unr_table[((divisor & 0x7FFF) + 0x40) >> 7]));
  const int32_t d = ((static_cast<int32_t>(divisor) * -x) + 0x80) >> 8;
  const uint32_t recip = static_cast<uint32_t>(((x * (0x20000 + d)) + 0x80) >> 8);
  const uint32_t result = static_cast<uint32_t>((static_cast<uint64_t>(lhs) * recip + 0x8000) >> 16);

  // The limit is needed for cases like FE3Fh/7F20h, F015h/780Bh, etc. (these do produce UNR result 20000h, and are
  // saturated to 1FFFFh, but without setting overflow FLAG bits).
  return std::min<uint32_t>(0x1FFFF, result);
}

ALWAYS_INLINE uint32_t GetMAC0Flags(int64_t value)
{
  if (value == static_cast<int32_t>(value))
    return 0;
  return (value < 0) ? FLAG_MAC0_UNDERFLOW : FLAG_MAC0_OVERFLOW;
}

template<uint32_t FLAG>
ALWAYS_INLINE int32_t Limit(int32_t value, int32_t min, int32_t max, uint32_t& flags)
{
  const int32_t limited = std::clamp(value, min, max);
  flags |= (limited != value) ? FLAG : 0;
  return limited;
}

/// The division of the GTE for the three vertices of a triangle. A lane of ok has all bits set if it doesn't overflow.
ALWAYS_INLINE uint32x4_t Divide3(uint32_t lhs, uint32x4_t rhs, uint32x4_t& ok)
{
  const uint32x4_t dividend = vdupq_n_u32(lhs);
  ok = vcgtq_u32(vaddq_u32(rhs, rhs), dividend);

  // With a divisor of zero the result isn't used, but the index still has to be in the table.
  const int32x4_t shift = vreinterpretq_s32_u32(vsubq_u32(vclzq_u32(rhs), vdupq_n_u32(16)));
  const uint32x4_t divisor = vorrq_u32(vshlq_u32(rhs, shift), vdupq_n_u32(0x8000));
  const uint32x4_t index = vsubq_u32(vrshrq_n_u32(divisor, 7), vdupq_n_u32(0x100));
  const uint64_t index01 = vgetq_lane_u64(vreinterpretq_u64_u32(index), 0);
  uint8x16_t entries = vdupq_n_u8(0);
  entries = vld1q_lane_u8(&s_unr_table[static_cast<uint32_t>(index01)], entries, 0);
  entries = vld1q_lane_u8(&s_unr_table[index01 >> 32], entries, 4);
  entries = vld1q_lane_u8(&s_unr_table[vgetq_lane_u32(index, 2)], entries, 8);

  const uint32x4_t x = vaddq_u32(vreinterpretq_u32_u8(entries), vdupq_n_u32(0x101));
  const int32x4_t d = vrshrq_n_s32(vnegq_s32(vreinterpretq_s32_u32(vmulq_u32(divisor, x))), 8);
  const uint32x4_t recip = vrshrq_n_u32(vmulq_u32(x, vaddq_u32(vdupq_n_u32(0x20000), vreinterpretq_u32_s32(d))), 8);
  const uint32x4_t shifted = vshlq_u32(dividend, shift);
  const uint32x4_t result = vrshrn_high_n_u64(vrshrn_n_u64(vmull_u32(vget_low_u32(shifted), vget_low_u32(recip)), 16),
                                              vmull_high_u32(shifted, recip), 16);

  // See Divide() for the limit. An overflow gives the same value.
  return vminq_u32(vornq_u32(result, ok), vdupq_n_u32(0x1FFFF));
}

/// Three rows of a matrix with three vectors, of which each argument has one coordinate.
/// Gives translation + ((matrix * vectors) >> 12), one coordinate in each result, with anything in the last lanes.
ALWAYS_INLINE int32x4x3_t Transform3(const int16_t (*matrix)[3], const int32_t* translation, const int16x4x4_t& v)
{
  const int16x8_t m = vld1q_s16(&matrix[0][0]);
  const int16x4_t last = vld1_dup_s16(&matrix[2][2]);
  int32x4_t x = vmull_laneq_s16(v.val[0], m, 0), y = vmull_laneq_s16(v.val[0], m, 3), z = vmull_laneq_s16(v.val[0], m, 6);

  // Three products of 5555h * 8000h fit in 32 bits.
  const uint16x8_t size = vmaxq_u16(vreinterpretq_u16_s16(vabsq_s16(m)), vreinterpretq_u16_s16(vabsq_s16(vcombine_s16(last, last))));
  int32x4x3_t result;
  if (vmaxvq_u16(size) <= 0x5555)
  {
    x = vmlal_laneq_s16(vmlal_laneq_s16(x, v.val[1], m, 1), v.val[2], m, 2);
    y = vmlal_laneq_s16(vmlal_laneq_s16(y, v.val[1], m, 4), v.val[2], m, 5);
    z = vmlal_s16(vmlal_laneq_s16(z, v.val[1], m, 7), v.val[2], last);
    result.val[0] = vsraq_n_s32(vld1q_dup_s32(&translation[0]), x, 12);
    result.val[1] = vsraq_n_s32(vld1q_dup_s32(&translation[1]), y, 12);
    result.val[2] = vsraq_n_s32(vld1q_dup_s32(&translation[2]), z, 12);
    return result;
  }

  const auto add = [](int32_t offset, int32x4_t a, int32x4_t b, int32x4_t c) {
    const int64x2_t low = vaddw_s32(vaddl_s32(vget_low_s32(a), vget_low_s32(b)), vget_low_s32(c));
    const int64x2_t high = vaddw_high_s32(vaddl_high_s32(a, b), c);
    return vaddq_s32(vdupq_n_s32(offset), vshrn_high_n_s64(vshrn_n_s64(low, 12), high, 12));
  };
  result.val[0] = add(translation[0], x, vmull_laneq_s16(v.val[1], m, 1), vmull_laneq_s16(v.val[2], m, 2));
  result.val[1] = add(translation[1], y, vmull_laneq_s16(v.val[1], m, 4), vmull_laneq_s16(v.val[2], m, 5));
  result.val[2] = add(translation[2], z, vmull_laneq_s16(v.val[1], m, 7), vmull_s16(v.val[2], last));
  return result;
}

/// Limits the values and puts one bit below those of ok: set where the value stays as it is.
ALWAYS_INLINE int32x4_t LimitLanes(int32x4_t value, int32_t min, int32_t max, uint32x4_t& ok)
{
  const int32x4_t limited = vminq_s32(vmaxq_s32(value, vdupq_n_s32(min)), vdupq_n_s32(max));
  ok = vsliq_n_u32(vceqq_s32(limited, value), ok, 1);
  return limited;
}

/// quotients * values + offset, without the lowest 16 bits, which always fits in 32 bits.
template<typename Scale>
ALWAYS_INLINE int32x4_t Project(uint32x4_t quotients, int32x4_t values, int32_t offset, bool scaled, const Scale& scale)
{
  const int32x4_t q = vreinterpretq_s32_u32(quotients);
  const int64x2_t offsets = vdupq_n_s64(offset);
  if (!scaled)
  {
    return vshrn_high_n_s64(vshrn_n_s64(vmlal_s32(offsets, vget_low_s32(q), vget_low_s32(values)), 16),
                            vmlal_high_s32(offsets, q, values), 16);
  }

  int64x2_t low = vmull_s32(vget_low_s32(q), vget_low_s32(values));
  low = vcombine_s64(vdup_n_s64(scale(vgetq_lane_s64(low, 0))), vdup_n_s64(scale(vgetq_lane_s64(low, 1))));
  const int64x2_t high = vdupq_n_s64(scale(static_cast<int64_t>(vgetq_lane_s32(q, 2)) * vgetq_lane_s32(values, 2)));
  return vshrn_high_n_s64(vshrn_n_s64(vaddq_s64(low, offsets), 16), vaddq_s64(high, offsets), 16);
}

/// RTPT with sf = 1 and lm = 0. scale_x changes the width of the picture, if scaled is set.
template<typename ScaleX>
ALWAYS_INLINE bool ProjectTriangle(Regs& regs, bool scaled, const ScaleX& scale_x)
{
  if (!HaveRoom(Load3(regs.TR)))
    return false;

  // Each lane has a vertex, and the last one means nothing.
  const int32x4x3_t mac = Transform3(regs.RT, regs.TR, vld4_s16(regs.V0));

  // One bit for each limit, in the order of FLAG, from the highest one. They are set if the limit was not reached.
  const int32x4_t ir1 = vmovl_s16(vqmovn_s32(mac.val[0]));
  const int32x4_t ir2 = vmovl_s16(vqmovn_s32(mac.val[1]));
  const int32x4_t ir3 = vmovl_s16(vqmovn_s32(mac.val[2]));
  uint32x4_t ok = vceqq_s32(ir1, mac.val[0]);
  ok = vsliq_n_u32(vceqq_s32(ir2, mac.val[1]), ok, 1);
  ok = vsliq_n_u32(vceqq_s32(ir3, mac.val[2]), ok, 1);
  const int32x4_t sz = vminq_s32(vmaxq_s32(mac.val[2], vdupq_n_s32(0)), vdupq_n_s32(0xFFFF));
  ok = vsliq_n_u32(vceqq_s32(sz, mac.val[2]), ok, 4);
  uint32x4_t divide_ok;
  const uint32x4_t quotients = Divide3(regs.H, vreinterpretq_u32_s32(sz), divide_ok);
  ok = vsliq_n_u32(divide_ok, ok, 1);

  // MAC0 fits in 32 bits if these fit in 16.
  const int32x4_t x = Project(quotients, ir1, regs.OFX, scaled, scale_x);
  const int32x4_t y = Project(quotients, ir2, regs.OFY, false, scale_x);
  ok = vsliq_n_u32(vcleq_s32(vmaxq_s32(x, y), vdupq_n_s32(0x7FFF)), ok, 1);
  ok = vsliq_n_u32(vcgeq_s32(vminq_s32(x, y), vdupq_n_s32(-0x8000)), ok, 1);
  const int32x4_t sx = LimitLanes(x, -1024, 1023, ok);
  const int32x4_t sy = LimitLanes(y, -1024, 1023, ok);
  const int32x4_t sxy = vsliq_n_s32(sx, sy, 16);

  const uint32x2_t ok_lanes = vand_u32(vget_low_u32(ok), vdup_laneq_u32(ok, 2));
  const uint32_t all_ok = vget_lane_u32(ok_lanes, 0) & vget_lane_u32(ok_lanes, 1);
  uint32_t flags = (~all_ok << 13) & (FLAG_IR1_SATURATED | FLAG_IR2_SATURATED | FLAG_IR3_SATURATED | FLAG_SZ_SATURATED |
                                      FLAG_DIVIDE_OVERFLOW | FLAG_MAC0_OVERFLOW | FLAG_MAC0_UNDERFLOW |
                                      FLAG_SX2_SATURATED | FLAG_SY2_SATURATED);

  regs.dr32[16] = regs.dr32[19];
  Store3(&regs.dr32[12], sxy);
  Store3(&regs.dr32[17], sz);
  vst1q_lane_u32(&regs.dr32[25], vreinterpretq_u32_s32(mac.val[0]), 2);
  vst1q_lane_u32(&regs.dr32[26], vreinterpretq_u32_s32(mac.val[1]), 2);
  vst1q_lane_u32(&regs.dr32[27], vreinterpretq_u32_s32(mac.val[2]), 2);
  vst1q_lane_u32(&regs.dr32[9], vreinterpretq_u32_s32(ir1), 2);
  vst1q_lane_u32(&regs.dr32[10], vreinterpretq_u32_s32(ir2), 2);
  vst1q_lane_u32(&regs.dr32[11], vreinterpretq_u32_s32(ir3), 2);

  // Depth cueing, of the last vertex only.
  const int64_t depth = static_cast<int64_t>(vgetq_lane_u32(quotients, 2)) * regs.DQA + regs.DQB;
  flags |= GetMAC0Flags(depth);
  regs.dr32[24] = static_cast<uint32_t>(depth);
  regs.dr32[8] = static_cast<uint32_t>(Limit<FLAG_IR0_SATURATED>(static_cast<int32_t>(depth >> 12), 0, 0x1000, flags));

  regs.FLAG.bits = flags;
  regs.FLAG.UpdateError();
  return true;
}

/// RTPS with sf = 1 and lm = 0. scale_x changes the width of the picture.
template<typename ScaleX>
ALWAYS_INLINE bool ProjectVertex(Regs& regs, const ScaleX& scale_x)
{
  const int32x4_t translation = Load3(regs.TR);
  if (!HaveRoom(translation))
    return false;

  const int32x4_t mac = vaddq_s32(Multiply(LoadColumns(regs.RT), LoadVector(regs, 0)), translation);
  uint32x4_t ir_flags = vdupq_n_u32(0);
  const int32x4_t ir = SaturateIR(mac, false, ir_flags);
  uint32_t flags = 0;
  const uint32_t sz = static_cast<uint32_t>(Limit<FLAG_SZ_SATURATED>(vgetq_lane_s32(mac, 2), 0, 0xFFFF, flags));
  const int64_t quotient = Divide(regs.H, sz, flags);

  const int64_t x = scale_x(quotient * vgetq_lane_s32(ir, 0)) + regs.OFX;
  const int64_t y = quotient * vgetq_lane_s32(ir, 1) + regs.OFY;
  const int64_t depth = quotient * regs.DQA + regs.DQB;
  flags |= GetMAC0Flags(x) | GetMAC0Flags(y) | GetMAC0Flags(depth);
  const int32_t sx = Limit<FLAG_SX2_SATURATED>(static_cast<int32_t>(x >> 16), -1024, 1023, flags);
  const int32_t sy = Limit<FLAG_SY2_SATURATED>(static_cast<int32_t>(y >> 16), -1024, 1023, flags);

  regs.dr32[12] = regs.dr32[13];
  regs.dr32[13] = regs.dr32[14];
  regs.dr32[14] = (static_cast<uint32_t>(sx) & 0xFFFFu) | (static_cast<uint32_t>(sy) << 16);
  regs.dr32[16] = regs.dr32[17];
  regs.dr32[17] = regs.dr32[18];
  regs.dr32[18] = regs.dr32[19];
  regs.dr32[19] = sz;
  regs.dr32[24] = static_cast<uint32_t>(depth);
  regs.dr32[8] = static_cast<uint32_t>(Limit<FLAG_IR0_SATURATED>(static_cast<int32_t>(depth >> 12), 0, 0x1000, flags));

  regs.FLAG.bits = flags;
  StoreMACAndIR(regs, mac, ir, ir_flags);
  regs.FLAG.UpdateError();
  return true;
}

/// NCLIP: twice the area of the triangle on the screen.
ALWAYS_INLINE void ClipNormal(Regs& regs)
{
  const int32_t x0 = regs.SXY0[0], y0 = regs.SXY0[1], x1 = regs.SXY1[0], y1 = regs.SXY1[1], x2 = regs.SXY2[0], y2 = regs.SXY2[1];
  const int64_t area = static_cast<int64_t>(x0) * (y1 - y2) + static_cast<int64_t>(x1) * (y2 - y0) +
                       static_cast<int64_t>(x2) * (y0 - y1);
  regs.dr32[24] = static_cast<uint32_t>(area);
  regs.FLAG.bits = GetMAC0Flags(area);
  regs.FLAG.UpdateError();
}

} // namespace GTE::Math
