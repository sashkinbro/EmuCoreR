// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
//
// XA oracle: compares the resampler for the sound of XA sectors (core/cdrom/xa_math.h) with plain scalar code: every
// place in the ring, random and extreme samples, random and extreme weights; and the decoder of the sectors
// (common/cd_image/cd_xa.cpp) with what the documentation of the console says. It doesn't need the core.
//
// Build:  clang++ --target=aarch64-none-linux-android26 -std=c++17 -O2 -Wall -Wextra -static-libstdc++ -Icore/ecr/src
//         core/ecr/oracles/xa_oracle.cpp core/ecr/src/common/cd_image/cd_xa.cpp -o xa_oracle
#include "common/cd_image/cd_xa.h"
#include "core/cdrom/xa_math.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <random>
#include <vector>

namespace {

using Tables = std::array<std::array<int16_t, XAMath::NUM_TAPS>, XAMath::NUM_PHASES>;

int16_t Reference(const int16_t* ring, const std::array<int16_t, XAMath::NUM_TAPS>& table, uint32_t position) {
  int32_t sum = 0;
  for (uint32_t i = 0; i < XAMath::NUM_TAPS; i++)
    sum += (int32_t(ring[(position - i) & (XAMath::RING_SIZE - 1)]) * int32_t(table[i])) / 0x8000;
  return static_cast<int16_t>(std::clamp<int32_t>(sum, -0x8000, 0x7FFF));
}

// One block of 28 samples, as psx-spx describes it. The last two samples are kept after the limit.
void ReferenceBlock(const uint8_t* chunk, uint32_t block, bool wide, int32_t& old, int32_t& older, int16_t* out, uint32_t step) {
  constexpr int32_t kPositive[] = {0, 60, 115, 98}, kNegative[] = {0, 0, -52, -55};
  const uint32_t header = chunk[4 + block];
  const uint32_t range = (header & 15) > 12 ? 9 : (header & 15);
  const uint32_t filter = (header >> 4) & 3;
  for (uint32_t i = 0; i < 28; i++) {
    int32_t value;
    if (wide) value = static_cast<int8_t>(chunk[16 + i * 4 + block]) * 256;
    else value = ((((chunk[16 + i * 4 + block / 2] >> ((block & 1) * 4)) & 15) ^ 8) - 8) * 4096;
    const int32_t sample = std::clamp((value >> range) + (old * kPositive[filter] + older * kNegative[filter] + 32) / 64, -0x8000, 0x7FFF);
    older = old;
    old = sample;
    out[i * step] = static_cast<int16_t>(sample);
  }
}

bool CheckDecoder(std::mt19937& rng) {
  uint32_t wrong = 0, limited = 0, count = 0;
  std::array<int32_t, 4> last{}, expected_last{};
  for (uint32_t round = 0; round < 800; round++) {
    const bool stereo = round & 1, wide = round & 2;
    std::vector<uint8_t> sector(2352);
    for (uint8_t& byte : sector) byte = static_cast<uint8_t>(rng());
    if (round & 4)  // the same loud sound for long
      for (uint32_t i = 24; i < sector.size(); i++) sector[i] = ((i - 24) / 128 & 1) ? 0x77 : 0x88;
    sector[19] = static_cast<uint8_t>((stereo ? 1 : 0) | (wide ? 0x10 : 0));
    for (uint32_t chunk = 0; chunk < 18; chunk++)
      for (uint32_t i = 0; i < 16; i++) sector[24 + chunk * 128 + i] = static_cast<uint8_t>(rng() & (round & 4 ? 0x31 : 0x3F));

    const uint32_t blocks = wide ? 4 : 8, samples = 18 * 28 * blocks;
    std::vector<int16_t> expected(samples), got(4032);
    for (uint32_t chunk = 0; chunk < 18; chunk++) {
      for (uint32_t block = 0; block < blocks; block++) {
        int16_t* out = &expected[chunk * 28 * blocks];
        out += stereo ? (block / 2) * 56 + (block & 1) : block * 28;
        const uint32_t channel = stereo ? (block & 1) * 2 : 0;
        ReferenceBlock(&sector[24 + chunk * 128], block, wide, expected_last[channel], expected_last[channel + 1], out, stereo ? 2 : 1);
      }
    }
    CDXA::DecodeADPCMSector(sector.data(), got.data(), last.data());
    for (uint32_t i = 0; i < samples; i++) {
      wrong += got[i] != expected[i];
      limited += expected[i] == 32767 || expected[i] == -32768;
    }
    wrong += last != expected_last;
    last = expected_last;
    count += samples;
  }
  const bool ok = wrong == 0 && limited > 0 && limited < count;
  std::printf("%s decoder: %u samples, %u wrong, %u at the limit\n", ok ? "PASS" : "FAIL", count, wrong, limited);
  return ok;
}

template <typename F>
double NanosecondsPerCall(uint32_t count, const F& f) {
  const auto start = std::chrono::steady_clock::now();
  for (uint32_t i = 0; i < count; i++) f(i);
  return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / count;
}

}  // namespace

