# The profile of the core

`ecr.profdata` tells the compiler what the core does while games are played: which branches are taken, and which
functions are worth inlining. Release builds use it by themselves (see `CMakeLists.txt` of the core), debug builds don't.
On devices the core needs 2 to 7 % less time per frame with it.

A function that has changed since the profile was made is compiled as without one, so there is no need for a new profile
after every change. Make one after larger changes, or with a new version of the NDK, whose compiler may not read the old
one:

1. Configure the core with `-DECR_PROFILE_GENERATE=ON` and build it.
2. Play games with it on a device with `oracles/perf_bench`, each time with another `LLVM_PROFILE_FILE=<file>.profraw`.
   Take states from the middle of the game and a script of presses, not intros or menus.
   What isn't played counts as unimportant and gets slower. So take every renderer, a few games with PGXP and the
   interpreter, and one from the start of its disc.
3. `llvm-profdata merge -o ecr.profdata *.profraw` with the tool of the same NDK.
4. Compare the new core with the old one in games that were not among those.
