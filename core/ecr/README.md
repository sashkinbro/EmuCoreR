# ECR — EmuCoreR PlayStation 1 Core
[Features](#features) | [System Requirements](#system-requirements) | [Attribution & License](#attribution--license) | [Disclaimers](#disclaimers)

ECR is the PlayStation 1 (PSX) libretro emulation core of EmuCoreR, derived from [SwanStation](https://github.com/libretro/swanstation) (which originated from [DuckStation](https://github.com/stenzek/duckstation)) and licensed under the GNU General Public License v3.0 or later. It focuses on accuracy, speed, ARM64 Android/mobile optimization, and long-term maintainability.

A "BIOS" ROM image can be used, but is not required. You can use an image from any hardware version or region, although mismatching game regions and BIOS regions may have compatibility issues. A ROM image is not provided with the emulator for legal reasons; you should dump this from your own console using Caetla or other means. If no ROM image is provided, [OpenBIOS](https://pcsx-redux.consoledev.net/openbios/) will be used instead.

## Features

ECR features include:

 - CPU Recompiler/JIT (AArch64)
 - Hardware (OpenGL ES, Vulkan) and software rendering
 - Upscaling, texture filtering, and true colour (24-bit) in hardware renderers
 - PGXP for geometry precision, texture correction, and depth buffer emulation
 - Adaptive downsampling filter
 - "Fast boot" for skipping BIOS splash/intro
 - Save state support
 - Supports bin/cue images, raw bin/img files, MAME CHD, single-track ECM, MDS/MDF, and unencrypted PBP formats.
 - Direct booting of homebrew executables
 - Direct loading of Portable Sound Format (psf) files
 - Digital and analog controllers for input (rumble is forwarded to host)
 - Namco GunCon lightgun support (simulated with mouse)
 - NeGcon support
 - Emulated CPU overclocking
 - Multitap controllers (up to 8 devices)
 - RetroAchievements
 - Automatic loading/applying of PPF patches

## System Requirements
 - An `arm64-v8a` device with Android 8.0 or later. The core is built for nothing else, once for 4 KiB and once for 16 KiB memory pages.
 - For the hardware renderers, a GPU capable of OpenGL ES 3.0 or Vulkan 1.0 and above.

### Region detection and BIOS images
By default, ECR will emulate the region check present in the CD-ROM controller of the console. This means that when the region of the console does not match the disc, it will refuse to boot, giving a "Please insert PlayStation CD-ROM" message. ECR supports automatic detection of disc regions, and if you set the console region to auto-detect as well, this should never be a problem.

The region checking can be disabled in the console options tab. This is the only way to play unlicensed games or homebrew which does not supply a correct region string on the disc, aside from using fastboot which skips the check entirely.

Mismatching the disc and console regions with the check disabled is supported, but may break games if they are patching the BIOS and expecting specific content.

### LibCrypt protection and SBI files

A number of PAL region games use LibCrypt protection, requiring additional CD subchannel information to run properly. libcrypt not functioning usually manifests as hanging or crashing, but can sometimes affect gameplay too, depending on how the game implemented it.

For these games, make sure that the CD image and its corresponding SBI (.sbi) file have the same name and are placed in the same directory. ECR will automatically load the SBI file when it is found next to the CD image.

For example, if your disc image was named `Spyro3.cue`, you would place the SBI file in the same directory, and name it `Spyro3.sbi`.

## Source Layout

| Folder | Contents |
| --- | --- |
| `src/common/` | Code that knows nothing about the console: `cd_image` (disc image formats), `gl` and `vulkan` (wrappers, embedded SPIR-V), `io` (files, streams, save state wrapper), `memory` (fastmem arena, page faults, JIT buffer), `thread`, `util` (strings, log, containers and other helpers) |
| `src/core/cpu/` | CPU, GTE, PGXP, block cache; `recompiler` has the AArch64 JIT |
| `src/core/gpu/` | GPU commands and timing, GPU thread, texture replacements; `hw` has the OpenGL and Vulkan renderers, `sw` the software one |
| `src/core/spu/` | Sound |
| `src/core/cdrom/` | Disc drive, MDEC, PSF files, LibCrypt list |
| `src/core/input/` | Ports, controllers, multitap |
| `src/core/system/` | The console as a whole: bus, DMA, timers, interrupts, events, SIO, memory cards, BIOS, cheats, settings, host interface, save state version |
| `src/libecr/` | libretro API and core options |
| `data/shaders/vulkan/` | GLSL sources of the embedded SPIR-V, built by `tools/regen_vulkan_spirv.py` |
| `dep/` | Third-party code, only the parts an Android build needs |
| `oracles/` | Accuracy tests and benchmarks that run on a device, see `oracles/README.md` |

Includes of the core's own headers are written as a path from `src`, for example `#include "core/cpu/cpu_core.h"`.

## Tests
 - Passes amidog's CPU and GTE tests in both interpreter and recompiler modes, partial passing of CPX tests

## Attribution & License

ECR (EmuCoreR PlayStation 1 Core) is developed and maintained by EmuCoreR / SBRO, derived from [SwanStation](https://github.com/libretro/swanstation) and [DuckStation](https://github.com/stenzek/duckstation), licensed under the GNU General Public License v3.0 or later (`GPL-3.0-or-later`).

## Disclaimers

"PlayStation" and "PSX" are registered trademarks of Sony Interactive Entertainment Europe Limited. This project is not affiliated in any way with Sony Interactive Entertainment.
