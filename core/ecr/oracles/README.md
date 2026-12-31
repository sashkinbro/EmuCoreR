# EmuCoreR ECR CPU, GPU, PGXP Oracles & Headless Performance Suite

Standalone native ARM64 accuracy oracles and performance benchmarks for verifying **ECR (`libecr`)** correctness and speed across real Android hardware. All binaries dynamically load `libecr_android.so` via `libecr` / `ECR` and execute directly on `arm64-v8a` devices over ADB.

## CPU Oracle (`cpu_oracle.cpp`)

Compares **CachedInterpreter** and **Recompiler** variants (`Safe` / `LUT` / `MMap` / `ICache` / `PGXP_M` / `PGXP_C`) against golden **Interpreter** (and `CachedInterpreter` for non-ICache `CodeCache` SMC):

1. `alu_shifts_overflow` — ALU, negative immediates, constant/variable shifts (`0/1/15/31/32/37`), overflow traps.
2. `mul_div_edges` — `MULT`/`MULTU`/`DIV`/`DIVU`/`MTHI`/`MTLO`, divide-by-zero, `INT_MIN / -1`, cross-block operands.
3. `unaligned_mem_scratchpad` — KUSEG/KSEG0/KSEG1/2 MiB RAM mirrors, Scratchpad aliasing, `LB`/`LBU`/`LH`/`LHU`, `LWL`/`LWR`/`SWL`/`SWR`.
4. `load_delay_hazards` — Load-delay slot reads, cancellation, back-to-back loads, branch-delay load boundaries, `MFC2`.
5. `branches_delay_slots` — All 12 branch/jump opcodes, `BLTZAL`/`BGEZAL` link writes, `JALR rX, rX`, delay-slot exceptions, 1000-iter loop linking.
6. `cop0_exceptions_traps` — `SYSCALL`, `BREAK`, `RI`, `CpU` (COP2 disabled), software interrupts, `RFE`.
7. `mem_align_exceptions` — `AdEL`/`AdES` unaligned load/store traps (`MemoryExceptions=true`).
8. `smc_jit_invalidation` — Flushed I-cache SMC loop across all modes vs Interpreter.
9. `smc_codecache_invalid` — Un-flushed 20x SMC loop stressing CodeCache MMap write-faults vs CachedInterpreter.
10. `cop2_gte_full` — All 22 GTE opcodes (`RTPS`, `RTPT`, `NCLIP`, `AVSZ3`, `AVSZ4`, `MVMVA`, `OP`, `SQR`, `DPCS`, `INTPL`, `NCDS`, `CDP`, `NCDT`, `NCCS`, `CC`, `NCS`, `NCT`, `DCPL`, `DPCT`, `GPF`, `GPL`, `NCCT`), `LWC2`/`SWC2`, `SXYP`, `IRGB`/`ORGB`, `LZCS`/`LZCR`, `FLAG`, and full 64-reg dump.
11. `timers_irq_controller` — Timer 2 + `I_STAT`/`I_MASK` acknowledge.
12. `dma_otc_and_gpu` — DMA6 OTC reverse table + DMA2 linked-list GPU packet.
13. `spu_ram_and_voices` — SPU manual FIFO RAM transfer + voice key-on + status readback.
14. `mdec_decode` — MDEC quant/scale tables + 24-bit macroblock decode FIFO hash.
15. `fastmem_mixed_io_stress` — Hot dynamic loop alternating RAM / Scratchpad / BIOS / MMIO pointers.
16. `ram_page_reads` — Every 4 KiB page of RAM by constant and by register, in every segment and mirror (16K-page builds).
17. `cache_isolated_access` — Loads and stores in blocks that cannot know the data cache is isolated.
18. `fuzz_N` — Random programs (ALU, `MULT`/`DIV`, all load/store sizes, GTE, branches) with pointers rotating between RAM, mirrors, scratchpad, BIOS and I/O. The system-clock timer is logged after every block, so a difference of one cycle fails; the BIOS read delay changes between passes. `fuzz_irq_N` adds timer interrupts, some of them on a GTE command (the test fails if none is). `--fuzz <seed>:<count>` runs others, `--fuzz-kinds <mask>` narrows a failure down to an instruction group.
19. `spu_irq_N` — Voices with random blocks, loops and pitches while the RAM interrupt moves between the blocks and the capture buffers. The reference looks for the interrupt after every frame of the SPU (`ecr_SPU_IRQEveryFrame`), the others predict it, and the log has the time of each.
20. Real BIOS (`--bios`) & Real Game (`--game`) lockstep — Full 2 MiB RAM + final framebuffer FNV-1a verification.

