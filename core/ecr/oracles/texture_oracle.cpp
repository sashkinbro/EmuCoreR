// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Texture oracle: compares the pages that the texture cache decodes (core/gpu/hw/gpu_hw_texture_cache.cpp) with plain code
// that takes one texel after the other: every mode, pages and palettes that wrap around VRAM. Then draws,
// writes and lookups at random, next to a model that knows of every word whether the GPU has drawn it: a page that the
// cache calls valid must have the texels of now, and none that were drawn; and one that is looked up again only after
// GetNumChanges() has changed must be the same as with a lookup each time. Then the layers that the pages get
// (gpu_hw_texture_layers.h): none is given twice, or before the GPU is done with it. It doesn't need the core.
//
// Build:  clang++ --target=aarch64-none-linux-android26 -std=c++17 -O2 -Wall -Wextra -static-libstdc++ -ffunction-sections -Wl,--gc-sections
//         -Icore/ecr/oracles/stubs -Icore/ecr/src -Icore/ecr/dep/xxhash/include core/ecr/oracles/texture_oracle.cpp
//         core/ecr/src/core/gpu/hw/gpu_hw_texture_cache.cpp core/ecr/src/common/io/state_wrapper.cpp
//         -x c++ core/ecr/dep/xxhash/src/xxhash.c -o texture_oracle
#include "core/gpu/hw/gpu_hw_texture_cache.h"
#include "core/gpu/hw/gpu_hw_texture_layers.h"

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

uint32_t Wide(uint16_t p) {
  const auto expand = [](uint32_t v) { return static_cast<uint32_t>(std::lround(v * 255 / 31.0)); };
  return expand(p & 31) | (expand((p >> 5) & 31) << 8) | (expand((p >> 10) & 31) << 16) | ((p & 0x8000) ? 0xFF000000u : 0u);
}

// Returns the number of lookups that were wrong.
int CheckTracking(uint32_t seed, uint32_t steps, double* hit_rate, uint32_t* remembered) {
  std::mt19937 random(seed);
  const auto below = [&random](uint32_t n) { return static_cast<uint32_t>(random() % n); };
  std::vector<uint16_t> vram(1024 * 512);
  std::vector<uint8_t> drawn(1024 * 512);
  for (uint16_t& word : vram) word = static_cast<uint16_t>(random());

  struct Page { uint64_t texture = 0, palette = 0; };
  // What a renderer remembers of its last lookup of each.
  struct Memory { uint32_t changes = 0; bool found = false, was_drawn = false; Page page; };
  auto cache = std::make_unique<Cache>();
  std::vector<Page> pages(Cache::MAX_ENTRIES);
  std::vector<Cache::SourceKey> keys(24);
  std::vector<Memory> memories(keys.size());
  uint32_t recent[4] = {};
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
  *remembered = 0;
  for (uint32_t step = 0; step < steps; step++) {
    const uint32_t frame = step / 200;
    const uint32_t kind = below(100);
    if (step % 200 == 0) cache->Compact(frame);
    if (kind < 60) {
      // Mostly small ones in two frame buffers, some anywhere and any size.
      const bool anywhere = below(12) == 0;
      const uint32_t width = 1 + below(anywhere ? 200 : 40), height = 1 + below(anywhere ? 200 : 40);
      const uint32_t left = anywhere ? below(1024) : below(320), top = anywhere ? below(512) : below(240) + (frame & 1) * 256;
      // Left out as in the renderer when it would change nothing.
      if (!cache->IsDrawnRectangle(left, top, left + width, top + height))
        cache->AddDrawnRectangle(left, top, left + width, top + height);
      each(left, top, left + width, top + height, [&](uint32_t i) { drawn[i] = 1; });
    } else if (kind < 64) {
      // The GPU puts palettes above and below others that it leaves alone, some of them where one is in use.
      const Cache::SourceKey& key = keys[below(static_cast<uint32_t>(keys.size()))];
      const uint32_t left = key.palette_x, top = (key.palette_y + (below(4) ? below(24) + 500 : 0)) & 511;
      cache->AddDrawnRectangle(left, top, left + 16, top + 1);
      each(left, top, left + 16, top + 1, [&](uint32_t i) { drawn[i] = 1; });
    } else if (kind < 74) {
      const bool whole = below(3) == 0;  // of what a page or a frame buffer has
      const uint32_t left = whole ? below(16) * 64 : below(1024), top = whole ? below(2) * 256 : below(512);
      const uint32_t width = whole ? 64 + below(5) * 64 : 1 + below(80), height = whole ? 256 : 1 + below(60);
      const bool known = below(8) != 0;
      each(left, top, left + width, top + height, [&](uint32_t i) {
        if (known) vram[i] = static_cast<uint16_t>(below(4) ? vram[i] : random());
        drawn[i] = known ? 0 : 1;
      });
      cache->AddWrittenRectangle(left, top, left + width, top + height, known);
    } else {
      const uint32_t which = below(2) ? recent[below(4)] : below(static_cast<uint32_t>(keys.size()));
      const Cache::SourceKey& key = keys[which];
      Memory& memory = memories[which];
      recent[step % 4] = which;
      if (memory.changes == cache->GetNumChanges()) {
        if (memory.found) {
          wrong += is_drawn(key) || memory.page.texture != Cache::HashPage(key, vram.data()) ||
                   memory.page.palette != Cache::HashPalette(key, vram.data());
          ++*remembered;
        } else {
          wrong += memory.was_drawn && !is_drawn(key);  // it could be used by now
        }
        continue;
      }
      const Cache::LookupResult result = cache->Lookup(key, vram.data(), frame);
      const bool bad = is_drawn(key);
      clean += !bad;
      memory = {cache->GetNumChanges(), false, bad, {}};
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
      memory.found = !bad && (result.valid || result.needs_upload);
      memory.page = now;
    }
  }
  *hit_rate = clean ? 100.0 * hits / clean : 0.0;
  return wrong;
}

