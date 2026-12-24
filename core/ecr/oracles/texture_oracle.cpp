// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Texture oracle: compares the pages that the texture cache decodes (core/gpu/hw/gpu_hw_texture_cache.cpp) with plain code
// that takes one texel after the other: every mode, pages and palettes that wrap around VRAM, both formats. Then draws,
// writes and lookups at random, next to a model that knows of every word whether the GPU has drawn it: a page that the
// cache calls valid must have the texels of now, and none that were drawn. It doesn't need the core.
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
#include <memory>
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

// Returns the number of lookups that were wrong.
int CheckTracking(uint32_t seed, uint32_t steps, double* hit_rate) {
  std::mt19937 random(seed);
  const auto below = [&random](uint32_t n) { return static_cast<uint32_t>(random() % n); };
  std::vector<uint16_t> vram(1024 * 512);
  std::vector<uint8_t> drawn(1024 * 512);
  for (uint16_t& word : vram) word = static_cast<uint16_t>(random());

  struct Page { uint64_t texture = 0, palette = 0; };
  auto cache = std::make_unique<Cache>();
  std::vector<Page> pages(Cache::MAX_ENTRIES);
  std::vector<Cache::SourceKey> keys(24);
  for (Cache::SourceKey& key : keys) {
    constexpr GPUTextureMode kModes[] = {GPUTextureMode::Palette4Bit, GPUTextureMode::Palette8Bit, GPUTextureMode::Direct16Bit};
    key.mode = kModes[below(8) < 5 ? 0 : 1 + below(2)];
    key.page_x = static_cast<uint16_t>(below(16) * 64);
    key.page_y = static_cast<uint16_t>(below(2) * 256);
    key.palette_x = static_cast<uint16_t>(below(64) * 16);
    key.palette_y = static_cast<uint16_t>(below(512));
  }
  const auto each = [](uint32_t left, uint32_t top, uint32_t right, uint32_t bottom, const auto& body) {
    for (uint32_t y = top; y < bottom; y++)
      for (uint32_t x = left; x < right; x++) body((y & 511) * 1024 + (x & 1023));
  };
  const auto is_drawn = [&](const Cache::SourceKey& key) {
    const uint32_t width = key.mode == GPUTextureMode::Palette4Bit ? 64 : key.mode == GPUTextureMode::Palette8Bit ? 128 : 256;
    const uint32_t colors = key.mode == GPUTextureMode::Palette4Bit ? 16 : key.mode == GPUTextureMode::Palette8Bit ? 256 : 0;
    bool any = false;
    each(key.page_x, key.page_y, key.page_x + width, key.page_y + 256u, [&](uint32_t i) { any |= drawn[i] != 0; });
    each(key.palette_x, key.palette_y, key.palette_x + colors, key.palette_y + 1u, [&](uint32_t i) { any |= drawn[i] != 0; });
    return any;
  };

  int wrong = 0;
  uint32_t clean = 0, hits = 0;
  for (uint32_t step = 0; step < steps; step++) {
    const uint32_t frame = step / 200;
    const uint32_t kind = below(100);
    if (kind < 60) {
      // Mostly small ones in two frame buffers, some anywhere and any size.
      const bool anywhere = below(12) == 0;
      const uint32_t width = 1 + below(anywhere ? 200 : 40), height = 1 + below(anywhere ? 200 : 40);
      const uint32_t left = anywhere ? below(1024) : below(320), top = anywhere ? below(512) : below(240) + (frame & 1) * 256;
      cache->AddDrawnRectangle(left, top, left + width, top + height);
      each(left, top, left + width, top + height, [&](uint32_t i) { drawn[i] = 1; });
    } else if (kind < 70) {
      const bool whole = below(3) == 0;  // of what a page or a frame buffer has
      const uint32_t left = whole ? below(16) * 64 : below(1024), top = whole ? below(2) * 256 : below(512);
      const uint32_t width = whole ? 64 + below(5) * 64 : 1 + below(80), height = whole ? 256 : 1 + below(60);
      const bool known = below(8) != 0;
      each(left, top, left + width, top + height, [&](uint32_t i) {
        if (known) vram[i] = static_cast<uint16_t>(below(4) ? vram[i] : random());
        drawn[i] = known ? 0 : 1;
      });
      cache->AddWrittenRectangle(left, top, left + width, top + height, known);
    } else if (kind == 70 && below(20) == 0) {
      cache->Compact(frame);
    } else {
      const Cache::SourceKey& key = keys[below(static_cast<uint32_t>(keys.size()))];
      const Cache::LookupResult result = cache->Lookup(key, vram.data(), frame);
      const bool bad = is_drawn(key);
      clean += !bad;
      if (result.slot == Cache::NO_SLOT) continue;
      const Page now{Cache::HashPage(key, vram.data()), Cache::HashPalette(key, vram.data())};
      if (bad) {
        wrong++;
      } else if (result.valid) {
        hits++;
        wrong += pages[result.slot].texture != now.texture || pages[result.slot].palette != now.palette;
      } else if (result.needs_upload) {
        pages[result.slot] = now;
        cache->MarkDecoded(result.slot);
      }
    }
  }
  *hit_rate = clean ? 100.0 * hits / clean : 0.0;
  return wrong;
}

double DrawNanoseconds() {
  std::mt19937 random(7);
  std::vector<uint16_t> vram(1024 * 512);
  auto cache = std::make_unique<Cache>();
  for (uint32_t i = 0; i < 200; i++) {
    Cache::SourceKey key;
    key.mode = GPUTextureMode::Palette4Bit;
    key.page_x = static_cast<uint16_t>(320 + (i % 11) * 64);
    key.page_y = static_cast<uint16_t>((i & 1) * 256);
    key.palette_x = static_cast<uint16_t>((i % 60) * 16);
    key.palette_y = static_cast<uint16_t>(480 + i % 32);
    const auto result = cache->Lookup(key, vram.data(), 1);
    if (result.slot != Cache::NO_SLOT) cache->MarkDecoded(result.slot);
  }
  constexpr uint32_t kDraws = 400000;
  std::vector<uint32_t> at(4096);
  for (uint32_t& v : at) v = static_cast<uint32_t>(random());
  const auto start = std::chrono::steady_clock::now();
  for (uint32_t i = 0; i < kDraws; i++) {
    const uint32_t v = at[i % 4096], left = v % 300, top = (v >> 10) % 220;
    cache->AddDrawnRectangle(left, top, left + 1 + ((v >> 20) & 31), top + 1 + ((v >> 25) & 31));
  }
  return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / kDraws;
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
  for (uint32_t seed = 1; seed <= 6; seed++) {
    double hit_rate = 0;
    const int wrong = CheckTracking(seed, 60000, &hit_rate);
    failures += wrong != 0;
    std::printf("%s tracking %u: %d wrong lookups, %.1f%% of the clean ones without decoding\n", wrong ? "FAIL" : "PASS", seed,
                wrong, hit_rate);
  }
  std::printf("     a draw takes %.1f ns\n", DrawNanoseconds());
  std::printf("%s: %d failures\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