Every recompiler mode also runs as `*_RW`, with `FastmemRewrite` on. `--shard <i>/<n>` splits the targets between parallel processes, `--only <text>` runs the tests with that text in their name, and `--skip-mode <text>` leaves out the modes with that text in theirs. With `LIBC_DEBUG_MALLOC_OPTIONS=fill_on_free` in the environment, code that still reads a deleted block shows itself; `smc_own_loop` is made for this. A failure prints the first frame and the RAM words that differ.

## Save-State Oracle (`state_oracle.cpp`)

Save → load → save must give the same bytes and replay the same frames; states cut short must be refused; states with random bytes changed must either be refused, leaving the running machine as it was, or run without a crash or a hang. Works on a synthetic BIOS or on `--bios` / `--game`.

Beyond the result of each program, the CPU and state oracles check:

- **PGXP values.** Every PGXP mode has its precise values (registers, GTE, RAM, scratchpad) compared with an interpreter in the same PGXP mode. They are read from an uncompressed save state.
- **Every game frame.** `--game` compares the RAM after each frame, not only the last one. PGXP modes have a PGXP reference, because culling with precise values changes what a game reads from the GTE.
- **Waiting loops.** `idle_wait_loops` logs the clock around loops the recompiler skips, and around loops that only look like them.
- **Code beside data.** `code_beside_data` rewrites functions that share pages with data by the CPU, by DMA and through a mirror of RAM, and runs them again.
- **Clean start.** `state_clean_start`: a reset, or loading a game again, gives the same state as the first start.
- **Run-ahead.** `state_runahead`: two frames of run-ahead show what a plain run shows two frames later.

A new check has to fail on a core that is broken on purpose before it counts.

## System Oracle (`system_oracle.cpp`)

What a player could lose or never see working. Each test runs in a child process with a folder of its own. The
tests that are about a fix have been seen to fail with the core from before it.

- **Memory cards.** Writes reach the file: also after a state is loaded, after the storage was full, and with run-ahead. A file that can't be read is kept.
- **Controllers.** The mode a game has set and the analog lock come back with a state, and the ports of a multitap.
- **Disc drive.** `drive_delivery`: which sectors reach the CPU with the sound decoder and its filter on and off, and the level that is reported while a track plays.
- **Disc images.** The same disc as BIN, ISO, CUE, PBP, ECM, M3U and PPF gives the same sectors, and damaged images are refused without a crash.
- **Sound.** `spu_mixing_1` to `spu_mixing_3` play random voices with noise, pitch from other voices, sweeps, reverb and changes on the way, once frame by frame and once in batches. The sound and the state have to be the same. `spu_envelopes` reads the level of voices and volumes while it changes and compares it with a model written from the documentation of the console, `spu_noise` counts the levels of the noise at several rates.
- **The rest.** Cheats with conditions, PSF files, a stopped transfer to SPU RAM, the timers with the lines and blanks of the picture, DMA, the status of the video decoder, and bytes on the controller ports that nobody answers.

`run_system_oracle.ps1 -Serial <device>` runs all of it, `-Test <name>` one test, and `--list` prints the names.

## GPU & PGXP Oracle (`gpu_oracle.cpp`)

