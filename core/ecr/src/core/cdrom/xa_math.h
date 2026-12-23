#pragma once
#include <arm_neon.h>
#include <array>
#include <cstdint>
#include <cstring>

// The arithmetic of the resampler for the sound of XA sectors, from 37.8 kHz to 44.1 kHz: seven samples for each six.
// oracles/xa_oracle.cpp compares it with plain scalar code.
namespace XAMath {

static constexpr uint32_t RING_SIZE = 32;
static constexpr uint32_t NUM_PHASES = 7;
static constexpr uint32_t NUM_TAPS = 29;

/// The last samples, kept twice, so that they always lie in one piece from the oldest to the newest.
class Ring
{
public:
  explicit Ring(const int16_t* samples)
  {
    std::memcpy(&m_samples[0], samples, RING_SIZE * sizeof(int16_t));
    std::memcpy(&m_samples[RING_SIZE], samples, RING_SIZE * sizeof(int16_t));
  }

  void Set(uint32_t position, int16_t sample) { m_samples[position] = m_samples[position + RING_SIZE] = sample; }
  const int16_t* From(uint32_t position) const { return &m_samples[position]; }
  void Store(int16_t* samples) const { std::memcpy(samples, &m_samples[0], RING_SIZE * sizeof(int16_t)); }

private:
  std::array<int16_t, RING_SIZE * 2> m_samples;
};

using PhaseWeights = std::array<int16_t, RING_SIZE>;
using Phases = std::array<PhaseWeights, NUM_PHASES>;

/// The tables of the hardware start with the place of the next sample and go back from there. This puts them in the
/// order of the ring.
constexpr Phases OrderPhases(const std::array<std::array<int16_t, NUM_TAPS>, NUM_PHASES>& tables)
{
  Phases phases{};
  for (uint32_t phase = 0; phase < NUM_PHASES; phase++)
  {
    for (uint32_t tap = 0; tap < NUM_TAPS; tap++)
      phases[phase][(RING_SIZE - tap) % RING_SIZE] = tables[phase][tap];
  }
  return phases;
}

/// The sum of samples[i] * weights[i] / 0x8000, each rounded towards zero, limited to 16 bits.
inline int16_t Interpolate(const int16_t* samples, const PhaseWeights& weights)
{
  const auto add = [](int32x4_t sum, int32x4_t product) {
    const uint32x4_t bits = vreinterpretq_u32_s32(product);
    const uint32x4_t sign = vreinterpretq_u32_s32(vshrq_n_s32(product, 31));
    return vsraq_n_s32(sum, vreinterpretq_s32_u32(vsraq_n_u32(bits, sign, 17)), 15);
  };

  int32x4_t low = vdupq_n_s32(0), high = vdupq_n_s32(0);
  for (uint32_t i = 0; i < RING_SIZE; i += 8)
  {
    const int16x8_t a = vld1q_s16(&samples[i]);
    const int16x8_t b = vld1q_s16(&weights[i]);
    low = add(low, vmull_s16(vget_low_s16(a), vget_low_s16(b)));
    high = add(high, vmull_high_s16(a, b));
  }
  return vqmovns_s32(vaddvq_s32(vaddq_s32(low, high)));
}

} // namespace XAMath
