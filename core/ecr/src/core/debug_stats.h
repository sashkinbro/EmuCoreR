#pragma once
#include "types.h"

// Counters for finding out what the core does, written to the log every few seconds. They exist in debug builds only: with
// NDEBUG the macros are empty and none of this is compiled. Used from the emulation thread.
#ifndef NDEBUG

namespace DebugStats {
enum class Counter : uint32_t
{
  BlocksCompiled,
  BlocksToInterpreter,
  CodePagesInvalidated,
  RunaheadReplays,
  StateCodePagesKept,
  StateCodePagesChanged,
  Count
};

void Add(Counter counter, uint32_t amount = 1);
void EndFrame();
} // namespace DebugStats

#define DEBUG_COUNT(counter) DebugStats::Add(DebugStats::Counter::counter)
#define DEBUG_STATS_END_FRAME() DebugStats::EndFrame()

#else

#define DEBUG_COUNT(counter) ((void)0)
#define DEBUG_STATS_END_FRAME() ((void)0)

#endif
