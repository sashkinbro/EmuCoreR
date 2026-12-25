#include "core/system/system.h"
#include "common/cd_image/iso_reader.h"
#include "common/io/file_system.h"
#include "common/io/state_wrapper.h"
#include "common/util/error.h"
#include "common/util/log.h"
#include "common/util/make_array.h"
#include "common/util/string_util.h"
#include "core/cdrom/cdrom.h"
#include "core/cdrom/libcrypt_game_codes.h"
#include "core/cdrom/mdec.h"
#include "core/cdrom/psf_loader.h"
#include "core/cpu/cpu_code_cache.h"
#include "core/cpu/cpu_core.h"
#include "core/cpu/gte.h"
#include "core/cpu/pgxp.h"
#include "core/gpu/gpu.h"
#include "core/gpu/texture_replacements.h"
#include "core/input/controller.h"
#include "core/input/multitap.h"
#include "core/input/pad.h"
#include "core/spu/spu.h"
#include "core/system/bios.h"
#include "core/system/bus.h"
#include "core/system/cheats.h"
#include "core/system/debug_stats.h"
#include "core/system/dma.h"
#include "core/system/host_display.h"
#include "core/system/host_interface.h"
#include "core/system/host_interface_progress_callback.h"
#include "core/system/interrupt_controller.h"
#include "core/system/memory_card.h"
#include "core/system/save_state_version.h"
#include "core/system/sio.h"
#include "core/system/timers.h"
#include "libecr/libecr_audio_stream.h"
#include "miniz.h"
#include "openbios.bin.h"
#include "xxhash.h"
#include <cctype>
#include <cstdio>
#include <cstring>
#include <atomic>
#include <deque>
#include <memory>

#include <compat/strl.h>
#include <file/file_path.h>

Log_SetChannel(System);

SystemBootParameters::SystemBootParameters() = default;

SystemBootParameters::SystemBootParameters(SystemBootParameters&& other) = default;

SystemBootParameters::~SystemBootParameters() = default;

