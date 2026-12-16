// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Android Dynamic Performance Framework (APerformanceHint) session for the
// emulated frame pipeline. Ported from EmuCoreX's runtime/android_adpf.cpp.
//
// Without input, Android's touch boost ends and some governors (MediaTek in
// particular) lower CPU clocks until the emulator misses its frame budget and
// FPS only recovers while the screen is touched. A hint session tells the
// scheduler which threads produce a frame and how long each frame took against
// its target, so clocks follow the actual workload instead of touch input.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace emucorer::adpf {

constexpr int64_t kMinTargetNs = 4'000'000;    // 250 Hz
constexpr int64_t kMaxTargetNs = 50'000'000;   // 20 Hz
constexpr int64_t kMinActualNs = 1'000'000;    // 1 ms
constexpr int64_t kMaxActualNs = 100'000'000;  // 100 ms
// A gap this long is a pause, surface loss or boot stall, not a frame.
constexpr int64_t kMaxFrameGapNs = 1'000'000'000;

/**
 * Session target for one PlayStation frame. [frameNs] is the frame period the
 * Kotlin frame loop paces to (from the core's 59.94/50 Hz rate or the manual
 * target); 0 or less means no session should run (frame limit off, paused).
 */
inline int64_t ClampTargetNs(int64_t frameNs) {
  if (frameNs <= 0) return 0;
  return std::clamp(frameNs, kMinTargetNs, kMaxTargetNs);
}

/**
 * Wall time between two completed frames, throttle wait included (like
 * EmuCoreX). retro_run() always emulates exactly one video frame, so no
 * normalization by emulated time is needed: a frame that keeps up reports the
 * target, a late frame reports more, and the scheduler raises clocks before the
 * guest slows down. Returns 0 when the sample is not a valid frame.
 */
inline int64_t FrameSampleNs(int64_t wallNs) {
  if (wallNs <= 0 || wallNs > kMaxFrameGapNs) return 0;
  return std::clamp(wallNs, kMinActualNs, kMaxActualNs);
}

/** Positive, sorted and unique thread ids. */
inline std::vector<int32_t> NormalizeThreads(const int32_t *tids, size_t count) {
  std::vector<int32_t> result;
  if (tids == nullptr) return result;
  for (size_t i = 0; i < count; ++i)
    if (tids[i] > 0) result.push_back(tids[i]);
  std::sort(result.begin(), result.end());
  result.erase(std::unique(result.begin(), result.end()), result.end());
  return result;
}

// Session control. All calls are no-ops when the API is unavailable (before
// Android 13, or a vendor build without hint support) and never throw.

/** Creates the session, or moves it to new threads / a new target. */
void UpdateSessionThreads(const int32_t *tids, size_t count, int64_t targetNs);
/** Non-blocking; drops the sample while the session is being changed. */
void ReportActualDuration(int64_t actualNs);
void Shutdown();
bool HasSession();

}  // namespace emucorer::adpf
