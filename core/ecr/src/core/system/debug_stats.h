#pragma once
#include "core/types.h"

// Counters for finding out what the core does, written to the log every few seconds. They exist in debug builds only: with
// NDEBUG the macros are empty and none of this is compiled. The threads that run the emulation and draw both count.
#ifndef NDEBUG

namespace DebugStats {
enum class Counter : uint32_t
{
  BlocksCompiled,
  BlocksToInterpreter,
  BlocksInvalidated,
  CodePagesInvalidated,
  CodePageWrites,
  RunaheadReplays,
  StateCodePagesKept,
  StateCodePagesChanged,
  IdleTicksSkipped,
  VRAMRenderPasses,
  VRAMRenderPassPercent,
  VRAMRenderPassesWithDepth,
  VRAMRenderPassesWithoutLoad,
  MaskDepthUpdates,
  OwnTexelCopies,
  VideoBlocksDecoded,
  Count
};

void Add(Counter counter, uint32_t amount = 1);
uint32_t* GetCounter(Counter counter); // for generated code
void EndFrame();
} // namespace DebugStats

#define DEBUG_COUNT(counter) DebugStats::Add(DebugStats::Counter::counter)
#define DEBUG_COUNT_ADD(counter, amount) DebugStats::Add(DebugStats::Counter::counter, amount)
#define DEBUG_STATS_END_FRAME() DebugStats::EndFrame()

#else

#define DEBUG_COUNT(counter) ((void)0)
#define DEBUG_COUNT_ADD(counter, amount) ((void)0)
#define DEBUG_STATS_END_FRAME() ((void)0)

#endif