int main() {
  std::mt19937 rng(1);
  const auto sample = [&rng](uint32_t kind) -> int16_t {
    switch (kind % 4) {
      case 0: return static_cast<int16_t>(rng());
      case 1: return (rng() & 1) ? 32767 : -32768;
      case 2: return static_cast<int16_t>(static_cast<int32_t>(rng() % 9) - 4);
      default: return static_cast<int16_t>(static_cast<int16_t>(rng()) >> (rng() % 16));
    }
  };

  int failures = 0;
  uint32_t wrong = 0, limited = 0, count = 0;
  Tables tables{};
  XAMath::Phases phases{};
  std::array<int16_t, XAMath::RING_SIZE> plain{};
  for (uint32_t round = 0; round < 4000; round++) {
    for (auto& table : tables)
      for (int16_t& weight : table) weight = static_cast<int16_t>(sample(round / 4) >> (round % 3));
    phases = XAMath::OrderPhases(tables);

    XAMath::Ring ring(plain.data());
    uint32_t position = rng() % XAMath::RING_SIZE;
    for (uint32_t i = 0; i < 70; i++) {
      const int16_t value = sample(round);
      plain[position] = value;
      ring.Set(position, value);
      position = (position + 1) % XAMath::RING_SIZE;
      for (uint32_t phase = 0; phase < XAMath::NUM_PHASES; phase++) {
        const int16_t expected = Reference(plain.data(), tables[phase], position);
        wrong += XAMath::Interpolate(ring.From(position), phases[phase]) != expected;
        limited += expected == 32767 || expected == -32768;
        count++;
      }
    }
    std::array<int16_t, XAMath::RING_SIZE> stored;
    ring.Store(stored.data());
    wrong += stored != plain;
  }
  const bool ok = wrong == 0 && limited > 0 && limited < count;
  failures += !ok;
  std::printf("%s resampler: %u samples, %u wrong, %u at the limit\n", ok ? "PASS" : "FAIL", count, wrong, limited);

  failures += !CheckDecoder(rng);

  volatile int32_t sink = 0;
  const XAMath::Ring ring(plain.data());
  const double scalar = NanosecondsPerCall(1000000, [&](uint32_t i) { sink = sink + Reference(plain.data(), tables[i % 7], i); });
  const double vector = NanosecondsPerCall(1000000, [&](uint32_t i) {
    sink = sink + XAMath::Interpolate(ring.From(i % XAMath::RING_SIZE), phases[i % 7]);
  });
  std::printf("time of a sample: scalar %.1f ns, vector %.1f ns\n", scalar, vector);
  std::printf("XA Oracle Summary: %d failures\n", failures);
  return failures == 0 ? 0 : 1;
}
