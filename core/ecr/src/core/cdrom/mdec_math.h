#pragma once
#include <arm_neon.h>
#include <cstdint>

// The arithmetic of the MDEC's video decoder. It has the same rounding as the scalar code in oracles/mdec_oracle.cpp,
// which compares every function here with it. There are two decoders, chosen by the setting for old MDEC routines (on by
// default): the names of one end in "Old", the other has more precise coefficients and the rounding of Mednafen.
namespace MDECMath {

/// Adds a * b / 8 to the sum, rounded towards zero for each product.
inline int32x4_t AddProductDiv8(int32x4_t sum, int16x4_t a, int16_t b)
{
  const int32x4_t product = vmull_n_s16(a, b);
  const int32x4_t rounded =
    vreinterpretq_s32_u32(vsraq_n_u32(vreinterpretq_u32_s32(product), vreinterpretq_u32_s32(vshrq_n_s32(product, 31)), 29));
  return vsraq_n_s32(sum, rounded, 3);
}

/// One row of a matrix product: the sum of coefficients[i] * scale_table[i][0..7] / 8, divided by 32768 to nearest.
inline int16x8_t TransformRow(const int16_t* coefficients, const int16_t* scale_table)
{
  int32x4_t low = vdupq_n_s32(0), high = vdupq_n_s32(0);
  for (uint32_t i = 0; i < 8; i++)
  {
    const int16x8_t row = vld1q_s16(&scale_table[i * 8]);
    low = AddProductDiv8(low, vget_low_s16(row), coefficients[i]);
    high = AddProductDiv8(high, vget_high_s16(row), coefficients[i]);
  }

  // No coefficient is above 0x4000, so neither is a result.
  return vcombine_s16(vrshrn_n_s32(low, 15), vrshrn_n_s32(high, 15));
}

/// The hardware keeps 9 bits of a result and then limits it to 8.
inline int16x8_t Clamp9To8(int16x8_t value)
{
  value = vshrq_n_s16(vshlq_n_s16(value, 7), 7);
  return vmaxq_s16(vminq_s16(value, vdupq_n_s16(127)), vdupq_n_s16(-128));
}

/// Inverse cosine transform. The coefficients have 4 bits of fraction and are within -0x4000 and 0x3FFF.
inline void InverseDCT(int16_t* block, const int16_t* scale_table)
{
  int16x8_t rows[8];
  for (uint32_t i = 0; i < 8; i++)
  {
    // Most blocks have nothing in the higher frequencies.
    const int16x8_t coefficients = vld1q_s16(&block[i * 8]);
    const uint64x2_t bits = vreinterpretq_u64_s16(coefficients);
    rows[i] = ((vgetq_lane_u64(bits, 0) | vgetq_lane_u64(bits, 1)) == 0) ? vdupq_n_s16(0) :
                                                                         TransformRow(&block[i * 8], scale_table);
  }

  const int16x8x2_t a = vtrnq_s16(rows[0], rows[1]), b = vtrnq_s16(rows[2], rows[3]);
  const int16x8x2_t c = vtrnq_s16(rows[4], rows[5]), d = vtrnq_s16(rows[6], rows[7]);
  const auto pair32 = [](int16x8_t x, int16x8_t y) { return vtrnq_s32(vreinterpretq_s32_s16(x), vreinterpretq_s32_s16(y)); };
  const int32x4x2_t ab0 = pair32(a.val[0], b.val[0]), ab1 = pair32(a.val[1], b.val[1]);
  const int32x4x2_t cd0 = pair32(c.val[0], d.val[0]), cd1 = pair32(c.val[1], d.val[1]);
  int16_t columns[64];
  const auto store = [&columns](uint32_t i, int32x4_t upper, int32x4_t lower) {
    const int64x2_t x = vreinterpretq_s64_s32(upper), y = vreinterpretq_s64_s32(lower);
    vst1q_s16(&columns[i * 8], vreinterpretq_s16_s64(vtrn1q_s64(x, y)));
    vst1q_s16(&columns[(i + 4) * 8], vreinterpretq_s16_s64(vtrn2q_s64(x, y)));
  };
  store(0, ab0.val[0], cd0.val[0]);
  store(1, ab1.val[0], cd1.val[0]);
  store(2, ab0.val[1], cd0.val[1]);
  store(3, ab1.val[1], cd1.val[1]);

  for (uint32_t i = 0; i < 8; i++)
    vst1q_s16(&block[i * 8], Clamp9To8(TransformRow(&columns[i * 8], scale_table)));
}

/// Inverse cosine transform of the old routines. The coefficients are within -0x400 and 0x3FF.
inline void InverseDCTOld(int16_t* block, const int16_t* scale_table)
{
  int32x4_t low[8], high[8];
  for (uint32_t y = 0; y < 8; y++)
    low[y] = high[y] = vdupq_n_s32(0);

  for (uint32_t u = 0; u < 8; u++)
  {
    // Most blocks have nothing in the higher frequencies.
    const int16x8_t coefficients = vld1q_s16(&block[u * 8]);
    const uint64x2_t bits = vreinterpretq_u64_s16(coefficients);
    if ((vgetq_lane_u64(bits, 0) | vgetq_lane_u64(bits, 1)) == 0)
      continue;

    for (uint32_t y = 0; y < 8; y++)
    {
      low[y] = vmlal_n_s16(low[y], vget_low_s16(coefficients), scale_table[u * 8 + y]);
      high[y] = vmlal_n_s16(high[y], vget_high_s16(coefficients), scale_table[u * 8 + y]);
    }
  }

  int32x4_t scale_low[8], scale_high[8];
  for (uint32_t u = 0; u < 8; u++)
  {
    const int16x8_t row = vld1q_s16(&scale_table[u * 8]);
    scale_low[u] = vmovl_s16(vget_low_s16(row));
    scale_high[u] = vmovl_s16(vget_high_s16(row));
  }

  for (uint32_t y = 0; y < 8; y++)
  {
    int32_t values[8];
    vst1q_s32(&values[0], low[y]);
    vst1q_s32(&values[4], high[y]);

    int64x2_t sums[4] = {vdupq_n_s64(0), vdupq_n_s64(0), vdupq_n_s64(0), vdupq_n_s64(0)};
    for (uint32_t u = 0; u < 8; u++)
    {
      const int32x2_t value = vdup_n_s32(values[u]);
      sums[0] = vmlal_s32(sums[0], vget_low_s32(scale_low[u]), value);
      sums[1] = vmlal_s32(sums[1], vget_high_s32(scale_low[u]), value);
      sums[2] = vmlal_s32(sums[2], vget_low_s32(scale_high[u]), value);
      sums[3] = vmlal_s32(sums[3], vget_high_s32(scale_high[u]), value);
    }

    const int32x4_t result_low = vcombine_s32(vrshrn_n_s64(sums[0], 32), vrshrn_n_s64(sums[1], 32));
    const int32x4_t result_high = vcombine_s32(vrshrn_n_s64(sums[2], 32), vrshrn_n_s64(sums[3], 32));
    vst1q_s16(&block[y * 8], Clamp9To8(vcombine_s16(vmovn_s32(result_low), vmovn_s32(result_high))));
  }
}

/// Divides by 16384, rounded towards zero.
inline int16x4_t DivideQ14(int32x4_t value)
{
  const uint32x4_t bias = vshrq_n_u32(vreinterpretq_u32_s32(vshrq_n_s32(value, 31)), 18);
  return vshrn_n_s32(vaddq_s32(value, vreinterpretq_s32_u32(bias)), 14);
}

/// Converts 8x8 pixels to 0x00BBGGRR. The chroma blocks point to the 4x4 values for these pixels; out has 16 a row.
/// Unsigned colours have 128 added.
template<bool old_routines>
inline void YUVToRGB(uint32_t* out, const int16_t* cr_block, const int16_t* cb_block, const int16_t* y_block,
                     bool signed_output)
{
  const uint8x8_t sign = vdup_n_u8(signed_output ? 0x00 : 0x80);
  for (uint32_t row = 0; row < 4; row++)
  {
    const int16x4_t cr = vld1_s16(&cr_block[row * 8]);
    const int16x4_t cb = vld1_s16(&cb_block[row * 8]);

    int16x4_t r, g, b;
    if constexpr (old_routines)
    {
      // 1.402, -0.3437, -0.7143 and 1.772 in 14 bits of fraction, the same on every compiler, unlike floating point
      r = DivideQ14(vmull_n_s16(cr, 22970));
      g = DivideQ14(vmlal_n_s16(vmull_n_s16(cb, -5631), cr, -11703));
      b = DivideQ14(vmull_n_s16(cb, 29032));
    }
    else
    {
      r = vrshrn_n_s32(vmull_n_s16(cr, 359), 8);
      g = vrshrn_n_s32(vaddl_s16(vand_s16(vmul_n_s16(cb, -88), vdup_n_s16(~0x1F)),
                                 vand_s16(vmul_n_s16(cr, -183), vdup_n_s16(~0x07))), 8);
      b = vrshrn_n_s32(vmull_n_s16(cb, 454), 8);
    }

    const int16x8_t r2 = vcombine_s16(vzip1_s16(r, r), vzip2_s16(r, r));
    const int16x8_t g2 = vcombine_s16(vzip1_s16(g, g), vzip2_s16(g, g));
    const int16x8_t b2 = vcombine_s16(vzip1_s16(b, b), vzip2_s16(b, b));
    for (uint32_t line = row * 2; line < row * 2 + 2; line++)
    {
      const int16x8_t y = vld1q_s16(&y_block[line * 8]);
      const auto channel = [y, sign](int16x8_t chroma) {
        const int16x8_t sum = vaddq_s16(y, chroma);
        return veor_u8(vreinterpret_u8_s8(old_routines ? vqmovn_s16(sum) : vmovn_s16(Clamp9To8(sum))), sign);
      };
      const uint8x8x4_t pixels = {{channel(r2), channel(g2), channel(b2), vdup_n_u8(0)}};
      vst4_u8(reinterpret_cast<uint8_t*>(&out[line * 16]), pixels);
    }
  }
}

/// Packs 256 pixels of 0x00BBGGRR into 3 bytes each.
inline void PackRGB24(uint32_t* out, const uint32_t* in)
{
  for (uint32_t i = 0; i < 256; i += 16)
  {
    const uint8x16x4_t pixels = vld4q_u8(reinterpret_cast<const uint8_t*>(&in[i]));
    const uint8x16x3_t colours = {{pixels.val[0], pixels.val[1], pixels.val[2]}};
    vst3q_u8(reinterpret_cast<uint8_t*>(out) + i * 3, colours);
  }
}

/// Converts 256 pixels of 0x00BBGGRR to 5 bits a colour. The old routines drop the lower bits instead of rounding.
inline void PackRGB15(uint32_t* out, const uint32_t* in, bool signed_output, bool bit15, bool old_routines)
{
  const uint8x16_t bias = vdupq_n_u8(old_routines ? 0 : 4);
  const uint8x16_t sign8 = vdupq_n_u8(signed_output ? 0x80 : 0x00);
  const uint16x8_t flags = vdupq_n_u16(static_cast<uint16_t>((signed_output ? 0x4210 : 0) | (bit15 ? 0x8000 : 0)));
  for (uint32_t i = 0; i < 256; i += 16)
  {
    const uint8x16x4_t pixels = vld4q_u8(reinterpret_cast<const uint8_t*>(&in[i]));
    const auto to5 = [sign8, bias](uint8x16_t c) { return vshrq_n_u8(vqaddq_u8(veorq_u8(c, sign8), bias), 3); };
    const uint8x16_t r = to5(pixels.val[0]), g = to5(pixels.val[1]), b = to5(pixels.val[2]);
    const auto pack = [flags](uint8x8_t r5, uint8x8_t g5, uint8x8_t b5) {
      return veorq_u16(vorrq_u16(vorrq_u16(vmovl_u8(r5), vshll_n_u8(g5, 5)), vshlq_n_u16(vmovl_u8(b5), 10)), flags);
    };
    uint16_t* const dst = reinterpret_cast<uint16_t*>(out) + i;
    vst1q_u16(dst, pack(vget_low_u8(r), vget_low_u8(g), vget_low_u8(b)));
    vst1q_u16(dst + 8, pack(vget_high_u8(r), vget_high_u8(g), vget_high_u8(b)));
  }
}

} // namespace MDECMath