Compares **SoftwareThreaded**, **HardwareOpenGL** (EGL ES 3.0), and **HardwareVulkan** (headless Vulkan 1.0 + staging readback) against **Software Single-Thread** across its scenes, plus PGXP 3D perspective/depth tests and `--dump-dir` PNG export.

Scenes for what the hardware renderers keep a copy of: `masked_uploads`, `vram_reads`, `vram_read_masked_page`,
`render_to_texture_chain`, `texture_from_waiting_draws`, `texture_drawn_again`, `texture_rewritten_in_frame`. Each has
been seen to fail with a core that skips the step it is about. Errors from the core's log and from GL fail the run, and
so does a scene that draws nothing. A picture that the core reads back may come from its copy of VRAM, so a scene about
what is in the GPU's VRAM has to draw that on the screen.

`texture_pack_uploads` (and `_2x`) writes a texture pack of its own, with pictures as large as the upload and larger.
`texture_pack_pages` has pictures for texture pages, named after a part of a page or after an upload, that are read from the
disk while the game goes on. `texture_pack_pages_state` turns the pack off and on, loads a state from before that, and then
makes the renderer lose its textures.

Scenes with `_msaa` have four samples in a pixel. Their edges are between pixels, so the picture has to stay the same.

`--scene <name>` runs one scene, `--no-gl` / `--no-vulkan` leave a renderer out, `--set <key>=<value>` gives the core an
option. `pic=` is a hash of the picture: two builds that draw the same have the same one.

With `--bios <file> --game <cue>` it plays a game, pressing buttons by itself, and compares every `--every`-th of
`--frames` frames with the software renderer, then the frames after a state is loaded with those before. With `--dump-dir` the pictures that differ are saved.

## Audio Oracle (`audio_oracle.cpp`)

Checks the sample queue and the resampler of the app (`app/src/main/cpp/audio_queue.h`): the order of the samples with both sides running at once, the delay without a frame limit, clicks at every gap and skip, and the pitch, level and noise of a sine at each output rate. Needs no core and no game.

## Software Frame Oracle (`software_frame_oracle.cpp`)

Checks how the app scales a frame of the software renderer into the window (`app/src/main/cpp/software_frame.h`) against a simple reference that looks up every pixel: 15, 16 and 32-bit frames of different sizes, windows with a stride, a shifted picture, black borders and screen effects, all with one scaler, so that nothing left from the frame before can be used. It also prints the time of a frame at the size of a phone's screen. The program needs neither the core nor a BIOS.

## Present Geometry Oracle (`present_geometry_oracle.cpp`)

The app can show the texture that the core displays as it is, without a frame made from it first. This checks where the picture goes then (`app/src/main/cpp/present_geometry.h`): each pixel of the window has to look at the same place as with a frame in between, for 20,000 random views, borders and crops. Needs no core, no game and no Vulkan; the build command is at the top of the file. The other half, what the core hands over, is checked by the GPU oracle with `--display-texture`, which takes the texture like the app does and compares every scene.

## Video Decoder Oracle (`mdec_oracle.cpp`)

Compares the vector arithmetic of the MDEC (`core/cdrom/mdec_math.h`) with plain scalar code, for both decoders (the old routines are used while a texture pack is on): every Y, Cb and Cr, and a million blocks for the transform, also with the largest values. It needs neither the core nor a game; the build command is at the top of the file. Only a real ARM device gives a meaningful time for it.

To see that the videos of a game decode to the same pictures in two builds, run `gpu_oracle` with `--no-input`: with buttons pressed most games skip them.

## Disc Reader Oracle (`cdrom_reader_oracle.cpp`)

Checks the thread that reads the disc ahead of the game (`core/cdrom/cdrom_async_reader.cpp`) on a made-up disc that is slow at random and at times fails: the sector that comes back is the one asked for last, a failed sector is read again, and a request for the position doesn't wait for everything that is read ahead. It needs neither the core nor a game.

## GTE Oracle (`gte_oracle.cpp`)