// Draws around a palette in use make the tracker count it as drawn. When something is drawn over it after that, the
// renderer must not go on with what it remembers. Returns the number of times it would.
int CheckGrowth() {
  int wrong = 0;
  const std::vector<uint16_t> vram(1024 * 512, 0x1234);
  for (uint32_t round = 0; round < 64; round++) {
    const bool many = (round & 1) != 0;  // more rectangles than the tracker keeps apart
    Cache::SourceKey key;
    key.mode = GPUTextureMode::Palette4Bit;
    key.page_x = 0;
    key.page_y = 0;
    key.palette_x = static_cast<uint16_t>(512 + (round / 4 % 8) * 64);
    key.palette_y = static_cast<uint16_t>(80 + round * 5);
    if ((key.palette_y & 255) < 60 || (key.palette_y & 255) > 190) key.palette_y = static_cast<uint16_t>((key.palette_y & 256) + 100);
    const uint32_t x = key.palette_x, y = key.palette_y;
    auto cache = std::make_unique<Cache>();
    cache->Compact(1);
    const Cache::LookupResult first = cache->Lookup(key, vram.data(), 1);
    if (first.slot == Cache::NO_SLOT) { wrong++; continue; }
    cache->MarkDecoded(first.slot);
    uint32_t changes = cache->GetNumChanges();
    const auto draw = [&](uint32_t left, uint32_t top, uint32_t right, uint32_t bottom) {
      cache->AddDrawnRectangle(left, top, right, bottom);
      // The palette is still as it was, so a page that is found again may be used.
      if (cache->GetNumChanges() == changes) return;
      if (cache->Lookup(key, vram.data(), 1).slot != Cache::NO_SLOT) changes = cache->GetNumChanges();
      else changes = ~0u;
    };
    if (many) {
      for (uint32_t i = 0; i < 24; i++) draw(x + 20 + (i & 1) * 8, y - 48 + i * 4, x + 22 + (i & 1) * 8, y - 47 + i * 4);
      draw(x, y - 50, x + 4, y - 49);
    } else {
      draw(x + 16, y - 4, x + 24, y + 4);
      draw(x, y - 4, x + 20, y - 2);
    }
    cache->AddDrawnRectangle(x, y, x + 16, y + 1);
    wrong += cache->GetNumChanges() == changes;
  }
  return wrong;
}

// What is said to be drawn already has to be that: no pixel of it can be read from a decoded palette. And what was drawn a
// moment ago as the first thing in its pages has to be known. Returns the number of things that were wrong.
int CheckDrawnRectangles(uint32_t* known) {
  std::mt19937 random(77);
  const auto below = [&random](uint32_t n) { return static_cast<uint32_t>(random() % n); };
  const std::vector<uint16_t> vram(1024 * 512);
  int wrong = 0;
  *known = 0;
  for (uint32_t round = 0; round < 1500; round++) {
    auto cache = std::make_unique<Cache>();
    cache->Compact(1);
    // The page of the last corner has the texture and is not drawn to.
    const uint32_t row = below(2), columns = row ? 15 * 64 : 1024, around_x = below(columns - 150), around_y = row * 256 + below(140);
    for (uint32_t i = 0; i < 12; i++) {
      const uint32_t left = around_x + below(120), top = around_y + below(80);
      const uint32_t right = std::min(left + 1 + below(i < 3 ? 110 : 40), columns), bottom = std::min(top + 1 + below(i < 3 ? 70 : 24), row * 256 + 256);
      if (cache->IsDrawnRectangle(left, top, right, bottom)) {
        ++*known;
        const uint32_t xs[] = {left, right - 1, left + below(right - left)}, ys[] = {top, bottom - 1, top + below(bottom - top)};
        for (const uint32_t x : xs) {
          for (const uint32_t y : ys) {
            Cache::SourceKey key;
            key.mode = GPUTextureMode::Palette4Bit;
            key.page_x = 15 * 64;
            key.page_y = 256;
            key.palette_x = static_cast<uint16_t>(x & ~15u);
            key.palette_y = static_cast<uint16_t>(y);
            wrong += cache->Lookup(key, vram.data(), 1).slot != Cache::NO_SLOT;
          }
        }
      } else {
        cache->AddDrawnRectangle(left, top, right, bottom);
        wrong += i == 0 && !cache->IsDrawnRectangle(left, top, right, bottom);
      }
    }
  }
  return wrong;
}