namespace System {

struct MemorySaveState
{
  std::unique_ptr<HostDisplayTexture, GPU::TextureDeleter> vram_texture;
  std::unique_ptr<GrowableMemoryByteStream> state_stream;
};

static bool s_auto_disc_change_pending = false;

// Frames in a row without a change on the display, and since the disc was read last.
static uint32_t s_still_frames = 0;
static uint32_t s_frames_since_read = 0;
static bool s_loading = false;

static bool SaveMemoryState(MemorySaveState* mss);
static bool LoadMemoryState(const MemorySaveState& mss, bool keep_memory_cards = false);

static bool LoadEXE(const char* filename);

/// Opens CD image, preloading if needed.
static std::unique_ptr<CDImage> OpenCDImage(const char* path, Common::Error* error, bool force_preload,
                                            bool check_for_patches);
static bool ReadExecutableFromImage(ISOReader& iso, std::string* out_executable_name, std::vector<uint8_t>* out_executable_data);
static bool ReadExecutableFromImage(CDImage* cdi, std::string* out_executable_name, std::vector<uint8_t>* out_executable_data);
static bool ShouldCheckForImagePatches();
static std::string GetExecutableNameForImage(CDImage* cdi);
static void UpdatePerGameMemoryCards();

static bool DoLoadState(ByteStream* stream, bool force_software_renderer, bool update_display, bool preserve_code_cache);
static bool DoSaveState(ByteStream* state, SaveStateCompressionMode compression);
static bool DoState(StateWrapper& sw, HostDisplayTexture** host_texture, bool update_display, bool is_memory_state,
                    bool preserve_code_cache = false, bool keep_memory_cards = false);
static void DoRunFrame();
static void SwitchToNextDisc();
static bool CreateGPU(GPURenderer renderer);

static void SaveRunaheadState();
static void DoRunahead();

static void SaveRewindState();
static void RunRewindFrame();

static bool Initialize(bool force_software_renderer);

static void UpdateRunningGame(const char* path, CDImage* image);
static bool CheckForSBIFile(CDImage* image);

static State s_state = State::Shutdown;

static ConsoleRegion s_region = ConsoleRegion::NTSC_U;
TickCount g_ticks_per_second = MASTER_CLOCK;
static TickCount s_max_slice_ticks = MASTER_CLOCK / 10;
static uint32_t s_frame_number = 1;
static uint32_t s_internal_frame_number = 0;
static uint32_t s_game_picture_count = 0;

static std::string s_running_game_path;
static std::string s_running_game_code;
static std::string s_running_game_title;

static float s_vertical_frequency = 60.0f;

static std::unique_ptr<CheatList> s_cheat_list;
static std::unique_ptr<CheatList> s_replaced_cheat_list; // until the next frame

static std::deque<MemorySaveState> s_runahead_states;
static bool s_runahead_replay_pending = false;
static uint32_t s_runahead_frames = 0;

// Rewinding goes through states of the last seconds, the newest at the back.
static std::deque<MemorySaveState> s_rewind_states;
static std::atomic<bool> s_rewind_wanted{false};
static bool s_rewinding = false;
static uint32_t s_rewind_frame = 0;

State GetState()
{
  return s_state;
}

bool IsShutdown()
{
  return s_state == State::Shutdown;
}

bool IsValid()
{
  return s_state != State::Shutdown && s_state != State::Starting;
}

ConsoleRegion GetRegion()
{
  return s_region;
}

bool IsPALRegion()
{
  return s_region == ConsoleRegion::PAL;
}

TickCount GetMaxSliceTicks(void)
{
  return s_max_slice_ticks;
}

void UpdateOverclock(void)
{
  g_ticks_per_second = ScaleTicksToOverclock(MASTER_CLOCK);
  s_max_slice_ticks = ScaleTicksToOverclock(MASTER_CLOCK / 10);
  g_spu.CPUClockChanged();
  g_cdrom.CPUClockChanged();
  g_gpu->CPUClockChanged();
  g_timers.CPUClocksChanged();
}

uint32_t GetFrameNumber(void)
{
  return s_frame_number;
}

void FrameDone()
{
  s_frame_number++;
  CPU::g_state.frame_done = true;
  CPU::g_state.downcount = 0;
}

const std::string& GetRunningCode()
{
  return s_running_game_code;
}

float GetVerticalFrequency()
{
  return s_vertical_frequency;
}

/// Returns true if the filename is a PlayStation executable we can inject.
static bool IsExeFileName(const char* path)
{
  const char* extension = std::strrchr(path, '.');
  return (extension && (StringUtil::Strcasecmp(extension, ".exe") == 0 ||
                        StringUtil::Strcasecmp(extension, ".psexe") == 0 ||
                        StringUtil::Strcasecmp(extension, ".cpe") == 0));
}

/// Returns true if the filename is a Portable Sound Format file we can uncompress/load.
static bool IsPsfFileName(const char* path)
{
  const char* extension = std::strrchr(path, '.');
  return (extension &&
          (StringUtil::Strcasecmp(extension, ".psf") == 0 || StringUtil::Strcasecmp(extension, ".minipsf") == 0));
}

ConsoleRegion GetConsoleRegionForDiscRegion(DiscRegion region)
{
  switch (region)
  {
    case DiscRegion::NTSC_J:
      return ConsoleRegion::NTSC_J;
    case DiscRegion::PAL:
      return ConsoleRegion::PAL;
    case DiscRegion::NTSC_U:
    case DiscRegion::Other:
    default:
      break;

  }

  return ConsoleRegion::NTSC_U;
}

std::string GetGameCodeForImage(CDImage* cdi, bool fallback_to_hash)
{
  std::string code(GetExecutableNameForImage(cdi));
  if (!code.empty())
  {
    // SCES_123.45 -> SCES-12345
    for (std::string::size_type pos = 0; pos < code.size();)
    {
      if (code[pos] == '.')
      {
        code.erase(pos, 1);
        continue;
      }

      if (code[pos] == '_')
        code[pos] = '-';
      else
        code[pos] = static_cast<char>(std::toupper(code[pos]));

      pos++;
    }

    return code;
  }

  if (!fallback_to_hash)
    return {};

  const std::optional<uint64_t> hash = GetGameHashForImage(cdi);
  return hash.has_value() ? StringUtil::StdStringFromFormat("HASH-%" PRIX64, hash.value()) : std::string();
}

std::optional<uint64_t> GetGameHashForImage(CDImage* cdi)
{
  ISOReader iso;
  if (!iso.Open(cdi, 1))
    return {};

  std::string exe_name;
  std::vector<uint8_t> exe_buffer;
  if (!ReadExecutableFromImage(cdi, &exe_name, &exe_buffer))
    return {};

  const uint32_t track_1_length = cdi->GetTrackLength(1);

  XXH64_state_t* state = XXH64_createState();
  XXH64_reset(state, 0x4242D00C);
  XXH64_update(state, exe_name.c_str(), exe_name.size());
  XXH64_update(state, exe_buffer.data(), exe_buffer.size());
  XXH64_update(state, &iso.GetPVD(), sizeof(ISOReader::ISOPrimaryVolumeDescriptor));
  XXH64_update(state, &track_1_length, sizeof(track_1_length));
  const uint64_t hash = XXH64_digest(state);
  XXH64_freeState(state);
  return hash;
}

static std::string GetExecutableNameForImage(ISOReader& iso, bool strip_subdirectories)
{
  // Read SYSTEM.CNF
  std::vector<uint8_t> system_cnf_data;
  if (!iso.ReadFile("SYSTEM.CNF", &system_cnf_data))
    return {};

  // Parse lines
  std::vector<std::pair<std::string, std::string>> lines;
  std::pair<std::string, std::string> current_line;
  bool reading_value = false;
  for (size_t pos = 0; pos < system_cnf_data.size(); pos++)
  {
    const char ch = static_cast<char>(system_cnf_data[pos]);
    if (ch == '\r' || ch == '\n')
    {
      if (!current_line.first.empty())
      {
        lines.push_back(std::move(current_line));
        current_line = {};
        reading_value = false;
      }
    }
    else if (ch == ' ' || (ch >= 0x09 && ch <= 0x0D))
    {
      continue;
    }
    else if (ch == '=' && !reading_value)
    {
      reading_value = true;
    }
    else
    {
      if (reading_value)
        current_line.second.push_back(ch);
      else
        current_line.first.push_back(ch);
    }
  }

  if (!current_line.first.empty())
    lines.push_back(std::move(current_line));

  // Find the BOOT line
  auto iter = std::find_if(lines.begin(), lines.end(),
                           [](const auto& it) { return StringUtil::Strcasecmp(it.first.c_str(), "boot") == 0; });
  if (iter == lines.end())
    return {};

  std::string code = iter->second;
  std::string::size_type pos;
  if (strip_subdirectories)
  {
    // cdrom:\SCES_123.45;1
    pos = code.rfind('\\');
    if (pos != std::string::npos)
    {
      code.erase(0, pos + 1);
    }
    else
    {
      // cdrom:SCES_123.45;1
      pos = code.rfind(':');
      if (pos != std::string::npos)
        code.erase(0, pos + 1);
    }
  }
  else
  {
    if (code.compare(0, 6, "cdrom:") == 0)
      code.erase(0, 6);
    else
      Log_WarningPrintf("Unknown prefix in executable path: '%s'", code.c_str());

    // remove leading slashes
    while (code[0] == '/' || code[0] == '\\')
      code.erase(0, 1);
  }

  // strip off ; or version number
  pos = code.rfind(';');
  if (pos != std::string::npos)
    code.erase(pos);

  return code;
}

static std::string GetExecutableNameForImage(CDImage* cdi)
{
  ISOReader iso;
  if (!iso.Open(cdi, 1))
    return {};

  return GetExecutableNameForImage(iso, true);
}

static bool ReadExecutableFromImage(ISOReader& iso, std::string* out_executable_name, std::vector<uint8_t>* out_executable_data)
{
  bool result = false;

  std::string executable_path(GetExecutableNameForImage(iso, false));
  if (!executable_path.empty())
  {
    result = iso.ReadFile(executable_path.c_str(), out_executable_data);
    if (!result)
      Log_ErrorPrintf("Failed to read executable '%s' from disc", executable_path.c_str());
  }

  if (!result)
  {
    // fallback to PSX.EXE
    executable_path = "PSX.EXE";
    result = iso.ReadFile(executable_path.c_str(), out_executable_data);
    if (!result)
      Log_ErrorPrint("Failed to read fallback PSX.EXE from disc");
  }

  if (!result)
    return false;

  if (out_executable_name)
    *out_executable_name = std::move(executable_path);

  return true;
}

static bool ReadExecutableFromImage(CDImage* cdi, std::string* out_executable_name, std::vector<uint8_t>* out_executable_data)
{
  ISOReader iso;
  if (!iso.Open(cdi, 1))
    return false;

  return ReadExecutableFromImage(iso, out_executable_name, out_executable_data);
}

DiscRegion GetRegionForCode(std::string_view code)
{
  std::string prefix;
  for (size_t pos = 0; pos < code.length(); pos++)
  {
    const int ch = std::tolower(code[pos]);
    if (ch < 'a' || ch > 'z')
      break;

    prefix.push_back(static_cast<char>(ch));
  }

  if (prefix == "sces" || prefix == "sced" || prefix == "sles" || prefix == "sled")
    return DiscRegion::PAL;
  else if (prefix == "scps" || prefix == "slps" || prefix == "slpm" || prefix == "sczs" || prefix == "papx")
    return DiscRegion::NTSC_J;
  else if (prefix == "scus" || prefix == "slus")
    return DiscRegion::NTSC_U;
  else
    return DiscRegion::Other;
}

DiscRegion GetRegionFromSystemArea(CDImage* cdi)
{
  // The license code is on sector 4 of the disc.
  uint8_t sector[CDImage::DATA_SECTOR_SIZE];
  if (!cdi->Seek(1, 4) || cdi->Read(CDImage::ReadMode::DataOnly, 1, sector) != 1)
    return DiscRegion::Other;

  static constexpr char ntsc_u_string[] = "          Licensed  by          Sony Computer Entertainment Amer  ica ";
  static constexpr char ntsc_j_string[] = "          Licensed  by          Sony Computer Entertainment Inc.";
  static constexpr char pal_string[] = "          Licensed  by          Sony Computer Entertainment Euro pe";

  // subtract one for the terminating null
  if (std::equal(ntsc_u_string, ntsc_u_string + countof(ntsc_u_string) - 1, sector))
    return DiscRegion::NTSC_U;
  else if (std::equal(ntsc_j_string, ntsc_j_string + countof(ntsc_j_string) - 1, sector))
    return DiscRegion::NTSC_J;
  else if (std::equal(pal_string, pal_string + countof(pal_string) - 1, sector))
    return DiscRegion::PAL;
  else
    return DiscRegion::Other;
}

DiscRegion GetRegionForImage(CDImage* cdi)
{
  DiscRegion system_area_region = GetRegionFromSystemArea(cdi);
  if (system_area_region != DiscRegion::Other)
    return system_area_region;

  std::string code = GetGameCodeForImage(cdi, false);
  if (code.empty())
    return DiscRegion::Other;

  return GetRegionForCode(code);
}

DiscRegion GetRegionForExe(const char* path)
{
  BIOS::PSEXEHeader header;
  RFILE *fp = FileSystem::OpenRFile(path, "rb");
  if (!fp)
    return DiscRegion::Other;
  if (rfread(&header, sizeof(header), 1, fp) != 1)
  {
    filestream_close(fp);
    return DiscRegion::Other;
  }

  filestream_close(fp);
  return BIOS::GetPSExeDiscRegion(header);
}

DiscRegion GetRegionForPsf(const char* path)
{
  PSFLoader::File psf;
  if (!psf.Load(path))
    return DiscRegion::Other;

  return psf.GetRegion();
}

bool RecreateGPU(GPURenderer renderer, bool update_display /* = true*/)
{
  const GPU::RendererPause pause;
  ClearMemorySaveStates();
  g_gpu->RestoreGraphicsAPIState();

  // save current state
  std::unique_ptr<ByteStream> state_stream = ByteStream_CreateGrowableMemoryStream();
  StateWrapper sw(state_stream.get(), StateWrapper::Mode::Write, SAVE_STATE_VERSION);
  const bool state_valid = g_gpu->DoState(sw, nullptr, false) && TimingEvents::DoState(sw);
  if (!state_valid)
    Log_ErrorPrintf("Failed to save old GPU state when switching renderers");

  g_gpu->ResetGraphicsAPIState();

  // create new renderer
  g_gpu.reset();
  if (!CreateGPU(renderer))
  {
    g_host_interface->ReportError("Failed to recreate GPU.");
    System::Shutdown();
    return false;
  }

  if (state_valid)
  {
    state_stream->SeekAbsolute(0);
    sw.SetMode(StateWrapper::Mode::Read);
    g_gpu->RestoreGraphicsAPIState();
    g_gpu->DoState(sw, nullptr, update_display);
    TimingEvents::DoState(sw);
    g_gpu->ResetGraphicsAPIState();
  }

  return true;
}

std::unique_ptr<CDImage> OpenCDImage(const char* path, Common::Error* error, bool force_preload, bool check_for_patches)
{
  CDImage::OpenFlags open_flags = CDImage::OpenFlags::None;
  if (g_settings.cdrom_precache_chd && !g_settings.cdrom_load_image_to_ram)
    open_flags |= CDImage::OpenFlags::PreCache;

  std::unique_ptr<CDImage> media = CDImage::Open(path, open_flags, error);
  if (!media)
    return {};

  if (force_preload || g_settings.cdrom_load_image_to_ram)
  {
    if (media->HasSubImages() && media->GetSubImageCount() > 1)
    {
      Log_WarningPrintf("CD image preloading not available for multi-disc image '%s'",
                        FileSystem::GetDisplayNameFromPath(media->GetFileName()).c_str());
    }
    else
    {
      HostInterfaceProgressCallback callback;
      std::unique_ptr<CDImage> memory_image = CDImage::CreateMemoryImage(media.get(), &callback);
      if (memory_image)
        media = std::move(memory_image);
      else
        Log_WarningPrintf("Failed to preload image '%s' to RAM", path);
    }
  }

  if (check_for_patches)
  {
    const std::string ppf_filename(FileSystem::BuildRelativePath(
      path, FileSystem::ReplaceExtension(FileSystem::GetDisplayNameFromPath(path), "ppf")));
    if (!ppf_filename.empty() && path_is_valid(ppf_filename.c_str()))
    {
      media = CDImage::OverlayPPFPatch(ppf_filename.c_str(), CDImage::OpenFlags::None, std::move(media));
      if (!media)
      {
        Log_WarningPrintf("Failed to apply ppf patch from '%s', using unpatched image.",
                          ppf_filename.c_str());
        return OpenCDImage(path, error, force_preload, false);
      }
    }
  }

  return media;
}

bool ShouldCheckForImagePatches()
{
  return g_host_interface->GetBoolSettingValue("CDROM", "LoadImagePatches", false);
}

bool Boot(const SystemBootParameters& params)
{
  s_state = State::Starting;
  s_region = g_settings.region;

  if (params.state_stream)
  {
    if (!DoLoadState(params.state_stream.get(), params.force_software_renderer, true, false))
    {
      Shutdown();
      return false;
    }

    return true;
  }

  // Load CD image up and detect region.
  Common::Error error;
  std::unique_ptr<CDImage> media;
  bool exe_boot = false;
  bool psf_boot = false;
  if (!params.filename.empty())
  {
    exe_boot = IsExeFileName(params.filename.c_str());
    psf_boot = (!exe_boot && IsPsfFileName(params.filename.c_str()));
    if (exe_boot || psf_boot)
    {
      if (s_region == ConsoleRegion::Auto)
      {
        const DiscRegion file_region =
          (exe_boot ? GetRegionForExe(params.filename.c_str()) : GetRegionForPsf(params.filename.c_str()));
        Log_InfoPrintf("EXE/PSF Region: %s", Settings::GetDiscRegionDisplayName(file_region));
        s_region = GetConsoleRegionForDiscRegion(file_region);
      }
    }
    else
    {
      Log_InfoPrintf("Loading CD image '%s'...", params.filename.c_str());
      media = OpenCDImage(params.filename.c_str(), &error, params.load_image_to_ram, ShouldCheckForImagePatches());
      if (!media)
      {
        // Couldn't open the image (corrupt, unsupported container, non-PSX
        // disc, etc). Rather than refusing to start, fall back to booting the
        // BIOS with no media inserted - the same as starting with no content.
        // The failure is still surfaced as a warning so it isn't silent.
        Log_WarningPrintf("Failed to load CD image '%s': %s. Booting BIOS with no disc.",
                          params.filename.c_str(), error.GetCodeAndMessage().GetCharArray());
        if (s_region == ConsoleRegion::Auto)
          s_region = ConsoleRegion::NTSC_U;
      }
      else if (s_region == ConsoleRegion::Auto)
      {
        const DiscRegion disc_region = GetRegionForImage(media.get());
        if (disc_region != DiscRegion::Other)
        {
          s_region = GetConsoleRegionForDiscRegion(disc_region);
          Log_InfoPrintf("Auto-detected console %s region for '%s' (region %s)",
                         Settings::GetConsoleRegionName(s_region), params.filename.c_str(),
                         Settings::GetDiscRegionName(disc_region));
        }
        else
        {
          s_region = ConsoleRegion::NTSC_U;
          Log_WarningPrintf("Could not determine console region for disc region %s. Defaulting to %s.",
                            Settings::GetDiscRegionName(disc_region), Settings::GetConsoleRegionName(s_region));
        }
      }
    }
  }
  else
  {
    // Default to NTSC for BIOS boot.
    if (s_region == ConsoleRegion::Auto)
      s_region = ConsoleRegion::NTSC_U;
  }

  Log_InfoPrintf("Console Region: %s", Settings::GetConsoleRegionDisplayName(s_region));

  // Load BIOS image.
  std::optional<BIOS::Image> bios_image = g_host_interface->GetBIOSImage(s_region);

  // Notify change of disc.
  UpdateRunningGame(media ? media->GetFileName().c_str() : params.filename.c_str(), media.get());

  // Check for SBI.
  if (!CheckForSBIFile(media.get()))
  {
    Shutdown();
    return false;
  }

  // Switch subimage.
  if (media && params.media_playlist_index != 0 && !media->SwitchSubImage(params.media_playlist_index, &error))
  {
    g_host_interface->ReportFormattedError("Failed to switch to subimage %u in '%s': %s", params.media_playlist_index,
                                           params.filename.c_str(), error.GetCodeAndMessage().GetCharArray());
    Shutdown();
    return false;
  }

  // Component setup.
  if (!Initialize(params.force_software_renderer))
  {
    Shutdown();
    return false;
  }

  // Load built-in copy of OpenBIOS if no BIOS could be found.
  if (bios_image)
    Bus::SetBIOS(bios_image->data(), bios_image->size());
  else
    Bus::SetBIOS(openbios, sizeof(openbios));

  UpdateControllers();
  UpdateMemoryCardTypes();
  UpdateMultitaps();
  Reset();

  const BIOS::Hash bios_hash = BIOS::GetHash(Bus::g_bios, Bus::BIOS_SIZE);

  // Load EXE late after BIOS.
  if (exe_boot && !LoadEXE(params.filename.c_str()))
  {
    g_host_interface->ReportFormattedError("Failed to load EXE file '%s'", params.filename.c_str());
    Shutdown();
    return false;
  }
  else if (psf_boot && !PSFLoader::Load(params.filename.c_str()))
  {
    g_host_interface->ReportFormattedError("Failed to load PSF file '%s'", params.filename.c_str());
    Shutdown();
    return false;
  }

  // Insert CD, and apply fastboot patch if enabled.
  if (media)
    g_cdrom.InsertMedia(std::move(media));
  if (g_cdrom.HasMedia() &&
      (params.override_fast_boot.has_value() ? params.override_fast_boot.value() : g_settings.bios_patch_fast_boot))
  {
    BIOS::PatchBIOSFastBoot(Bus::g_bios, Bus::BIOS_SIZE, bios_hash);
  }

  // Good to go.
  s_state = State::Running;
  return true;
}

bool Initialize(bool force_software_renderer)
{
  g_ticks_per_second = ScaleTicksToOverclock(MASTER_CLOCK);
  s_max_slice_ticks = ScaleTicksToOverclock(MASTER_CLOCK / 10);
  s_frame_number = 1;

  s_vertical_frequency = 60.0f;

  TimingEvents::Initialize();

  CPU::Initialize();

  if (!Bus::Initialize())
  {
    CPU::Shutdown();
    return false;
  }

  if (!CreateGPU(force_software_renderer ? GPURenderer::Software : g_settings.gpu_renderer))
  {
    Bus::Shutdown();
    CPU::Shutdown();
    return false;
  }

  if (g_settings.gpu_pgxp_enable)
    PGXP::Initialize(true);

  // CPU code cache must happen after GPU, because it might steal our address space.
  CPU::CodeCache::Initialize();

  g_dma.Initialize();
  g_interrupt_controller.Initialize();

  g_cdrom.Initialize();
  g_pad.Initialize();
  g_timers.Initialize();
  g_spu.Initialize();
  g_mdec.Initialize();
  g_sio.Initialize();

  UpdateMemorySaveStateSettings();
  return true;
}

void Shutdown()
{
  if (s_state == State::Shutdown)
    return;

  const GPU::RendererPause pause;

  ClearMemorySaveStates();
  s_rewind_wanted = false;

  g_texture_replacements.Shutdown();

  g_sio.Shutdown();
  g_mdec.Shutdown();
  g_spu.Shutdown();
  g_timers.Shutdown();
  g_pad.Shutdown();
  g_cdrom.Shutdown();
  s_auto_disc_change_pending = false;
  g_gpu.reset();
  g_interrupt_controller.Shutdown();
  g_dma.Shutdown();
  PGXP::Shutdown();
  CPU::CodeCache::Shutdown();
  Bus::Shutdown();
  CPU::Shutdown();
  s_running_game_code.clear();
  s_running_game_path.clear();
  s_running_game_title.clear();
  s_cheat_list.reset();
  s_replaced_cheat_list.reset();
  // Wipe the cheat scratch register file so leftover state from this
  // session can't leak into the next game's cheats. This complements the
  // reset in SetCheatList, which catches the path where a frontend
  // explicitly resets cheats (e.g. ecr_cheat_reset) without
  // tearing the system down first.
  CheatList::ResetSharedScratchRegisters();
  s_state = State::Shutdown;

  g_host_interface->OnRunningGameChanged(s_running_game_path, nullptr, s_running_game_code, s_running_game_title);
}

bool CreateGPU(GPURenderer renderer)
{
  switch (renderer)
  {
    case GPURenderer::HardwareOpenGL:
      g_gpu = GPU::CreateHardwareOpenGLRenderer();
      break;

    case GPURenderer::HardwareVulkan:
      g_gpu = GPU::CreateHardwareVulkanRenderer();
      break;

    case GPURenderer::Software:
    default:
      g_gpu = GPU::CreateSoftwareRenderer();
      break;
  }

  if (!g_gpu || !g_gpu->Initialize(g_host_interface->GetDisplay()))
  {
    Log_ErrorPrintf("Failed to initialize %s renderer, falling back to software renderer",
                    Settings::GetRendererName(renderer));
    g_host_interface->AddFormattedOSDMessage(
      30.0f,
      g_host_interface->TranslateString("OSDMessage",
                                        "Failed to initialize %s renderer, falling back to software renderer."),
      Settings::GetRendererName(renderer));
    g_gpu.reset();
    g_gpu = GPU::CreateSoftwareRenderer();
    if (!g_gpu->Initialize(g_host_interface->GetDisplay()))
      return false;
  }

  return true;
}

bool DoState(StateWrapper& sw, HostDisplayTexture** host_texture, bool update_display, bool is_memory_state,
             bool preserve_code_cache, bool keep_memory_cards)
{
  if (!sw.DoMarker("System"))
    return false;

  sw.Do(&s_region);
  sw.Do(&s_frame_number);
  sw.Do(&s_internal_frame_number);

  if (!sw.DoMarker("CPU") || !CPU::DoState(sw))
    return false;

  const bool keep_code_cache = is_memory_state || preserve_code_cache;
  if (sw.IsReading() && !keep_code_cache)
    CPU::CodeCache::Flush();

  if (!sw.DoMarker("Bus") || !Bus::DoState(sw, keep_code_cache))
    return false;

  // Bus::DoState has restored the RAM size by now, so the PGXP mirror is sized
  // to match the state being loaded.
  if (sw.GetVersion() >= 56)
  {
    if (!(is_memory_state ? PGXP::DoMemoryState(sw) : PGXP::DoState(sw)))
      return false;
  }
  else if (sw.IsReading() && g_settings.gpu_pgxp_enable)
  {
    // Older states have no precision data.
    PGXP::OnStateWithoutPGXPLoaded();
  }

  if (!sw.DoMarker("DMA") || !g_dma.DoState(sw))
    return false;

  if (!sw.DoMarker("InterruptController") || !g_interrupt_controller.DoState(sw))
    return false;

  g_gpu->RestoreGraphicsAPIState();
  const bool gpu_result = sw.DoMarker("GPU") && g_gpu->DoState(sw, host_texture, update_display);
  g_gpu->ResetGraphicsAPIState();
  if (!gpu_result)
    return false;

  if (!sw.DoMarker("CDROM") || !g_cdrom.DoState(sw))
    return false;

  if (!sw.DoMarker("Pad") || !g_pad.DoState(sw, is_memory_state && !keep_memory_cards))
    return false;

  if (!sw.DoMarker("Timers") || !g_timers.DoState(sw))
    return false;

  if (!sw.DoMarker("SPU") || !g_spu.DoState(sw))
    return false;

  if (!sw.DoMarker("MDEC") || !g_mdec.DoState(sw))
    return false;

  if (!sw.DoMarker("SIO") || !g_sio.DoState(sw))
    return false;

  if (!sw.DoMarker("Events") || !TimingEvents::DoState(sw))
    return false;

  if (!sw.DoMarker("Overclock"))
    return false;

  bool cpu_overclock_active = g_settings.cpu_overclock_active;
  uint32_t cpu_overclock_numerator = g_settings.cpu_overclock_numerator;
  uint32_t cpu_overclock_denominator = g_settings.cpu_overclock_denominator;
  sw.Do(&cpu_overclock_active);
  sw.Do(&cpu_overclock_numerator);
  sw.Do(&cpu_overclock_denominator);

  if (sw.IsReading() && (cpu_overclock_active != g_settings.cpu_overclock_active ||
                         (cpu_overclock_active && (g_settings.cpu_overclock_numerator != cpu_overclock_numerator ||
                                                   g_settings.cpu_overclock_denominator != cpu_overclock_denominator))))
  {
    UpdateOverclock();
  }

  return !sw.HasError();
}

void Reset()
{
  if (IsShutdown())
    return;

  g_gpu->RestoreGraphicsAPIState();

  // The clock goes first, as the devices take times from it. The CPU follows the bus, as it fetches its first
  // instruction with the BIOS timing.
  TimingEvents::Reset();
  CPU::CodeCache::Flush();
  if (g_settings.gpu_pgxp_enable)
    PGXP::Initialize(true);

  Bus::Reset();
  CPU::Reset();
  g_dma.Reset();
  g_interrupt_controller.Reset();
  g_gpu->Reset(true);
  g_cdrom.Reset();
  g_pad.Reset();
  g_timers.Reset();
  g_spu.Reset();
  g_mdec.Reset();
  g_sio.Reset();
  s_frame_number = 1;
  s_internal_frame_number = 0;

  g_gpu->ResetGraphicsAPIState();
}

static constexpr uint32_t SAVE_STATE_COMPRESSION_TYPE_NONE = 0;
static constexpr uint32_t SAVE_STATE_COMPRESSION_TYPE_DEFLATE = 1;

static bool CompressStateData(const uint8_t* uncompressed_data, uint32_t uncompressed_size,
                              SaveStateCompressionMode mode, std::vector<uint8_t>* out_data)
{
  if (mode == SaveStateCompressionMode::Uncompressed)
  {
    out_data->assign(uncompressed_data, uncompressed_data + uncompressed_size);
    return true;
  }

  if (mode >= SaveStateCompressionMode::DeflateLow && mode <= SaveStateCompressionMode::DeflateHigh)
  {
    const int level = (mode == SaveStateCompressionMode::DeflateLow) ?
                        1 :
                        ((mode == SaveStateCompressionMode::DeflateHigh) ? 9 : MZ_DEFAULT_COMPRESSION);
    mz_ulong compressed_size = mz_compressBound(uncompressed_size);
    out_data->resize(compressed_size);
    const int result = mz_compress2(out_data->data(), &compressed_size, uncompressed_data, uncompressed_size, level);
    if (result != MZ_OK)
    {
      Log_ErrorPrintf("mz_compress2() failed: %d", result);
      return false;
    }

    out_data->resize(compressed_size);
    return true;
  }

  Log_ErrorPrintf("Unknown save state compression mode %u", static_cast<uint32_t>(mode));
  return false;
}

static bool DecompressStateData(const uint8_t* compressed_data, uint32_t compressed_size, uint32_t uncompressed_size,
                                uint32_t compression_type, std::vector<uint8_t>* out_data)
{
  if (uncompressed_size == 0 || uncompressed_size > MAX_SAVE_STATE_SIZE)
  {
    g_host_interface->ReportFormattedError("Invalid save state data size %u", uncompressed_size);
    return false;
  }

  out_data->resize(uncompressed_size);

  if (compression_type == SAVE_STATE_COMPRESSION_TYPE_NONE)
  {
    if (compressed_size != uncompressed_size)
      return false;

    std::memcpy(out_data->data(), compressed_data, uncompressed_size);
    return true;
  }

  if (compression_type == SAVE_STATE_COMPRESSION_TYPE_DEFLATE)
  {
    if (compressed_size == 0 || compressed_size > MAX_SAVE_STATE_SIZE)
      return false;

    mz_ulong destination_length = uncompressed_size;
    const int result = mz_uncompress(out_data->data(), &destination_length, compressed_data, compressed_size);
    if (result != MZ_OK || destination_length != uncompressed_size)
    {
      g_host_interface->ReportFormattedError("Failed to decompress save state data: %d", result);
      return false;
    }

    return true;
  }

  g_host_interface->ReportFormattedError("Unknown save state compression type %u", compression_type);
  return false;
}

bool LoadState(ByteStream* state, bool preserve_code_cache, bool restore_on_failure)
{
  if (IsShutdown())
    return false;

  if (!restore_on_failure)
    return DoLoadState(state, false, false, preserve_code_cache);

  /* A state rejected part way through leaves the sections before it loaded and the failing one half
   * loaded; save the running state first so a failed load leaves it untouched. */
  static constexpr uint32_t BACKUP_INITIAL_SIZE = 8 * 1024 * 1024;
  std::unique_ptr<GrowableMemoryByteStream> backup =
    ByteStream_CreateGrowableMemoryStream(nullptr, BACKUP_INITIAL_SIZE);
  const bool have_backup = backup && DoSaveState(backup.get(), SaveStateCompressionMode::Uncompressed);

  if (DoLoadState(state, false, false, preserve_code_cache))
    return true;

  Log_ErrorPrintf("Save state rejected, restoring the running state");
  if (!have_backup || !backup->SeekAbsolute(0) || !DoLoadState(backup.get(), false, false, false))
    Reset();
  return false;
}

bool DoLoadState(ByteStream* state, bool force_software_renderer, bool update_display, bool preserve_code_cache)
{
  SAVE_STATE_HEADER header;
  if (!state->Read2(&header, sizeof(header)))
    return false;

  if (header.magic != SAVE_STATE_MAGIC)
    return false;

  if (header.version < SAVE_STATE_MINIMUM_VERSION)
  {
    g_host_interface->ReportFormattedError(
      g_host_interface->TranslateString("System",
                                        "Save state is incompatible: minimum version is %u but state is version %u."),
      SAVE_STATE_MINIMUM_VERSION, header.version);
    return false;
  }

  if (header.version > SAVE_STATE_VERSION)
  {
    g_host_interface->ReportFormattedError(
      g_host_interface->TranslateString("System",
                                        "Save state is incompatible: maximum version is %u but state is version %u."),
      SAVE_STATE_VERSION, header.version);
    return false;
  }

  Common::Error error;
  std::string media_filename;
  std::unique_ptr<CDImage> media;
  if (header.media_filename_length > 0)
  {
    if (header.media_filename_length > state->GetSize())
      return false;

    media_filename.resize(header.media_filename_length);
    if (!state->SeekAbsolute(header.offset_to_media_filename) ||
        !state->Read2(media_filename.data(), header.media_filename_length))
    {
      return false;
    }

    if (g_cdrom.HasMedia() && g_cdrom.GetMediaFileName() == media_filename)
    {
      Log_InfoPrintf("Re-using same media '%s'", media_filename.c_str());
      media = g_cdrom.RemoveMedia(false);
    }
    else
    {
      /* The path comes from the state file; only open content the frontend gave us. */
      if (media_filename.find('\0') == std::string::npos && g_host_interface->IsKnownMediaPath(media_filename))
        media = OpenCDImage(media_filename.c_str(), &error, false, ShouldCheckForImagePatches());
      else
        error.SetMessage("not part of the loaded content");

      if (media)
      {
        g_cdrom.RemoveMedia(false);
      }
      else
      {
        // The game could have been moved. On the disc of another one the state wouldn't find its files.
        const std::string_view state_code(header.game_code, strnlen(header.game_code, sizeof(header.game_code)));
        const bool same_game = state_code.empty() || s_running_game_code.empty() || state_code == s_running_game_code;
        if (!g_cdrom.HasMedia() || !same_game)
        {
          g_host_interface->ReportFormattedError(
            g_host_interface->TranslateString("System", "Failed to open CD image '%s' used by save state: %s."),
            media_filename.c_str(), error.GetCodeAndMessage().GetCharArray());
          return false;
        }

        media = g_cdrom.RemoveMedia(false);
        Log_InfoPrintf("Failed to open CD image from save state '%s': %s. Using existing image '%s'.",
                       media_filename.c_str(), error.GetCodeAndMessage().GetCharArray(), media->GetFileName().c_str());
        media_filename = media->GetFileName();
      }
    }
  }

  UpdateRunningGame(media_filename.c_str(), media.get());

  if (media && header.version >= 51)
  {
    const uint32_t num_subimages = media->HasSubImages() ? media->GetSubImageCount() : 1;
    if (header.media_subimage_index >= num_subimages ||
        (media->HasSubImages() && media->GetCurrentSubImage() != header.media_subimage_index &&
         !media->SwitchSubImage(header.media_subimage_index, &error)))
    {
      g_host_interface->ReportFormattedError(
        g_host_interface->TranslateString("System",
                                          "Failed to switch to subimage %u in CD image '%s' used by save state: %s."),
        header.media_subimage_index + 1u, media_filename.c_str(), error.GetCodeAndMessage().GetCharArray());
      if (s_state != State::Starting)
        g_cdrom.InsertMedia(std::move(media));
      return false;
    }
    else
    {
      Log_InfoPrintf("Switched to subimage %u in '%s'", header.media_subimage_index, media_filename.c_str());
    }
  }

  ClearMemorySaveStates();

  if (s_state == State::Starting)
  {
    if (!Initialize(force_software_renderer))
      return false;

    if (media)
      g_cdrom.InsertMedia(std::move(media));

    UpdateControllers();
    UpdateMemoryCardTypes();
    UpdateMultitaps();
    Reset();
  }
  else
  {
    g_cdrom.Reset();
    if (media)
      g_cdrom.InsertMedia(std::move(media));
    else
      g_cdrom.RemoveMedia(false);

    // ensure the correct card is loaded
    if (g_settings.HasAnyPerGameMemoryCards())
      UpdatePerGameMemoryCards();
  }

  if (!state->SeekAbsolute(header.offset_to_data))
    return false;

  const uint32_t compressed_size = (header.data_compression_type == SAVE_STATE_COMPRESSION_TYPE_NONE) ?
                                     header.data_uncompressed_size :
                                     header.data_compressed_size;
  if (compressed_size == 0 || compressed_size > MAX_SAVE_STATE_SIZE)
  {
    g_host_interface->ReportFormattedError("Invalid save state data size %u", compressed_size);
    return false;
  }

  std::vector<uint8_t> compressed_data(compressed_size);
  if (!state->Read2(compressed_data.data(), compressed_size))
    return false;

  std::vector<uint8_t> uncompressed_data;
  if (!DecompressStateData(compressed_data.data(), compressed_size, header.data_uncompressed_size,
                           header.data_compression_type, &uncompressed_data))
  {
    return false;
  }

  ReadOnlyMemoryByteStream data_stream(uncompressed_data.data(), static_cast<uint32_t>(uncompressed_data.size()));
  StateWrapper sw(&data_stream, StateWrapper::Mode::Read, header.version);
  // A serialized frontend state always has the persistent layout. Retaining
  // compiled CPU blocks is independent of the internal runahead stream format.
  if (!DoState(sw, nullptr, update_display, false, preserve_code_cache))
    return false;

  if (s_state == State::Starting)
    s_state = State::Running;

  return true;
}

bool SaveState(ByteStream* state)
{
  return DoSaveState(state, g_settings.save_state_compression);
}

bool DoSaveState(ByteStream* state, SaveStateCompressionMode compression)
{
  if (IsShutdown())
    return false;

  SAVE_STATE_HEADER header = {};

  const uint64_t header_position = state->GetPosition();
  if (!state->Write2(&header, sizeof(header)))
    return false;

  // fill in header
  header.magic = SAVE_STATE_MAGIC;
  header.version = SAVE_STATE_VERSION;
  strlcpy(header.title, s_running_game_title.c_str(), sizeof(header.title));
  strlcpy(header.game_code, s_running_game_code.c_str(), sizeof(header.game_code));

  if (g_cdrom.HasMedia())
  {
    const std::string& media_filename = g_cdrom.GetMediaFileName();
    header.offset_to_media_filename = static_cast<uint32_t>(state->GetPosition());
    header.media_filename_length = static_cast<uint32_t>(media_filename.length());
    header.media_subimage_index = g_cdrom.GetMedia()->HasSubImages() ? g_cdrom.GetMedia()->GetCurrentSubImage() : 0;
    if (!media_filename.empty() && !state->Write2(media_filename.data(), header.media_filename_length))
      return false;
  }

  // write data
  {
    header.offset_to_data = static_cast<uint32_t>(state->GetPosition());

    g_gpu->RestoreGraphicsAPIState();

    // Not cleared: this is the largest size there may be, and a state takes a few megabytes of it.
    const std::unique_ptr<uint8_t[]> uncompressed_data(new uint8_t[MAX_SAVE_STATE_SIZE]);
    MemoryByteStream data_stream(uncompressed_data.get(), MAX_SAVE_STATE_SIZE);
    StateWrapper sw(&data_stream, StateWrapper::Mode::Write, SAVE_STATE_VERSION);
    const bool result = DoState(sw, nullptr, false, false);

    g_gpu->ResetGraphicsAPIState();

    if (!result)
      return false;

    const uint32_t uncompressed_size = static_cast<uint32_t>(data_stream.GetPosition());
    const uint8_t* write_data = uncompressed_data.get();
    uint32_t write_size = uncompressed_size;
    header.data_compression_type = SAVE_STATE_COMPRESSION_TYPE_NONE;
    header.data_compressed_size = uncompressed_size;
    header.data_uncompressed_size = uncompressed_size;

    std::vector<uint8_t> compressed_data;
    if (compression != SaveStateCompressionMode::Uncompressed)
    {
      if (!CompressStateData(uncompressed_data.get(), uncompressed_size, compression, &compressed_data))
        return false;

      // Only use the compressed payload if it actually makes the state smaller.
      if (compressed_data.size() < uncompressed_size)
      {
        write_data = compressed_data.data();
        write_size = static_cast<uint32_t>(compressed_data.size());
        header.data_compression_type = SAVE_STATE_COMPRESSION_TYPE_DEFLATE;
        header.data_compressed_size = write_size;
      }
    }

    if (!state->Write2(write_data, write_size))
      return false;

    Log_InfoPrintf("Save state data compression: %u => %u bytes", uncompressed_size, write_size);
  }

  // re-write header
  const uint64_t end_position = state->GetPosition();
  if (!state->SeekAbsolute(header_position) || !state->Write2(&header, sizeof(header)) ||
      !state->SeekAbsolute(end_position))
  {
    return false;
  }

  return true;
}

void DoRunFrame()
{
  g_gpu->RestoreGraphicsAPIState();

  if (CPU::g_state.use_debug_dispatcher)
  {
    CPU::ExecuteDebug();
  }
  else
  {
    switch (g_settings.cpu_execution_mode)
    {
      case CPUExecutionMode::Recompiler:
        CPU::CodeCache::ExecuteRecompiler();
        break;

      case CPUExecutionMode::CachedInterpreter:
        CPU::CodeCache::Execute();
        break;

      case CPUExecutionMode::Interpreter:
      default:
        CPU::Execute();
        break;
    }
  }

  // Generate any pending samples from the SPU before sleeping, this way we reduce the chances of underruns.
  g_spu.GeneratePendingSamples();

  if (s_cheat_list)
    s_cheat_list->Apply();

  g_gpu->ResetGraphicsAPIState();
}

static void UpdateLoading()
{
  // Files are often read one by one, with some work in between.
  static constexpr uint32_t MIN_STILL_FRAMES = 10;
  static constexpr uint32_t MAX_FRAMES_BETWEEN_READS = 30;

  if (!g_settings.cdrom_fast_loading)
  {
    s_still_frames = 0;
    s_loading = false;
    return;
  }

  // A still picture with music or speech from the disc is not loading.
  const bool changed = g_gpu->TakePictureChanged() || g_cdrom.IsPlayingAudio();
  s_still_frames = changed ? 0 : std::min(s_still_frames + 1, MIN_STILL_FRAMES);
  s_frames_since_read = g_cdrom.IsReadingFiles() ? 0 : std::min(s_frames_since_read + 1, MAX_FRAMES_BETWEEN_READS);
  s_loading = (s_still_frames == MIN_STILL_FRAMES && s_frames_since_read < MAX_FRAMES_BETWEEN_READS);
}

bool IsLoading()
{
  return s_loading;
}

void RunFrame()
{
  const bool rewind = s_rewind_wanted.load(std::memory_order_relaxed);
  if (rewind != s_rewinding)
  {
    s_rewinding = rewind;
    s_rewind_frame = 0;
    s_loading = false;
  }
  if (rewind)
  {
    RunRewindFrame();
    return;
  }

  if (s_replaced_cheat_list)
  {
    // The states from before would bring the codes back.
    if (s_replaced_cheat_list->RestoreCodesMissingFrom(s_cheat_list.get()))
      ClearMemorySaveStates();
    s_replaced_cheat_list.reset();
  }

  if (s_runahead_frames > 0)
  {
    DoRunahead();
    g_gpu->ForgetNewPicture();
  }

  DoRunFrame();
  s_game_picture_count += static_cast<uint32_t>(g_gpu->TakeNewPicture());
  DEBUG_STATS_END_FRAME();
  UpdateLoading();
  if (g_settings.rewind_enable)
    SaveRewindState();

  // Deferred so the CDROM command that requested the change has fully
  // completed before the media is swapped.
  if (s_auto_disc_change_pending)
  {
    s_auto_disc_change_pending = false;
    SwitchToNextDisc();
  }
}

uint32_t GetGamePictureCount()
{
  return s_game_picture_count;
}

void SetVerticalFrequency(float frequency)
{
  s_vertical_frequency = frequency;
}

// PSYQ debug executables ("CPE") are chunked images: a magic word followed by
// load/register/control records. The container predates PS-EXE and is used by
// some development builds, so we parse it here to boot such files the same way
// as regular executables.
static constexpr uint32_t CPE_MAGIC = 0x01455043;

static bool ReadCPEField(const std::vector<uint8_t>& data, size_t& offset, void* out, size_t count)
{
  if (offset + count > data.size())
    return false;

  std::memcpy(out, data.data() + offset, count);
  offset += count;
  return true;
}

// Writes an arbitrary byte run to emulated RAM. Whole words go through the
// normal safe path; a trailing partial word preserves the untouched bytes.
static bool WriteCPEImage(uint32_t address, const uint8_t* bytes, uint32_t count)
{
  uint32_t written = 0;
  while (written < count)
  {
    const uint32_t remaining = count - written;
    if (remaining >= sizeof(uint32_t))
    {
      uint32_t word;
      std::memcpy(&word, bytes + written, sizeof(word));
      if (!CPU::SafeWriteMemoryWord(address + written, word))
        return false;

      written += sizeof(uint32_t);
      continue;
    }

    uint32_t word = 0;
    CPU::SafeReadMemoryWord(address + written, &word);
    for (uint32_t i = 0; i < remaining; i++)
      word = (word & ~(UINT32_C(0xFF) << (i * 8))) | (static_cast<uint32_t>(bytes[written + i]) << (i * 8));

    if (!CPU::SafeWriteMemoryWord(address + written, word))
      return false;

    written += remaining;
  }

  return true;
}

// Injects a CPE image and reports the register state it asks for. Only the
// registers the BIOS handoff can restore (PC, GP, SP, FP) are captured; the
// rest are skipped because the program initializes them itself.
static bool LoadCPEToRAM(const char* filename, uint32_t* out_pc, uint32_t* out_gp, uint32_t* out_sp,
                         uint32_t* out_fp)
{
  RFILE* fp = FileSystem::OpenRFile(filename, "rb");
  if (!fp)
  {
    Log_ErrorPrintf("Failed to open CPE file '%s'", filename);
    return false;
  }

  rfseek(fp, 0, SEEK_END);
  const long file_size = rftell(fp);
  rfseek(fp, 0, SEEK_SET);
  if (file_size < 8)
  {
    rfclose(fp);
    return false;
  }

  std::vector<uint8_t> data(static_cast<size_t>(file_size));
  if (rfread(data.data(), data.size(), 1, fp) != 1)
  {
    rfclose(fp);
    return false;
  }
  rfclose(fp);

  size_t offset = 0;
  uint32_t magic = 0;
  if (!ReadCPEField(data, offset, &magic, sizeof(magic)) || magic != CPE_MAGIC)
    return false;

  bool reached_end = false;
  while (offset < data.size())
  {
    uint8_t chunk = 0;
    if (!ReadCPEField(data, offset, &chunk, sizeof(chunk)))
      return false;

    // Record 0 closes the stream; the boot parameters are already captured.
    if (chunk == 0x00)
    {
      reached_end = true;
      break;
    }

    switch (chunk)
    {
      case 0x01: // Image load: address, byte count, payload.
      {
        uint32_t address = 0, count = 0;
        if (!ReadCPEField(data, offset, &address, sizeof(address)) ||
            !ReadCPEField(data, offset, &count, sizeof(count)) || offset + count > data.size())
          return false;
        if (count > 0 && !WriteCPEImage(address, data.data() + offset, count))
        {
          Log_ErrorPrintf("Failed to load %u bytes at 0x%08X from CPE '%s'", count, address, filename);
          return false;
        }
        offset += count;
      }
      break;

      case 0x02: // Run address; the register record below is authoritative.
      {
        uint32_t run_address = 0;
        if (!ReadCPEField(data, offset, &run_address, sizeof(run_address)))
          return false;
      }
      break;

      case 0x03: // 32-bit register write.
      case 0x04: // 16-bit register write.
      case 0x05: // 8-bit register write.
      case 0x06: // 24-bit register write.
      {
        uint16_t reg = 0;
        uint32_t value = 0;
        if (!ReadCPEField(data, offset, &reg, sizeof(reg)))
          return false;
        if (chunk == 0x03)
        {
          if (!ReadCPEField(data, offset, &value, sizeof(value)))
            return false;
        }
        else if (chunk == 0x04)
        {
          uint16_t half = 0;
          if (!ReadCPEField(data, offset, &half, sizeof(half)))
            return false;
          value = half;
        }
        else if (chunk == 0x05)
        {
          uint8_t byte = 0;
          if (!ReadCPEField(data, offset, &byte, sizeof(byte)))
            return false;
          value = byte;
        }
        else
        {
          uint16_t low = 0;
          uint8_t high = 0;
          if (!ReadCPEField(data, offset, &low, sizeof(low)) || !ReadCPEField(data, offset, &high, sizeof(high)))
            return false;
          value = static_cast<uint32_t>(low) | (static_cast<uint32_t>(high) << 16);
        }

        // 0x90 is the pseudo-register carrying the entry point.
        if (reg == 0x90)
          *out_pc = value;
        else if (reg == 28)
          *out_gp = value;
        else if (reg == 29)
          *out_sp = value;
        else if (reg == 30)
          *out_fp = value;
      }
      break;

      case 0x07: // Workspace selector; meaningless for a direct boot.
      {
        uint32_t workspace = 0;
        if (!ReadCPEField(data, offset, &workspace, sizeof(workspace)))
          return false;
      }
      break;

      case 0x08: // Debugger unit selector.
      {
        uint8_t unit = 0;
        if (!ReadCPEField(data, offset, &unit, sizeof(unit)))
          return false;
      }
      break;

      default:
        Log_ErrorPrintf("Unknown CPE record 0x%02X in '%s'", chunk, filename);
        return false;
    }
  }

  return reached_end;
}

static bool LoadEXEToRAM(const char* filename, bool patch_bios)
{
  RFILE* fp = FileSystem::OpenRFile(filename, "rb");
  if (!fp)
  {
    Log_ErrorPrintf("Failed to open exe file '%s'", filename);
    return false;
  }

  rfseek(fp, 0, SEEK_END);
  const uint32_t file_size = static_cast<uint32_t>(rftell(fp));
  rfseek(fp, 0, SEEK_SET);

  // A CPE container starts with its own magic instead of the PS-EXE header.
  uint32_t first_word = 0;
  if (rfread(&first_word, sizeof(first_word), 1, fp) == 1 && first_word == CPE_MAGIC)
  {
    rfclose(fp);
    uint32_t cpe_pc = 0, cpe_gp = 0, cpe_sp = 0, cpe_fp = 0;
    if (!LoadCPEToRAM(filename, &cpe_pc, &cpe_gp, &cpe_sp, &cpe_fp))
    {
      Log_ErrorPrintf("'%s' is not a valid CPE image", filename);
      return false;
    }
    if (cpe_pc == 0)
    {
      Log_ErrorPrintf("CPE image '%s' does not set an entry point", filename);
      return false;
    }

    Log_InfoPrintf("Loaded CPE image '%s' entry=0x%08X", filename, cpe_pc);
    return BIOS::PatchBIOSForEXE(Bus::g_bios, Bus::BIOS_SIZE, cpe_pc, cpe_gp, cpe_sp, cpe_fp);
  }

  rfseek(fp, 0, SEEK_SET);

  BIOS::PSEXEHeader header;
  if (rfread(&header, sizeof(header), 1, fp) != 1 || !BIOS::IsValidPSExeHeader(header, file_size))
  {
    Log_ErrorPrintf("'%s' is not a valid PS-EXE", filename);
    rfclose(fp);
    return false;
  }

  if (header.memfill_size > 0)
  {
    const uint32_t words_to_write = std::min<uint32_t>(header.memfill_size, Bus::RAM_8MB_SIZE) / 4;
    uint32_t address = header.memfill_start & ~UINT32_C(3);
    for (uint32_t i = 0; i < words_to_write; i++)
    {
      CPU::SafeWriteMemoryWord(address, 0);
      address += sizeof(uint32_t);
    }
  }

  const uint32_t file_data_size = std::min<uint32_t>(file_size - sizeof(BIOS::PSEXEHeader), header.file_size);
  if (file_data_size >= 4)
  {
    std::vector<uint32_t> data_words((file_data_size + 3) / 4);
    if (rfread(data_words.data(), file_data_size, 1, fp) != 1)
    {
      rfclose(fp);
      return false;
    }

    const uint32_t num_words = file_data_size / 4;
    uint32_t address = header.load_address;
    for (uint32_t i = 0; i < num_words; i++)
    {
      CPU::SafeWriteMemoryWord(address, data_words[i]);
      address += sizeof(uint32_t);
    }
  }

  rfclose(fp);

  // patch the BIOS to jump to the executable directly
  const uint32_t r_pc = header.initial_pc;
  const uint32_t r_gp = header.initial_gp;
  const uint32_t r_sp = header.initial_sp_base + header.initial_sp_offset;
  const uint32_t r_fp = header.initial_sp_base + header.initial_sp_offset;
  return BIOS::PatchBIOSForEXE(Bus::g_bios, Bus::BIOS_SIZE, r_pc, r_gp, r_sp, r_fp);
}

bool LoadEXE(const char* filename)
{
  const std::string libps_path(FileSystem::BuildRelativePath(filename, "libps.exe"));
  if (!libps_path.empty() && path_is_valid(libps_path.c_str()) && !LoadEXEToRAM(libps_path.c_str(), false))
  {
    Log_ErrorPrintf("Failed to load libps.exe from '%s'", libps_path.c_str());
    return false;
  }

  return LoadEXEToRAM(filename, true);
}

bool InjectEXEFromBuffer(const void* buffer, uint32_t buffer_size, bool patch_bios)
{
  const uint8_t* buffer_ptr = static_cast<const uint8_t*>(buffer);
  const uint8_t* buffer_end = static_cast<const uint8_t*>(buffer) + buffer_size;

  BIOS::PSEXEHeader header;
  if (buffer_size < sizeof(header))
    return false;

  std::memcpy(&header, buffer_ptr, sizeof(header));
  buffer_ptr += sizeof(header);

  const uint32_t file_size = static_cast<uint32_t>(buffer_end - buffer_ptr);
  if (!BIOS::IsValidPSExeHeader(header, file_size))
    return false;

  if (header.memfill_size > 0)
  {
    const uint32_t words_to_write = std::min<uint32_t>(header.memfill_size, Bus::RAM_8MB_SIZE) / 4;
    uint32_t address = header.memfill_start & ~UINT32_C(3);
    for (uint32_t i = 0; i < words_to_write; i++)
    {
      CPU::SafeWriteMemoryWord(address, 0);
      address += sizeof(uint32_t);
    }
  }

  const uint32_t file_data_size = std::min<uint32_t>(file_size, header.file_size);
  if (file_data_size >= 4)
  {
    std::vector<uint32_t> data_words((file_data_size + 3) / 4);
    std::memcpy(data_words.data(), buffer_ptr, file_data_size);

    const uint32_t num_words = file_data_size / 4;
    uint32_t address = header.load_address;
    for (uint32_t i = 0; i < num_words; i++)
    {
      CPU::SafeWriteMemoryWord(address, data_words[i]);
      address += sizeof(uint32_t);
    }
  }

  // patch the BIOS to jump to the executable directly
  if (patch_bios)
  {
    const uint32_t r_pc = header.initial_pc;
    const uint32_t r_gp = header.initial_gp;
    const uint32_t r_sp = header.initial_sp_base + header.initial_sp_offset;
    const uint32_t r_fp = header.initial_sp_base + header.initial_sp_offset;
    if (!BIOS::PatchBIOSForEXE(Bus::g_bios, Bus::BIOS_SIZE, r_pc, r_gp, r_sp, r_fp))
      return false;
  }

  return true;
}

Controller* GetController(uint32_t slot)
{
  return g_pad.GetController(slot);
}

void UpdateControllers(void)
{
  for (uint32_t i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
  {
    g_pad.SetController(i, nullptr);

    const ControllerType type = g_settings.controller_types[i];
    if (type != ControllerType::None)
    {
      std::unique_ptr<Controller> controller = Controller::Create(type, i);
      if (controller)
      {
        controller->LoadSettings(TinyString::FromFormat("Controller%u", i + 1u));
        g_pad.SetController(i, std::move(controller));
      }
    }
  }
}

void UpdateControllerSettings(void)
{
  for (uint32_t i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
  {
    Controller* controller = g_pad.GetController(i);
    if (controller)
      controller->LoadSettings(TinyString::FromFormat("Controller%u", i + 1u));
  }
}

void ResetControllers()
{
  for (uint32_t i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
  {
    Controller* controller = g_pad.GetController(i);
    if (controller)
      controller->Reset();
  }
}

static std::unique_ptr<MemoryCard> GetMemoryCardForSlot(uint32_t slot, MemoryCardType type)
{
  // Disable memory cards when running PSFs.
  const bool is_running_psf = !s_running_game_path.empty() && IsPsfFileName(s_running_game_path.c_str());
  if (is_running_psf)
    return nullptr;

  switch (type)
  {
    case MemoryCardType::PerGame:
    {
      if (s_running_game_code.empty())
      {
        Log_WarningPrintf("Per-game memory card cannot be used for slot %u as the running "
                          "game has no code. Using shared card instead.", slot + 1u);
        return MemoryCard::Open(g_host_interface->GetSharedMemoryCardPath(slot));
      }
      else
      {
        return MemoryCard::Open(g_host_interface->GetGameMemoryCardPath(s_running_game_code.c_str(), slot));
      }
    }

    case MemoryCardType::PerGameTitle:
    {
      if (s_running_game_title.empty())
      {
        Log_WarningPrintf("Per-game memory card cannot be used for slot %u as the running "
                          "game has no title. Using shared card instead.", slot + 1u);
        return MemoryCard::Open(g_host_interface->GetSharedMemoryCardPath(slot));
      }
      else
      {
        return MemoryCard::Open(g_host_interface->GetGameMemoryCardPath(
          MemoryCard::SanitizeGameTitleForFileName(s_running_game_title).c_str(), slot));
      }
    }

    case MemoryCardType::PerGameFileTitle:
    {
      const std::string display_name(FileSystem::GetDisplayNameFromPath(s_running_game_path));
      const std::string_view file_title(FileSystem::GetFileTitleFromPath(display_name));
      if (file_title.empty())
      {
        Log_WarningPrintf("Per-game memory card cannot be used for slot %u as the running "
                          "game has no path. Using shared card instead.", slot + 1u);
        return MemoryCard::Open(g_host_interface->GetSharedMemoryCardPath(slot));
      }
      else
      {
        return MemoryCard::Open(
          g_host_interface->GetGameMemoryCardPath(MemoryCard::SanitizeGameTitleForFileName(file_title).c_str(), slot));
      }
    }

    case MemoryCardType::Shared:
    {
      if (g_settings.memory_card_paths[slot].empty())
        return MemoryCard::Open(g_host_interface->GetSharedMemoryCardPath(slot));
      else
        return MemoryCard::Open(g_settings.memory_card_paths[slot]);
    }

    case MemoryCardType::NonPersistent:
      return MemoryCard::Create();

    case MemoryCardType::Ecr:
      return MemoryCard::Create();

    case MemoryCardType::None:
    default:
      return nullptr;
  }
}

void UpdateMemoryCardTypes()
{
  for (uint32_t i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
  {
    g_pad.SetMemoryCard(i, nullptr);

    const MemoryCardType type = g_settings.memory_card_types[i];
    std::unique_ptr<MemoryCard> card = GetMemoryCardForSlot(i, type);
    if (card)
      g_pad.SetMemoryCard(i, std::move(card));
  }
}

static void UpdatePerGameMemoryCards()
{
  for (uint32_t i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
  {
    const MemoryCardType type = g_settings.memory_card_types[i];
    if (!Settings::IsPerGameMemoryCardType(type))
      continue;

    g_pad.SetMemoryCard(i, nullptr);

    std::unique_ptr<MemoryCard> card = GetMemoryCardForSlot(i, type);
    if (card)
      g_pad.SetMemoryCard(i, std::move(card));
  }
}

void UpdateMultitaps(void)
{
  switch (g_settings.multitap_mode)
  {
    case MultitapMode::Disabled:
    {
      g_pad.GetMultitap(0)->SetEnable(false, 0);
      g_pad.GetMultitap(1)->SetEnable(false, 0);
    }
    break;

    case MultitapMode::Port1Only:
    {
      g_pad.GetMultitap(0)->SetEnable(true, 0);
      g_pad.GetMultitap(1)->SetEnable(false, 0);
    }
    break;

    case MultitapMode::Port2Only:
    {
      g_pad.GetMultitap(0)->SetEnable(false, 0);
      g_pad.GetMultitap(1)->SetEnable(true, 1);
    }
    break;

    case MultitapMode::BothPorts:
    {
      g_pad.GetMultitap(0)->SetEnable(true, 0);
      g_pad.GetMultitap(1)->SetEnable(true, 4);
    }
    break;
  }
}

bool HasMedia()
{
  return g_cdrom.HasMedia();
}

std::string GetMediaFileName()
{
  if (!g_cdrom.HasMedia())
    return {};

  return g_cdrom.GetMediaFileName();
}

bool InsertMedia(const char* path)
{
  Common::Error error;
  std::unique_ptr<CDImage> image = OpenCDImage(path, &error, false, ShouldCheckForImagePatches());
  if (!image)
  {
    g_host_interface->AddFormattedOSDMessage(
      10.0f, g_host_interface->TranslateString("OSDMessage", "Failed to open disc image '%s': %s."), path,
      error.GetCodeAndMessage().GetCharArray());
    return false;
  }

  UpdateRunningGame(path, image.get());
  g_cdrom.InsertMedia(std::move(image));
  Log_InfoPrintf("Inserted media from %s (%s, %s)", s_running_game_path.c_str(), s_running_game_code.c_str(),
                 s_running_game_title.c_str());
  g_host_interface->AddFormattedOSDMessage(10.0f,
                                           g_host_interface->TranslateString("OSDMessage", "Inserted disc '%s' (%s)."),
                                           s_running_game_title.c_str(), s_running_game_code.c_str());

  if (g_settings.HasAnyPerGameMemoryCards())
  {
    UpdatePerGameMemoryCards();
  }

  ClearMemorySaveStates();
  return true;
}

void RemoveMedia()
{
  g_cdrom.RemoveMedia(false);
  ClearMemorySaveStates();
}

void UpdateRunningGame(const char* path, CDImage* image)
{
  if (s_running_game_path == path)
    return;

  s_running_game_path.clear();
  s_running_game_code.clear();
  s_running_game_title.clear();

  if (path && path[0] != '\0')
  {
    s_running_game_path = path;
    g_host_interface->GetGameInfo(path, image, &s_running_game_code, &s_running_game_title);

    if (image && image->HasSubImages() && g_settings.memory_card_use_playlist_title)
    {
      std::string image_title(image->GetMetadata("title"));
      if (!image_title.empty())
        s_running_game_title = std::move(image_title);
    }
  }

  {
    const GPU::RendererPause pause;
    g_texture_replacements.SetGameID(s_running_game_code);
  }

  g_host_interface->OnRunningGameChanged(s_running_game_path, image, s_running_game_code, s_running_game_title);
}

bool CheckForSBIFile(CDImage* image)
{
  if (s_running_game_code.empty() || !LibcryptGameList::IsLibcryptGameCode(s_running_game_code) || !image ||
      image->HasNonStandardSubchannel())
  {
    return true;
  }

  Log_WarningPrintf("SBI file missing but required for %s (%s)", s_running_game_code.c_str(),
                    s_running_game_title.c_str());

  // The ECR frontend has no synchronous "are you sure?" UI hook,
  // so this used to call ConfirmMessage which is a stub returning
  // false unconditionally - meaning users who explicitly opted in via
  // AllowBootingWithoutSBIFile=true were still blocked from booting.
  // Honour the opt-in instead: emit a long-duration OSD warning and
  // proceed. The off-by-default branch keeps the hard refusal so
  // ordinary users still get the error message about needing the SBI.
  if (g_host_interface->GetBoolSettingValue("CDROM", "AllowBootingWithoutSBIFile", false))
  {
    g_host_interface->AddFormattedOSDMessage(
      30.0f,
      g_host_interface->TranslateString(
        "System",
        "WARNING: Running libcrypt-protected game %s (%s) without an SBI file. The game will likely not "
        "run correctly. See the README for how to add an SBI file."),
      s_running_game_code.c_str(), s_running_game_title.c_str());
    return true;
  }

  g_host_interface->ReportError(SmallString::FromFormat(
    g_host_interface->TranslateString(
      "System", "You are attempting to run a libcrypt protected game without an SBI file:\n\n%s: %s\n\nYour dump is "
                "incomplete, you must add the SBI file to run this game. \n\n"
                "The name of the SBI file must match the name of the disc image."),
    s_running_game_code.c_str(), s_running_game_title.c_str()));
  return false;
}

bool HasMediaSubImages()
{
  const CDImage* cdi = g_cdrom.GetMedia();
  return cdi ? cdi->HasSubImages() : false;
}

uint32_t GetMediaSubImageCount()
{
  const CDImage* cdi = g_cdrom.GetMedia();
  return cdi ? cdi->GetSubImageCount() : 0;
}

uint32_t GetMediaSubImageIndex()
{
  const CDImage* cdi = g_cdrom.GetMedia();
  return cdi ? cdi->GetCurrentSubImage() : 0;
}

std::string GetMediaSubImageTitle(uint32_t index)
{
  const CDImage* cdi = g_cdrom.GetMedia();
  if (!cdi)
    return {};

  return cdi->GetSubImageMetadata(index, "title");
}

std::string GetMediaSubImagePath(uint32_t index)
{
  const CDImage* cdi = g_cdrom.GetMedia();
  if (!cdi)
    return {};

  return cdi->GetSubImageMetadata(index, "file_path");
}

bool SwitchMediaSubImage(uint32_t index)
{
  if (!g_cdrom.HasMedia())
    return false;

  std::unique_ptr<CDImage> image = g_cdrom.RemoveMedia(true);

  Common::Error error;
  if (!image->SwitchSubImage(index, &error))
  {
    g_host_interface->AddFormattedOSDMessage(
      10.0f, g_host_interface->TranslateString("OSDMessage", "Failed to switch to subimage %u in '%s': %s."),
      index + 1u, image->GetFileName().c_str(), error.GetCodeAndMessage().GetCharArray());
    g_cdrom.InsertMedia(std::move(image));
    return false;
  }

  g_host_interface->AddFormattedOSDMessage(
    20.0f, g_host_interface->TranslateString("OSDMessage", "Switched to sub-image %s (%u) in '%s'."),
    image->GetSubImageMetadata(index, "title").c_str(), index + 1u, image->GetMetadata("title").c_str());
  g_cdrom.InsertMedia(std::move(image));

  ClearMemorySaveStates();
  return true;
}

static void SwitchToNextDisc()
{
  if (!HasMediaSubImages())
    return;

  const uint32_t count = GetMediaSubImageCount();
  if (count < 2)
    return;

  SwitchMediaSubImage((GetMediaSubImageIndex() + 1) % count);
}

void QueueAutoDiscChange()
{
  s_auto_disc_change_pending = true;
}

CheatList* GetCheatList()
{
  return s_cheat_list.get();
}

void SetCheatList(std::unique_ptr<CheatList> cheats)
{
  // Reset the shared cheat scratch registers used by D7/51/52 instruction
  // families - the new cheat list (or null, for ecr_cheat_reset) gets
  // its own clean register state rather than inheriting whatever the
  // previous list left behind.
  CheatList::ResetSharedScratchRegisters();

  // The codes may come back in the new list, which is filled one by one after this.
  if (s_cheat_list && !IsShutdown())
  {
    if (s_replaced_cheat_list)
      s_replaced_cheat_list->Append(std::move(*s_cheat_list));
    else
      s_replaced_cheat_list = std::move(s_cheat_list);
  }
  s_cheat_list = std::move(cheats);
}

void ClearMemorySaveStates()
{
  s_runahead_states.clear();
  s_rewind_states.clear();
  s_rewind_frame = 0;
}

void UpdateMemorySaveStateSettings()
{
  ClearMemorySaveStates();

  s_runahead_frames = g_settings.runahead_frames;
  s_runahead_replay_pending = false;
  if (s_runahead_frames > 0)
  {
    Log_InfoPrintf("Runahead is active with %u frames", s_runahead_frames);
    // The replay path used to allocate a separate NullAudioStream and
    // pointer-swap it onto the SPU; that has been replaced with a
    // SetSilentMode toggle on the host's existing audio stream
    // (see DoRunahead) so the indirection and the second instance go
    // away.
  }
}

bool LoadMemoryState(const MemorySaveState& mss, bool keep_memory_cards)
{
  mss.state_stream->SeekAbsolute(0);

  StateWrapper sw(mss.state_stream.get(), StateWrapper::Mode::Read, SAVE_STATE_VERSION);
  HostDisplayTexture* host_texture = mss.vram_texture.get();
  if (!DoState(sw, &host_texture, true, true, false, keep_memory_cards))
  {
    g_host_interface->ReportError("Failed to load memory save state, resetting.");
    Reset();
    return false;
  }

  return true;
}

bool SaveMemoryState(MemorySaveState* mss)
{
  if (!mss->state_stream)
    mss->state_stream = std::make_unique<GrowableMemoryByteStream>(nullptr, MAX_MEMORY_SAVE_STATE_SIZE);
  else
    mss->state_stream->SeekAbsolute(0);

  HostDisplayTexture* host_texture = mss->vram_texture.release();
  StateWrapper sw(mss->state_stream.get(), StateWrapper::Mode::Write, SAVE_STATE_VERSION);
  if (!DoState(sw, &host_texture, false, true))
  {
    Log_ErrorPrint("Failed to create runahead memory state.");
    mss->vram_texture.reset(host_texture);
    return false;
  }

  mss->vram_texture.reset(host_texture);
  return true;
}

void SaveRunaheadState()
{
  // try to reuse the frontmost slot
  MemorySaveState mss;
  while (s_runahead_states.size() >= s_runahead_frames)
  {
    mss = std::move(s_runahead_states.front());
    s_runahead_states.pop_front();
  }

  if (!SaveMemoryState(&mss))
  {
    Log_ErrorPrint("Failed to save runahead state.");
    return;
  }

  s_runahead_states.push_back(std::move(mss));
}

void DoRunahead()
{
  if (s_runahead_replay_pending)
  {
    DEBUG_COUNT(RunaheadReplays);

    // we need to replay and catch up - load the state,
    s_runahead_replay_pending = false;
    if (s_runahead_states.empty() || !LoadMemoryState(s_runahead_states.front()))
    {
      s_runahead_states.clear();
      return;
    }

    // and throw away all the states, forcing us to catch up below
    // TODO: can we leave one frame here and run, avoiding the extra save?
    s_runahead_states.clear();

  }

  // run the frames with no audio
  int32_t frames_to_run = static_cast<int32_t>(s_runahead_frames) - static_cast<int32_t>(s_runahead_states.size());
  if (frames_to_run > 0)
  {
    // Switch the host audio stream into silent mode for the replay
    // window: the SPU keeps producing samples for state correctness,
    // but the FIFO is drained inside EndWrite so nothing reaches the
    // ECR frontend and back-pressure does not build up. This
    // replaces the previous pointer-swap-to-NullAudioStream pattern.
    LibecrAudioStream* const audio_stream = g_host_interface->GetAudioStream();
    g_spu.FinishPendingSamples();
    audio_stream->SetSilentMode(true);

    while (frames_to_run > 0)
    {
      DoRunFrame();
      SaveRunaheadState();
      frames_to_run--;
    }

    g_spu.FinishPendingSamples();
    audio_stream->SetSilentMode(false);
  }
  else
  {
    // save this frame
    SaveRunaheadState();
  }
}

void SetRunaheadReplayFlag()
{
  if (s_runahead_frames == 0 || s_runahead_states.empty())
    return;

  s_runahead_replay_pending = true;
}

static uint64_t GetMemorySize(const MemorySaveState& mss)
{
  const HostDisplayTexture* const tex = mss.vram_texture.get();
  return mss.state_stream->GetPosition() +
         (tex ? (static_cast<uint64_t>(tex->GetWidth()) * tex->GetHeight() * tex->GetSamples() * sizeof(uint32_t)) : 0u);
}

void SaveRewindState()
{
  // About 20 seconds, or less if the states are large.
  static constexpr uint32_t FRAMES_BETWEEN_STATES = 30;
  static constexpr size_t MAX_STATES = 40;
  static constexpr uint64_t MAX_SIZE = 256u * 1024u * 1024u;

  if (++s_rewind_frame < FRAMES_BETWEEN_STATES)
    return;
  s_rewind_frame = 0;

  uint64_t size = 0;
  for (const MemorySaveState& mss : s_rewind_states)
    size += GetMemorySize(mss);

  // The memory of the oldest one is used again.
  MemorySaveState mss;
  while (!s_rewind_states.empty() &&
         (s_rewind_states.size() >= MAX_STATES || size + size / s_rewind_states.size() > MAX_SIZE))
  {
    mss = std::move(s_rewind_states.front());
    s_rewind_states.pop_front();
    size -= GetMemorySize(mss);
  }

  g_gpu->SetSmallStates(true);
  if (SaveMemoryState(&mss))
    s_rewind_states.push_back(std::move(mss));
  g_gpu->SetSmallStates(false);
}

// While rewinding, a state is loaded every few frames, five times as fast as they were saved. The small states have the
// picture in the resolution of the console, so the game first draws it again.
static constexpr uint32_t REWIND_FRAMES_PER_STATE = 6;
static constexpr uint32_t REWIND_FRAMES_TO_DRAW = 4;

void RunRewindFrame()
{
  const uint32_t frame = s_rewind_frame;
  s_rewind_frame = (frame + 1) % REWIND_FRAMES_PER_STATE;
  if (s_rewind_states.empty())
    return;

  if (frame == 0)
  {
    s_runahead_states.clear();
    s_runahead_replay_pending = false;

    // What the game has saved since then stays on the memory card.
    g_gpu->SetSmallStates(true);
    const bool loaded = LoadMemoryState(s_rewind_states.back(), true);
    g_gpu->SetSmallStates(false);
    if (!loaded)
    {
      s_rewind_states.clear();
      return;
    }

    // The oldest one is where rewinding ends.
    if (s_rewind_states.size() > 1)
      s_rewind_states.pop_back();
  }

  if (frame < REWIND_FRAMES_TO_DRAW)
  {
    LibecrAudioStream* const audio_stream = g_host_interface->GetAudioStream();
    g_spu.FinishPendingSamples();
    audio_stream->SetSilentMode(true);
    DoRunFrame();
    g_spu.FinishPendingSamples();
    audio_stream->SetSilentMode(false);
  }
}

bool SetRewinding(bool enabled)
{
  const bool possible = g_settings.rewind_enable;
  s_rewind_wanted.store(enabled && possible, std::memory_order_relaxed);
  return possible;
}

bool HasPictureToShow()
{
  return !s_rewinding || s_rewind_frame == REWIND_FRAMES_TO_DRAW;
}

} // namespace System
