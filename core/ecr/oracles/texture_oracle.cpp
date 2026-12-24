// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Texture oracle: compares the pages that the texture cache decodes (core/gpu/hw/gpu_hw_texture_cache.cpp) with plain code
// that takes one texel after the other: every mode, pages and palettes that wrap around VRAM, both formats. It doesn't
// need the core.
//
// Build:  clang++ --target=aarch64-none-linux-android26 -std=c++17 -O2 -Wall -Wextra -static-libstdc++ -ffunction-sections -Wl,--gc-sections
//         -Icore/ecr/oracles/stubs -Icore/ecr/src -Icore/ecr/dep/xxhash/include core/ecr/oracles/texture_oracle.cpp
//         core/ecr/src/core/gpu/hw/gpu_hw_texture_cache.cpp core/ecr/src/common/io/state_wrapper.cpp
//         -x c++ core/ecr/dep/xxhash/src/xxhash.c -o texture_oracle
#include "core/gpu/hw/gpu_hw_texture_cache.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

namespace {

using Cache = GPUTexturePageCache;

uint16_t Texel(const std::vector<uint16_t>& vram, const Cache::SourceKey& key, uint32_t x, uint32_t y) {
  const uint32_t shift = key.mode == GPUTextureMode::Palette4Bit ? 2 : key.mode == GPUTextureMode::Palette8Bit ? 1 : 0;
  const uint16_t word = vram[((key.page_y + y) & 511) * 1024 + ((key.page_x + (x >> shift)) & 1023)];
  if (shift == 0) return word;
  const uint32_t bits = shift == 2 ? 4 : 8;
  const uint32_t index = (word >> ((x & ((1u << shift) - 1)) * bits)) & ((1u << bits) - 1);
  return vram[(key.palette_y & 511) * 1024 + ((key.palette_x + index) & 1023)];
}

uint16_t Packed(uint16_t p) {
  const uint32_t r = p & 31, g = (p >> 5) & 31, b = (p >> 10) & 31;
  return static_cast<uint16_t>((p & 0x8000) | (r << 10) | (g << 5) | b);
}

uint32_t Wide(uint16_t p) {
  const auto expand = [](uint32_t v) { return static_cast<uint32_t>(std::lround(v * 255 / 31.0)); };
  return expand(p & 31) | (expand((p >> 5) & 31) << 8) | (expand((p >> 10) & 31) << 16) | ((p & 0x8000) ? 0xFF000000u : 0u);
}

} // namespace

int main() {
  std::mt19937 random(1);
  std::vector<uint16_t> vram(1024 * 512), packed(65536 + 64);
  std::vector<uint32_t> wide(65536 + 64);
  for (uint16_t& word : vram) word = static_cast<uint16_t>(random());

  constexpr GPUTextureMode kModes[] = {GPUTextureMode::Palette4Bit, GPUTextureMode::Palette8Bit, GPUTextureMode::Direct16Bit};
  constexpr const char* kNames[] = {"4 bit", "8 bit", "16 bit"};
  int failures = 0;
  for (int mode = 0; mode < 3; mode++) {
    int wrong = 0;
    double us[2] = {1e9, 1e9};
    for (int round = 0; round < 64; round++) {
      Cache::SourceKey key;
      key.mode = kModes[mode];
      key.page_x = static_cast<uint16_t>((round % 16) * 64);
      key.page_y = static_cast<uint16_t>((round / 16 % 2) * 256);
      key.palette_x = static_cast<uint16_t>((round % 4 == 3 ? 63 - random() % 16 : random() % 64) * 16);
      key.palette_y = static_cast<uint16_t>(random() % 512);
      std::fill(packed.begin(), packed.end(), uint16_t(0x1234));
      std::fill(wide.begin(), wide.end(), 0x12345678u);
      const auto a = std::chrono::steady_clock::now();
      Cache::DecodePage16(key, vram.data(), packed.data());
      const auto b = std::chrono::steady_clock::now();
      Cache::DecodePage(key, vram.data(), wide.data());
      const auto c = std::chrono::steady_clock::now();
      us[0] = std::min(us[0], std::chrono::duration<double, std::micro>(b - a).count());
      us[1] = std::min(us[1], std::chrono::duration<double, std::micro>(c - b).count());
      for (uint32_t i = 0; i < 65536; i++) {
        const uint16_t texel = Texel(vram, key, i & 255, i >> 8);
        wrong += (packed[i] != Packed(texel)) + (wide[i] != Wide(texel));
      }
      for (uint32_t i = 65536; i < 65536 + 64; i++) wrong += (packed[i] != 0x1234) + (wide[i] != 0x12345678u);
    }
    std::printf("%s %-6s wrong=%d  16-bit pixels %.1f us, 32-bit %.1f us a page\n", wrong ? "FAIL" : "PASS", kNames[mode], wrong,
                us[0], us[1]);
    failures += wrong != 0;
  }
  std::printf("%s: %d failures\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