Runs all 22 commands of the GTE 200,000 times each, with random and extreme registers and every bit of the command, and compares all 64 registers with a slow model of its own. The CPU oracle can't do this: there the interpreter and the recompiler share the GTE, and would share its mistakes. With PGXP the registers have to stay the same, the precise vertices of `RTPS` and `RTPT` must match a plain calculation to the last bit, without and with the preserved fractions, and what PGXP knows of the other registers has to move on with the FIFOs or be forgotten. It also prints the time of the common commands, without and with PGXP, which means something only on a real ARM device. It needs neither the core nor a game; the program includes `gte.cpp`, so an older version of that can be built in its place.

What the recompiler does without calling the GTE (`NCLIP`, `AVSZ3`, `AVSZ4` and reading `IRGB`) is checked by `cop2_short_commands` in the CPU oracle.

## Texture Oracle (`texture_oracle.cpp`)

Compares the pages that the texture cache decodes with plain code that takes one texel after the other: every mode, pages
and palettes that wrap around VRAM, both pixel formats. It prints the time for a page too. It doesn't need the core; the
build line is at the top of the file.

## XA Oracle (`xa_oracle.cpp`)

Compares the resampling of XA audio with vectors (`core/cdrom/xa_math.h`) with the plain loop over the ring of samples, for every position and phase and with the largest values. `CDXA::DecodeADPCMSector` is compared with a model written from the documentation, with random sectors of every format. It needs neither the core nor a game.

## GPU Queue Oracle (`gpu_queue_oracle.cpp`)

Checks the queue between the emulation and the thread of the software renderer (`core/gpu/gpu_backend.cpp`) with commands of all sizes and a reader that stalls until the queue is full: every command arrives once, in order and with its data. It needs neither the core nor a game.

## Achievements Oracle (`achievements_oracle.c`)

Runs the achievement library (`third_party/rcheevos`) with a server of its own and takes the connection away at the moment of an unlock: the unlock has to get through later, while the game is paused and also after it was closed, and unloading a game whose mastery was not shown yet must not crash. It needs neither the core nor an account; build it with the C files of `src`, `src/rcheevos` and `src/rapi` and with `src/rhash/md5.c`.

## Archive Oracle (`archive_disc_oracle.cpp`)

Reads a disc out of a ZIP, 7z or RAR (`app/src/main/cpp/archive_disc.cpp`) from two places in turns and at random, compares every byte with the disc image next to it and prints the slowest read. It needs libarchive and liblzma from a build of the app.

## Headless Performance Benchmark (`perf_bench.cpp`)

Benchmarks synthetic CPU ALU/Mem, GTE 3D PGXP, real PS1 BIOS boot, and real PS1 games across Interpreter/Cached/JIT and Software/OpenGL/Vulkan (`1x` and `2x`).

- `--in-flight <N>`: how many frames the GPU may be behind. The default is 1, as in the app; with 0 every frame waits for the GPU. The tables below were measured with a full wait for Vulkan only, which made it look slower than it is.
- `--show-every <N>`: only every Nth frame is shown, as in the app when it runs faster than the screen. The `CPU` line tells how much of a frame the thread worked and how much it waited.
- `--present <W>x<H>`: also draws each hardware frame into an image of the screen's size.
- `--set <key>=<value>`: a core option, for example `--set ecr_GPU_ResolutionScale=4`.
- `--only <text>`: only configurations with this in their name. `--games-only`, `--warmup <N>`, `--state` (time of saving and loading a state).
- `--stuck-after <seconds>`: when no frame ends for that long, 30 by default, the stacks of all threads are printed and the program ends with 99; 0 switches this off. `llvm-symbolizer` turns the addresses in the core into lines. With Vulkan it also says whether the GPU still finishes something new.

To compare two cores, run them in turns, throw the first runs away and compare medians: a phone raises its clocks at first, which makes differences of 30% between equal runs.

## Usage