// Pages that come and go, with a GPU that is some frames behind. Returns the number of things that were wrong.
int CheckLayers(uint32_t seed, uint32_t frames, uint32_t* most_arrays, uint32_t* largest_array) {
  using Layers = GPUTexturePageLayers;
  std::mt19937 random(seed);
  const auto below = [&random](uint32_t n) { return static_cast<uint32_t>(random() % n); };
  constexpr uint32_t kLayers = 16;
  struct State { bool used = false; uint64_t last_fence = 0; };
  Layers layers(kLayers);
  std::vector<std::vector<State>> states;
  std::vector<uint64_t> last_use;
  std::vector<Layers::Page> held;
  int wrong = 0;
  uint32_t removed = 0;
  *most_arrays = 0;
  *largest_array = 0;
  for (uint64_t frame = 1; frame <= frames; frame++) {
    const uint64_t completed = frame - std::min<uint64_t>(frame, 1 + below(3));
    const bool quiet = frame / 2000 % 2 != 0;
    const uint32_t wanted = quiet ? 3 : 10 + below(kLayers * (Layers::MAX_ARRAYS + 1));
    for (uint32_t i = 0; i < 12; i++) {
      if (held.size() > wanted || (!held.empty() && below(4) == 0)) {
        const uint32_t which = below(static_cast<uint32_t>(held.size()));
        const Layers::Page page = held[which];
        held.erase(held.begin() + which);
        states[page.array][page.layer] = {false, frame};
        last_use[page.array] = frame;
        layers.Release(page, frame, frame);
      } else {
        Layers::Page page = layers.Take(completed);
        if (!page.IsValid()) {
          for (const auto& array : states)
            for (const State& state : array) wrong += !state.used && state.last_fence <= completed;
          // The backend can fail to make a larger array, always or at times. There is another one then.
          const uint32_t grown = layers.GetGrownArrayLayers();
          wrong += grown != 0 && (states.size() != 1 || grown != states[0].size() * 2 || grown > Layers::MAX_GROWN_LAYERS);
          if (grown != 0 && (seed % 3 == 1 || (seed % 3 == 2 && below(3) != 0))) {
            for (State& state : states[0]) if (!state.used) state.last_fence = 0; // nothing has read it in the new one
            states[0].resize(grown);
            layers.GrowArray(grown);
            *largest_array = std::max(*largest_array, grown);
          } else {
            if (!layers.CanAddArray()) continue;
            layers.AddArray(frame);
            states.emplace_back(kLayers);
            last_use.push_back(frame);
          }
          size_t total = 0;
          for (const auto& array : states) total += array.size();
          wrong += total != layers.GetNumLayers() || total > kLayers * Layers::MAX_ARRAYS;
          page = layers.Take(completed);
        }
        if (page.array >= states.size() || page.layer >= states[page.array].size()) { wrong++; continue; }
        State& state = states[page.array][page.layer];
        wrong += state.used || state.last_fence > completed;
        state.used = true;
        held.push_back(page);
      }
    }
    *most_arrays = std::max(*most_arrays, layers.GetNumArrays());
    bool unused = !states.empty() && last_use.back() + Layers::UNUSED_ARRAY_FRAMES <= frame;
    if (unused) for (const State& state : states.back()) unused &= !state.used && state.last_fence <= completed;
    wrong += layers.IsLastArrayUnused(completed, frame) != unused;
    if (unused) {
      layers.RemoveLastArray();
      states.pop_back();
      last_use.pop_back();
      removed++;
    }
  }
  // An array in which a page is used for a long time, and nothing else happens, has to stay.
  Layers still(kLayers);
  still.AddArray(1);
  const Layers::Page used = still.Take(1), other = still.Take(1);
  still.Release(other, 2, 2);
  wrong += still.IsLastArrayUnused(5000, 5000);
  still.Release(used, 5000, 5000);
  wrong += !still.IsLastArrayUnused(5000, 5000 + Layers::UNUSED_ARRAY_FRAMES);
  // Also when it has grown.
  still.GrowArray(2 * kLayers);
  const Layers::Page used_in_grown = still.Take(1);
  wrong += still.IsLastArrayUnused(9000, 9000);
  still.Release(used_in_grown, 9000, 9000);
  wrong += !still.IsLastArrayUnused(9000, 9000 + Layers::UNUSED_ARRAY_FRAMES);
  return wrong + (removed == 0) + (seed % 3 == 0 && *most_arrays != Layers::MAX_ARRAYS) +
         (seed % 3 == 1 && (*largest_array != 4 * kLayers || *most_arrays != 3));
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
    if (!cache->IsDrawnRectangle(left, top, left + 1 + ((v >> 20) & 31), top + 1 + ((v >> 25) & 31)))
      cache->AddDrawnRectangle(left, top, left + 1 + ((v >> 20) & 31), top + 1 + ((v >> 25) & 31));
  }
  return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / kDraws;
}

} // namespace

