// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
//
// MDEC oracle: compares the vector arithmetic of the video decoder (core/cdrom/mdec_math.h) with plain scalar code.
//
// Colours are checked for every Y, Cb and Cr; the transform for random blocks, blocks with the largest values, and
// blocks with few coefficients, with random scale tables and the usual one. Both decoders are checked: the "old"
// routines, which are the default, and the others. It doesn't need the core.
//
// Build:  clang++ --target=aarch64-none-linux-android26 -std=c++17 -O2 -Wall -Wextra -static-libstdc++ -Icore/ecr/src
//         core/ecr/oracles/mdec_oracle.cpp -o mdec_oracle
#include "core/cdrom/mdec_math.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>

namespace {

int32_t SignExtend9(int32_t v) { return static_cast<int32_t>(static_cast<uint32_t>(v) << 23) >> 23; }
int32_t Limit(int32_t v) { return std::clamp(SignExtend9(v), -128, 127); }

void ReferenceDCT(int16_t* blk, const int16_t* scale) {
  int32_t temp[64];
  for (int x = 0; x < 8; x++)
    for (int y = 0; y < 8; y++) {
      int32_t sum = 0;
      for (int z = 0; z < 8; z++) sum += (int32_t(blk[x * 8 + z]) * int32_t(scale[z * 8 + y])) / 8;
      temp[y * 8 + x] = (sum + 0x4000) >> 15;
    }
  for (int x = 0; x < 8; x++)
    for (int y = 0; y < 8; y++) {
      int32_t sum = 0;
      for (int z = 0; z < 8; z++) sum += (temp[x * 8 + z] * int32_t(scale[z * 8 + y])) / 8;
      blk[x * 8 + y] = static_cast<int16_t>(Limit((sum + 0x4000) >> 15));
    }
}

void ReferenceDCTOld(int16_t* blk, const int16_t* scale) {
  int64_t temp[64];
  for (int x = 0; x < 8; x++)
    for (int y = 0; y < 8; y++) {
      int64_t sum = 0;
      for (int u = 0; u < 8; u++) sum += int32_t(blk[u * 8 + x]) * int32_t(scale[u * 8 + y]);
      temp[x + y * 8] = sum;
    }
  for (int x = 0; x < 8; x++)
    for (int y = 0; y < 8; y++) {
      int64_t sum = 0;
      for (int u = 0; u < 8; u++) sum += temp[u + y * 8] * int32_t(scale[u * 8 + x]);
      blk[x + y * 8] = static_cast<int16_t>(Limit(static_cast<int32_t>((sum >> 32) + ((sum >> 31) & 1))));
    }
}

uint32_t ReferencePixelOld(int32_t y, int32_t cb, int32_t cr, bool is_signed) {
  const int32_t add = is_signed ? 0 : 128;
  const int32_t r = std::clamp(y + 22970 * cr / 16384, -128, 127) + add;
  const int32_t g = std::clamp(y + (-5631 * cb + -11703 * cr) / 16384, -128, 127) + add;
  const int32_t b = std::clamp(y + 29032 * cb / 16384, -128, 127) + add;
  return (static_cast<uint32_t>(r) & 0xFF) | ((static_cast<uint32_t>(g) & 0xFF) << 8) | ((static_cast<uint32_t>(b) & 0xFF) << 16);
}

uint32_t ReferencePixel(int32_t y, int32_t cb, int32_t cr, bool is_signed) {
  const int32_t add = is_signed ? 0 : 128;
  const int32_t r = Limit(y + ((359 * cr + 0x80) >> 8)) + add;
  const int32_t g = Limit(y + ((((-88 * cb) & ~0x1F) + ((-183 * cr) & ~0x07) + 0x80) >> 8)) + add;
  const int32_t b = Limit(y + ((454 * cb + 0x80) >> 8)) + add;
  return (static_cast<uint32_t>(r) & 0xFF) | ((static_cast<uint32_t>(g) & 0xFF) << 8) | ((static_cast<uint32_t>(b) & 0xFF) << 16);
}

uint16_t ReferenceRGB15(uint32_t color, bool is_signed, bool bit15, bool old_routines) {
  uint16_t out = bit15 ? 0x8000 : 0;
  for (int i = 0; i < 3; i++) {
    uint32_t c = (color >> (i * 8)) & 0xFF;
    if (is_signed) c ^= 0x80;
    c = old_routines ? (c >> 3) : std::min<uint32_t>((c + 4) >> 3, 31);
    if (is_signed) c ^= 0x10;
    out |= static_cast<uint16_t>(c << (i * 5));
  }
  return out;
}

int g_checks = 0, g_failures = 0;
void Result(const char* name, uint64_t cases, uint64_t wrong) {
  g_checks++;
  if (wrong) g_failures++;
  std::printf("%s %-28s cases=%llu wrong=%llu\n", wrong ? "FAIL" : "PASS", name, static_cast<unsigned long long>(cases),
              static_cast<unsigned long long>(wrong));
}

void UsualScaleTable(int16_t* scale) {
  for (int z = 0; z < 8; z++)
    for (int y = 0; y < 8; y++)
      scale[z * 8 + y] = static_cast<int16_t>(std::lround((z == 0 ? std::sqrt(0.5) : 1.0) * std::cos((2 * y + 1) * z * M_PI / 16) * 32767));
}

template<typename Fill>
void CheckDCT(const char* name, bool old_routines, uint32_t cases, Fill fill) {
  std::mt19937 rng(1234);
  uint64_t wrong = 0;
  for (uint32_t i = 0; i < cases; i++) {
    int16_t scale[64], expected[64], got[64];
    fill(rng, expected, scale);
    if (old_routines) {
      for (int16_t& value : expected) value >>= 4; // the others have 4 bits of fraction
    }
    std::memcpy(got, expected, sizeof(got));
    if (old_routines) {
      ReferenceDCTOld(expected, scale);
      MDECMath::InverseDCTOld(got, scale);
    } else {
      ReferenceDCT(expected, scale);
      MDECMath::InverseDCT(got, scale);
    }
    wrong += std::memcmp(expected, got, sizeof(got)) != 0;
  }
  char text[64];
  std::snprintf(text, sizeof(text), "%s%s", name, old_routines ? "_old" : "");
  Result(text, cases, wrong);
}

template<bool old_routines>
void CheckColours() {
  for (const bool is_signed : {false, true}) {
    uint64_t wrong = 0;
    for (int32_t cr = -128; cr < 128; cr++) {
      for (int32_t y = -128; y < 128; y++) {
        // 16 values of Cb in each block of 4x4, so each pixel of the 8x8 has one of them
        for (int32_t cb_base = -128; cb_base < 128; cb_base += 16) {
          int16_t cr_block[64], cb_block[64], y_block[64];
          uint32_t out[256];
          std::fill_n(cr_block, 64, static_cast<int16_t>(-128)); // what is outside the 4x4 must not be used
          std::fill_n(cb_block, 64, static_cast<int16_t>(127));
          std::fill_n(out, 256, 0xDEADBEEFu);
          for (int i = 0; i < 16; i++) {
            cr_block[(i / 4) * 8 + i % 4] = static_cast<int16_t>(cr);
            cb_block[(i / 4) * 8 + i % 4] = static_cast<int16_t>(cb_base + i);
          }
          // four different Y for each colour, one of them in turn being y
          for (int i = 0; i < 64; i++) y_block[i] = static_cast<int16_t>(((y + 128 + (i & 1) * 77 + ((i >> 3) & 1) * 131) & 0xFF) - 128);
          MDECMath::YUVToRGB<old_routines>(out, cr_block, cb_block, y_block, is_signed);
          for (int py = 0; py < 16; py++)
            for (int px = 0; px < 16; px++) {
              const auto reference = old_routines ? &ReferencePixelOld : &ReferencePixel;
              const uint32_t expected = (px < 8 && py < 8) ?
                reference(y_block[py * 8 + px], cb_base + (py / 2) * 4 + px / 2, cr, is_signed) : 0xDEADBEEFu;
              wrong += out[py * 16 + px] != expected;
            }
        }
      }
    }
    char text[64];
    std::snprintf(text, sizeof(text), "yuv_every_colour_%s%s", is_signed ? "signed" : "unsigned", old_routines ? "_old" : "");
    Result(text, 1u << 24, wrong);
  }
}

template<typename Function>
double NanosecondsPerCall(uint32_t calls, const Function& function) {
  const auto start = std::chrono::steady_clock::now();
  for (uint32_t i = 0; i < calls; i++) function(i);
  return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / calls;
}

} // namespace

