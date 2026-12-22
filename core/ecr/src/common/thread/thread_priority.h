// Best-effort current-thread priority adjustment.
//
// Used by the GPU backend shader-compile workers to lower their
// scheduling priority to "below normal" so the runloop / CPU
// emulation / audio threads stay responsive on CPU-contended
// systems. On a high-core-count machine with spare cycles the
// effect is barely observable: the worker still runs flat-out
// when nothing else competes for the core. On a 4-core or lower
// machine, the lowered worker yields to default-priority threads
// when they need a core, so the runloop keeps its frame budget.
//
// Failure is silent. Priority adjustment is best-effort - if the
// platform refuses (insufficient privileges, unsupported scheduler,
// etc.) the worker continues at default priority and the only cost
// is a small amount of contention on low-end hardware.
//
// It operates on the CALLING thread, so this helper
// must be invoked from inside the worker function itself (at the
// top of the entry-point routine), not from the spawner.
//
// setpriority(PRIO_PROCESS, 0, ...) actually operates per
// thread under NPTL despite the function name. This is a
// long-standing Linux/NPTL deviation from POSIX (documented in
// the setpriority(2) man page). We rely on that explicitly -
// using pthread_setschedparam with SCHED_OTHER on Linux is a
// no-op because SCHED_OTHER only accepts priority 0.

#pragma once

#include <sys/resource.h>
#include <sys/time.h>
#include <unistd.h>

namespace ThreadPriority {

// Lower the priority of the calling thread to "below normal".
//
// Returns true on success, false on failure. Failure is non-fatal;
// the caller should generally ignore the return value unless
// logging is desired. Either way the thread keeps running, just at
// whatever priority the platform gave it.
inline bool LowerCurrentThreadPriority()
{
  // setpriority(PRIO_PROCESS, 0, +5) on Linux/NPTL targets the
  // calling THREAD, not the whole process - this is documented and
  // relied upon by many applications. +5 nice is the conventional
  // offset for "background work that should yield to interactive
  // threads but still make forward progress".
  //
  // RLIMIT_NICE caps how high (numerically) we can go without
  // privileges; +5 is far below the default 20 ceiling and works
  // for every reasonable launching shell.
  return setpriority(PRIO_PROCESS, 0, 5) == 0;
}

} // namespace ThreadPriority
