# EmuCoreR

[![Website](https://img.shields.io/badge/website-emucorer.web.app-2563eb?logo=firebase&logoColor=white)](https://emucorer.web.app)
[![Google Play](https://img.shields.io/badge/Google%20Play-Get%20it%20on%20Google%20Play-414141?logo=googleplay&logoColor=white)](https://play.google.com/store/apps/details?id=com.sbro.emucorer)
[![Discord](https://img.shields.io/badge/Discord-Join%20the%20server-5865F2?logo=discord&logoColor=white)](https://discord.com/invite/c5EBeNRpz2)
[![Support on Patreon](https://img.shields.io/badge/Patreon-Support%20EmuCore-ff424d?logo=patreon&logoColor=white)](https://www.patreon.com/c/emucore/membership)

EmuCoreR is a PlayStation 1 emulator and game library for Android phones, tablets and handheld consoles.

Get it on [Google Play](https://play.google.com/store/apps/details?id=com.sbro.emucorer) or from [emucorer.web.app](https://emucorer.web.app/#downloads), where every version has its release notes.

## Screenshots

Vulkan renderer on a Snapdragon 8 Elite Gen 5 device:

| Tekken 3 | Spider-Man |
| --- | --- |
| ![Tekken 3](Screenshot/tekken-3.jpg) | ![Spider-Man](Screenshot/spider-man.jpg) |

| Spyro the Dragon | Tomb Raider III |
| --- | --- |
| ![Spyro the Dragon](Screenshot/spyro-the-dragon.jpg) | ![Tomb Raider III](Screenshot/tomb-raider-iii.jpg) |

| Grand Theft Auto |
| --- |
| ![Grand Theft Auto](Screenshot/grand-theft-auto.jpg) |

## Features

- **Fast**: an ARM64 recompiler, and Vulkan and OpenGL ES renderers that draw on their own thread. A software renderer is there too
- **Sharper picture**: up to 20x internal resolution (as far as the GPU supports it), texture filters, true color, widescreen, and PGXP for steady geometry and textures
- **Shader presets** for CRT and other looks, and HD texture packs
- **Rewind** through the last 20 seconds, fast forward, and a faster option for loading from the disc
- **Save states** with thumbnails, a memory card manager with backups, and cheats
- **Settings for each game**: graphics, controls, audio and memory cards
- **Touch controls** that you can lay out yourself, and gamepads with buttons that can be reassigned
- **Game library** with covers, folder scanning and multi-disc games: CUE/BIN, ISO, IMG, CHD, PBP, ECM, MDS, M3U, and ZIP/7Z/RAR archives
- **Native BIOS shell**: a second interface in the style of the console, with its own themes and memory card browser
- **RetroAchievements** and Discord Rich Presence
- **18 languages**

You need your own BIOS dump and your own games. Neither comes with the app.

## Requirements

- Android 8.0 or newer
- A 64-bit ARM device (`arm64-v8a`), with 4 KiB or 16 KiB memory pages

How fast and how exact a game runs depends on the device, its GPU driver and the renderer.

## Building

You need JDK 17 or newer, the Android SDK with CMake `3.30.5` and NDK `29.0.14206865`, and a Rust toolchain for the shader presets.

```powershell
# debug build with the unit tests
.\gradlew.bat :app:testDebugUnitTest :app:assembleDebug

# release build
.\gradlew.bat :app:assembleRelease
```

| Folder | What is in it |
| --- | --- |
| `app/` | The Android app: Compose interface, settings, library, and the native host of the core (`app/src/main/cpp`) |
| `native-ui/android/` | The BIOS shell, in C++17 and OpenGL ES 3.0 |
| `core/ecr/` | ECR, the emulation core, with its oracles (checks) and dependencies |
| `third_party/rcheevos/` | The RetroAchievements client |

## Support

Questions and bug reports are welcome on [Discord](https://discord.com/invite/c5EBeNRpz2). You can support the development on [Patreon](https://www.patreon.com/c/emucore/membership), or look at [more apps by the author](https://play.google.com/store/apps/dev?id=7136622298887775989).

## Credits and License

The ECR core in `core/ecr` is derived from [SwanStation](https://github.com/libretro/swanstation), which is based on [DuckStation](https://github.com/stenzek/duckstation), and is distributed under the GNU General Public License v3.0 or later (`GPL-3.0-or-later`). Its sources, with all changes made for EmuCoreR, are in this repository: https://github.com/sashkinbro/EmuCoreR.

The code of the Android app is distributed under its own terms.

Thanks to the developers of SwanStation and DuckStation, the libretro team, the RetroAchievements team for [rcheevos](https://github.com/RetroAchievements/rcheevos), the [librashader](https://github.com/SnowflakePowered/librashader) project, and everyone who keeps PlayStation emulation open and alive.