int main() {
  std::mt19937 random(1);
  std::vector<uint16_t> vram(1024 * 512);
  std::vector<uint32_t> wide(65536 + 64);
  for (uint16_t& word : vram) word = static_cast<uint16_t>(random());

  constexpr GPUTextureMode kModes[] = {GPUTextureMode::Palette4Bit, GPUTextureMode::Palette8Bit, GPUTextureMode::Direct16Bit};
  constexpr const char* kNames[] = {"4 bit", "8 bit", "16 bit"};
  int failures = 0;
  for (int mode = 0; mode < 3; mode++) {
    int wrong = 0;
    double us = 1e9;
    for (int round = 0; round < 64; round++) {
      Cache::SourceKey key;
      key.mode = kModes[mode];
      key.page_x = static_cast<uint16_t>((round % 16) * 64);
      key.page_y = static_cast<uint16_t>((round / 16 % 2) * 256);
      key.palette_x = static_cast<uint16_t>((round % 4 == 3 ? 63 - random() % 16 : random() % 64) * 16);
      key.palette_y = static_cast<uint16_t>(random() % 512);
      std::fill(wide.begin(), wide.end(), 0x12345678u);
      const auto b = std::chrono::steady_clock::now();
      Cache::DecodePage(key, vram.data(), wide.data());
      const auto c = std::chrono::steady_clock::now();
      us = std::min(us, std::chrono::duration<double, std::micro>(c - b).count());
      for (uint32_t i = 0; i < 65536; i++) {
        wrong += wide[i] != Wide(Texel(vram, key, i & 255, i >> 8));
      }
      for (uint32_t i = 65536; i < 65536 + 64; i++) wrong += wide[i] != 0x12345678u;
    }
    std::printf("%s %-6s wrong=%d  %.1f us a page\n", wrong ? "FAIL" : "PASS", kNames[mode], wrong,
                us);
    failures += wrong != 0;
  }
  for (uint32_t seed = 1; seed <= 6; seed++) {
    double hit_rate = 0;
    uint32_t remembered = 0;
    const int wrong = CheckTracking(seed, 60000, &hit_rate, &remembered);
    const bool failed = wrong != 0 || remembered < 100;
    failures += failed;
    std::printf("%s tracking %u: %d wrong lookups, %.1f%% of the clean ones without decoding, %u remembered\n",
                failed ? "FAIL" : "PASS", seed, wrong, hit_rate, remembered);
  }
  {
    const int wrong = CheckGrowth();
    failures += wrong != 0;
    std::printf("%s palettes between draws: %d wrong\n", wrong ? "FAIL" : "PASS", wrong);
  }
  {
    uint32_t known = 0;
    const int wrong = CheckDrawnRectangles(&known);
    failures += wrong != 0 || known < 1000;
    std::printf("%s drawn before: %d wrong, %u known\n", (wrong || known < 1000) ? "FAIL" : "PASS", wrong, known);
  }
  for (uint32_t seed = 1; seed <= 4; seed++) {
    uint32_t most_arrays = 0, largest_array = 0;
    const int wrong = CheckLayers(seed, 20000, &most_arrays, &largest_array);
    failures += wrong != 0;
    std::printf("%s layers %u: %d wrong, up to %u arrays, or one of %u layers\n", wrong ? "FAIL" : "PASS", seed, wrong,
                most_arrays, largest_array);
  }
  std::printf("     a draw takes %.1f ns\n", DrawNanoseconds());
  std::printf("%s: %d failures\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
