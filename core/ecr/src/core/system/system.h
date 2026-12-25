#pragma once
#include "common/util/timer.h"
#include "core/system/host_interface.h"
#include "core/system/settings.h"
#include "core/system/timing_event.h"
#include "core/types.h"
#include <memory>
#include <optional>
#include <string>

class ByteStream;
class CDImage;
class StateWrapper;

class Controller;

struct CheatCode;
class CheatList;

struct SystemBootParameters
{
  SystemBootParameters();
  SystemBootParameters(SystemBootParameters&& other);
  ~SystemBootParameters();

  std::string filename;
  std::optional<bool> override_fast_boot;
  std::unique_ptr<ByteStream> state_stream;
  uint32_t media_playlist_index = 0;
  bool load_image_to_ram = false;
  bool force_software_renderer = false;
};

namespace System {

// Persistent states include up to 40 MiB of precision metadata for 8 MiB
// RAM, in addition to RAM, VRAM and device state. Memory states omit it.
inline constexpr uint32_t MAX_SAVE_STATE_SIZE = 64 * 1024 * 1024;
inline constexpr uint32_t MAX_MEMORY_SAVE_STATE_SIZE = 11 * 1024 * 1024;

inline constexpr TickCount MASTER_CLOCK = 44100 * 0x300; // 33868800Hz or 33.8688MHz, also used as CPU clock

enum class State
{
  Shutdown,
  Starting,
  Running
};

extern TickCount g_ticks_per_second;

/// Returns the preferred console type for a disc.
ConsoleRegion GetConsoleRegionForDiscRegion(DiscRegion region);

std::string GetGameCodeForImage(CDImage* cdi, bool fallback_to_hash);

/// Tells the revisions of a game with the same code apart.
std::optional<uint64_t> GetGameHashForImage(CDImage* cdi);
DiscRegion GetRegionForCode(std::string_view code);
DiscRegion GetRegionFromSystemArea(CDImage* cdi);
DiscRegion GetRegionForImage(CDImage* cdi);
DiscRegion GetRegionForExe(const char* path);
DiscRegion GetRegionForPsf(const char* path);

State GetState();
bool IsShutdown();
bool IsValid();

ConsoleRegion GetRegion();
bool IsPALRegion();

ALWAYS_INLINE_RELEASE TickCount ScaleTicksToOverclock(TickCount ticks)
{
  if (!g_settings.cpu_overclock_active)
    return ticks;

  return static_cast<TickCount>((static_cast<uint64_t>(static_cast<uint32_t>(ticks)) * g_settings.cpu_overclock_numerator) /
                                g_settings.cpu_overclock_denominator);
}

TickCount GetMaxSliceTicks();
void UpdateOverclock();

/// Injects a PS-EXE into memory at its specified load location. If patch_loader is set, the BIOS will be patched to
/// direct execution to this executable.
bool InjectEXEFromBuffer(const void* buffer, uint32_t buffer_size, bool patch_loader = true);

uint32_t GetFrameNumber();
void FrameDone();

/// How many pictures the game has made. The console shows most of them in more than one of its frames.
uint32_t GetGamePictureCount();

const std::string& GetRunningCode();
float GetVerticalFrequency();

bool Boot(const SystemBootParameters& params);
void Reset();
void Shutdown();

/// With restore_on_failure, a state that fails to load leaves the running state as it was.
bool LoadState(ByteStream* state, bool preserve_code_cache = false, bool restore_on_failure = false);
bool SaveState(ByteStream* state);

/// Recreates the GPU component, saving/loading the state so it is preserved. Call when the GPU renderer changes.
bool RecreateGPU(GPURenderer renderer, bool update_display = true);

void RunFrame();

/// True while the game does nothing but load: it reads files from the disc and the picture has stood still for a moment.
/// Only with the setting for it. The frontend may then run frames without waiting; nothing changes for the game itself.
bool IsLoading();

/// Sets the emulated vertical refresh rate (Hz). This is reported to the
/// ECR frontend via ecr_system_av_info.timing.fps so it can pace and
/// resample audio correctly; the core itself does no frame throttling - the
/// frontend drives pacing by calling ecr_run().
void SetVerticalFrequency(float frequency);

// Access controllers for simulating input.
Controller* GetController(uint32_t slot);
void UpdateControllers();
void UpdateControllerSettings();
void ResetControllers();
void UpdateMemoryCardTypes();
void UpdateMultitaps(void);

bool HasMedia();
std::string GetMediaFileName();
bool InsertMedia(const char* path);
void RemoveMedia();

/// Returns true if this is a multi-subimage image (e.g. m3u).
bool HasMediaSubImages();

/// Returns the number of entries in the media/disc playlist.
uint32_t GetMediaSubImageCount();

/// Returns the current image from the media/disc playlist.
uint32_t GetMediaSubImageIndex();

/// Returns the path to the specified playlist index.
std::string GetMediaSubImageTitle(uint32_t index);

/// Returns the sub-image path corresponding to the specified playlist index.
std::string GetMediaSubImagePath(uint32_t index);

/// Switches to the specified media/disc playlist index.
bool SwitchMediaSubImage(uint32_t index);

/// Queues an automatic switch to the next disc sub-image at the next frame boundary.
void QueueAutoDiscChange();

/// Accesses the current cheat list.
CheatList* GetCheatList();

/// Sets or clears the provided cheat list, applying every frame.
void SetCheatList(std::unique_ptr<CheatList> cheats);

//////////////////////////////////////////////////////////////////////////
// Memory Save States (Runahead)
//////////////////////////////////////////////////////////////////////////
void ClearMemorySaveStates();
void UpdateMemorySaveStateSettings();
void SetRunaheadReplayFlag();

/// The game goes back in time for as long as this is on, up to where the states begin. From any thread. False if the
/// states aren't kept.
bool SetRewinding(bool enabled);

/// False while the frame has nothing new for the screen, or not all of it.
bool HasPictureToShow();

} // namespace System