```powershell
# Oracles (CPU + BIOS + Game lockstep + GPU GL/Vulkan/PGXP + PNG dumps)
powershell -ExecutionPolicy Bypass -File core\ecr\oracles\run_all_oracles.ps1 `
    -Serial HA28QVYS -BiosPath /sdcard/Download/PS1Bios/scph101.bin

# Headless performance benchmark
powershell -ExecutionPolicy Bypass -File core\ecr\oracles\run_perf_bench.ps1 -Serial HA28QVYS
```

## Hardware Benchmark Results

All 109 CPU oracle checks and 60 GPU/PGXP oracle checks pass with `0 failures` on both devices below.

### 1. Lenovo Xiaoxin Pad Pro GT (`TB710FU`) — Qualcomm Snapdragon 8 Gen 3 / Adreno 750

| Workload / Game | Mode & Renderer | Baseline (FPS) | Pre-LTO Optimized (FPS) | Final with ThinLTO (FPS) | Total Gain |
| :--- | :--- | :---: | :---: | :---: | :---: |
| **Synthetic GTE 3D + PGXP** | `JIT_MMap_SW` | 1832.4 | 2002.6 | **2070.5** | **+13.0%** |
| **Synthetic GTE 3D + PGXP** | `JIT_PGXP_Mem_SW` | 1830.6 | 2003.3 | **2107.1** | **+15.1%** |
| **Synthetic GTE 3D + PGXP** | `JIT_PGXP_CPU_SW` | 1848.7 | 2002.2 | **2108.7** | **+14.1%** |
| **PS1 BIOS Boot (`scph101`)** | `JIT_MMap_SW` | 1678.1 | 2062.0 | **2274.1** | **+35.5%** |
| **PS1 BIOS Boot (`scph101`)** | `JIT_MMap_GL_1x` | 1651.9 | 2007.8 | **2171.5** | **+31.5%** |
| **PS1 BIOS Boot (`scph101`)** | `JIT_MMap_VK_1x` | 1412.8 | 1693.5 | **1883.0** | **+33.3%** |
| **PS1 BIOS Boot (`scph101`)** | `JIT_PGXP_CPU_VK_2x` | 459.8 | 789.4 | **746.4** | **+62.3%** |
| **Crash Bandicoot 2** | `JIT_PGXP_M_GL_2x` | 541.0 | 934.5 | **956.4** | **+76.8%** |
| **Crash Bandicoot 2** | `JIT_PGXP_C_GL_2x` | 439.5 | 664.1 | **688.9** | **+56.7%** |
| **Crash Bandicoot 2** | `JIT_PGXP_C_VK_2x` | 385.6 | 574.2 | **602.7** | **+56.3%** |
| **Dragon Ball GT: Final Bout** | `JIT_MMap_SW_Thr_1x` | 917.2 | 957.6 | **1003.4** | **+9.4%** |
| **Dragon Ball GT: Final Bout** | `JIT_PGXP_M_GL_2x` | 471.8 | 687.3 | **742.0** | **+57.3%** |
| **Dragon Ball GT: Final Bout** | `JIT_PGXP_C_GL_2x` | 419.4 | 539.7 | **579.0** | **+38.1%** |
| **Dragon Ball GT: Final Bout** | `JIT_PGXP_C_VK_2x` | 389.9 | 471.3 | **515.6** | **+32.2%** |
| **Tekken 3** | `JIT_MMap_SW_Thr_1x` | 466.8 | 1197.3 | **1292.3** | **+176.8%** |
| **Tekken 3** | `JIT_MMap_GL_1x` | 1295.9 | 1371.0 | **1413.4** | **+9.1%** |
| **Tekken 3** | `JIT_PGXP_M_GL_2x` | 515.5 | 795.9 | **805.0** | **+56.2%** |
| **Tekken 3** | `JIT_PGXP_C_GL_2x` | 378.5 | 494.8 | **543.3** | **+43.5%** |
| **Tekken 3** | `JIT_PGXP_C_VK_2x` | 371.4 | 463.2 | **491.6** | **+32.4%** |

### 2. Anbernic RG556 Handheld — Unisoc T820 / ARM Mali-G57 MC4

| Workload / Game | Mode & Renderer | Baseline (FPS) | Pre-LTO Optimized (FPS) | Final with ThinLTO (FPS) | Total Gain |
| :--- | :--- | :---: | :---: | :---: | :---: |
| **Synthetic GTE 3D + PGXP** | `JIT_MMap_SW` | 880.4 | 1052.0 | **1083.8** | **+23.1%** |
| **Synthetic GTE 3D + PGXP** | `JIT_PGXP_Mem_SW` | 889.0 | 1045.1 | **1084.6** | **+22.0%** |
| **Synthetic GTE 3D + PGXP** | `JIT_PGXP_CPU_SW` | 887.0 | 1041.3 | **1083.6** | **+22.2%** |
| **PS1 BIOS Boot (`scph101`)** | `JIT_MMap_SW` | 970.4 | 1072.8 | **1189.5** | **+22.6%** |
| **PS1 BIOS Boot (`scph101`)** | `JIT_MMap_GL_1x` | 989.5 | 1042.2 | **1121.2** | **+13.3%** |
| **PS1 BIOS Boot (`scph101`)** | `JIT_MMap_VK_1x` | 667.9 | 738.9 | **801.5** | **+20.0%** |
| **PS1 BIOS Boot (`scph101`)** | `JIT_PGXP_CPU_VK_2x` | 198.3 | 321.1 | **320.1** | **+61.4%** |
| **Crash Bandicoot 2** | `JIT_MMap_SW_1x` | 841.3 | 850.5 | **911.2** | **+8.3%** |
| **Crash Bandicoot 2** | `JIT_MMap_GL_1x` | 750.3 | 746.1 | **817.5** | **+9.0%** |
| **Crash Bandicoot 2** | `JIT_MMap_GL_2x` | 764.4 | 775.4 | **823.6** | **+7.7%** |
| **Crash Bandicoot 2** | `JIT_PGXP_M_GL_2x` | 319.0 | 439.3 | **417.8** | **+31.0%** |
| **Crash Bandicoot 2** | `JIT_PGXP_C_GL_2x` | 254.8 | 345.8 | **330.3** | **+29.6%** |
| **Crash Bandicoot 2** | `JIT_PGXP_C_VK_2x` | 194.2 | 256.2 | **251.4** | **+29.5%** |
| **Dragon Ball GT: Final Bout** | `JIT_MMap_SW_1x` | 439.9 | 429.7 | **462.9** | **+5.2%** |
| **Dragon Ball GT: Final Bout** | `JIT_MMap_GL_1x` | 380.4 | 380.1 | **404.5** | **+6.3%** |
| **Dragon Ball GT: Final Bout** | `JIT_PGXP_M_GL_2x` | 223.7 | 272.3 | **284.4** | **+27.1%** |
| **Dragon Ball GT: Final Bout** | `JIT_PGXP_C_GL_2x` | 189.7 | 222.5 | **230.6** | **+21.6%** |
| **Dragon Ball GT: Final Bout** | `JIT_PGXP_C_VK_2x` | 153.7 | 175.5 | **196.7** | **+28.0%** |
| **Tekken 3** | `JIT_MMap_SW_1x` | 635.0 | 621.8 | **655.2** | **+3.2%** |
| **Tekken 3** | `JIT_MMap_GL_2x` | 578.5 | 564.1 | **596.5** | **+3.1%** |
| **Tekken 3** | `JIT_PGXP_M_GL_2x` | 277.6 | 347.3 | **342.7** | **+23.5%** |
| **Tekken 3** | `JIT_PGXP_C_GL_2x` | 211.3 | 250.5 | **260.8** | **+23.4%** |
| **Tekken 3** | `JIT_PGXP_C_VK_2x` | 209.0 | 251.6 | **260.8** | **+24.8%** |
