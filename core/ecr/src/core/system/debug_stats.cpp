#include "core/system/debug_stats.h"

#ifndef NDEBUG

#include "common/util/log.h"
#include <array>
#include <string>
Log_SetChannel(DebugStats);

namespace DebugStats {
static constexpr uint32_t FRAMES_PER_REPORT = 300;
static constexpr std::array<const char*, static_cast<size_t>(Counter::Count)> s_names = {
  {"blocks compiled", "blocks to interpreter", "blocks invalidated", "code pages invalidated", "slow writes to code pages", "run-ahead replays", "state code pages kept",
   "state code pages changed", "idle ticks skipped", "VRAM render passes", "percent of VRAM in them", "of them with depth", "of them loading nothing",
   "depth buffers made from mask bits", "copies for texels drawn just before", "video blocks decoded"}};

static std::array<uint32_t, static_cast<size_t>(Counter::Count)> s_counts = {};
static uint32_t s_frames = 0;

void Add(Counter counter, uint32_t amount)
{
  __atomic_fetch_add(&s_counts[static_cast<size_t>(counter)], amount, __ATOMIC_RELAXED);
}

uint32_t* GetCounter(Counter counter)
{
  return &s_counts[static_cast<size_t>(counter)];
}

void EndFrame()
{
  if (++s_frames < FRAMES_PER_REPORT)
    return;

  std::string text;
  for (size_t i = 0; i < s_counts.size(); i++)
  {
    if (s_counts[i] != 0)
      text += (text.empty() ? "" : ", ") + std::to_string(s_counts[i]) + " " + s_names[i];
  }
  if (!text.empty())
    Log_InfoPrintf("%u frames: %s", s_frames, text.c_str());

  s_counts = {};
  s_frames = 0;
}
} // namespace DebugStats

#endif