int main() {
  const auto coefficient = [](std::mt19937& rng) { return static_cast<int16_t>(static_cast<int32_t>(rng() & 0x7FFF) - 0x4000); };
  for (const bool old_routines : {true, false}) {
    CheckDCT("idct_random", old_routines, 300000, [&](std::mt19937& rng, int16_t* blk, int16_t* scale) {
      for (int i = 0; i < 64; i++) { blk[i] = coefficient(rng); scale[i] = static_cast<int16_t>(rng()); }
    });
    CheckDCT("idct_limits", old_routines, 300000, [&](std::mt19937& rng, int16_t* blk, int16_t* scale) {
      static constexpr int16_t kBlock[] = {-0x4000, 0x3FFF, 0, 1, -1, 7, -7, -8}, kScale[] = {-32768, 32767, 0, 1, -1, 3, -3, 8};
      for (int i = 0; i < 64; i++) { blk[i] = kBlock[rng() % 8]; scale[i] = kScale[rng() % 8]; }
    });
    CheckDCT("idct_all_at_one_limit", old_routines, 4, [n = 0](std::mt19937&, int16_t* blk, int16_t* scale) mutable {
      for (int i = 0; i < 64; i++) { blk[i] = (n & 1) ? -0x4000 : 0x3FFF; scale[i] = (n & 2) ? -32768 : 32767; }
      n++;
    });
    CheckDCT("idct_few_coefficients", old_routines, 300000, [&](std::mt19937& rng, int16_t* blk, int16_t* scale) {
      std::fill_n(blk, 64, int16_t(0));
      for (uint32_t i = rng() % 6; i > 0; i--) blk[rng() % 64] = static_cast<int16_t>(coefficient(rng) >> (rng() % 12));
      UsualScaleTable(scale);
    });
  }
  CheckColours<true>();
  CheckColours<false>();

  {
    std::mt19937 rng(99);
    uint64_t wrong24 = 0, wrong15 = 0;
    for (uint32_t n = 0; n < 4096; n++) {
      uint32_t in[256], out[192], out15[128];
      for (uint32_t i = 0; i < 256; i++) in[i] = (n < 256) ? ((i * 0x010101u + n * 0x000100u) & 0xFFFFFFu) : (rng() & 0xFFFFFFu);
      uint8_t expected[768];
      for (uint32_t i = 0; i < 256; i++)
        for (uint32_t c = 0; c < 3; c++) expected[i * 3 + c] = static_cast<uint8_t>(in[i] >> (c * 8));
      MDECMath::PackRGB24(out, in);
      wrong24 += std::memcmp(out, expected, sizeof(out)) != 0;
      const bool is_signed = (n & 1) != 0, bit15 = (n & 2) != 0, old_routines = (n & 4) != 0;
      MDECMath::PackRGB15(out15, in, is_signed, bit15, old_routines);
      for (uint32_t i = 0; i < 256; i++)
        wrong15 += static_cast<uint16_t>(out15[i / 2] >> ((i & 1) * 16)) != ReferenceRGB15(in[i], is_signed, bit15, old_routines);
    }
    Result("pack_24_bit", 4096, wrong24);
    Result("pack_15_bit", 4096, wrong15);
  }

  {
    // How long a block takes; the picture of a video has 6 of them for 16x16 pixels.
    std::mt19937 rng(5);
    int16_t scale[64], source[64][64];
    UsualScaleTable(scale);
    for (auto& block : source)
      for (int i = 0; i < 64; i++) block[i] = (i % 8 + i / 8 < 4) ? static_cast<int16_t>(coefficient(rng) >> (5 + i % 8)) : int16_t(0);
    volatile int32_t sink = 0;
    const auto run = [&](auto&& transform) {
      return NanosecondsPerCall(200000, [&](uint32_t i) {
        int16_t block[64];
        std::memcpy(block, source[i % 64], sizeof(block));
        transform(block);
        sink = sink + block[i % 64];
      });
    };
    const double reference_old = run([&](int16_t* block) { ReferenceDCTOld(block, scale); });
    const double vector_old = run([&](int16_t* block) { MDECMath::InverseDCTOld(block, scale); });
    std::printf("time of a transform, old routines: scalar %.0f ns, vector %.0f ns\n", reference_old, vector_old);
    const double reference = run([&](int16_t* block) { ReferenceDCT(block, scale); });
    const double vector = run([&](int16_t* block) { MDECMath::InverseDCT(block, scale); });
    std::printf("time of a transform: scalar %.0f ns, vector %.0f ns\n", reference, vector);
  }

  std::printf("MDEC Oracle Summary: %d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
