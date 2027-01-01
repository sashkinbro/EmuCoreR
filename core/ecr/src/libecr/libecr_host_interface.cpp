#include "common/cd_image/cd_image.h"
#include "common/io/byte_stream.h"
#include "common/io/file_system.h"
#include "common/util/error.h"
#include "common/util/log.h"
#include "common/util/make_array.h"
#include "common/util/string_util.h"
#include "core/cdrom/cdrom.h"
#include "core/gpu/gpu.h"
#include "core/gpu/gpu_backend.h"
#include "core/gpu/hw/gpu_hw_opengl.h"
#include "core/gpu/hw/gpu_hw_vulkan.h"
#include "core/gpu/texture_replacements.h"
#include "core/input/analog_controller.h"
#include "core/input/analog_joystick.h"
#include "core/input/digital_controller.h"
#include "core/input/namco_guncon.h"
#include "core/input/negcon.h"
#include "core/input/negcon_rumble.h"
#include "core/input/pad.h"
#include "core/input/playstation_mouse.h"
#include "core/spu/spu.h"
#include "core/system/bus.h"
#include "core/system/cheats.h"
#include "core/system/host_interface.h"
#include "core/system/system.h"
#include "libecr/libecr_audio_stream.h"
#include "libecr/libecr_game_settings.h"
#include "libecr/libecr_host_display.h"
#include "libecr/libecr_settings_interface.h"
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <utility>

#include <compat/strl.h>
#include <file/file_path.h>
#include <streams/file_stream.h>
#include <vfs/vfs_hybrid.h>

Log_SetChannel(HostInterface);

// EmuCoreR Android frontend hook: lets the app bind an explicit memory-card
// image to each slot instead of the generic save-directory filenames.
namespace {
std::mutex g_memory_card_path_override_mutex;
std::string g_memory_card_path_overrides[2];
}  // namespace

extern "C" __attribute__((visibility("default"))) void EmuCoreRSetMemoryCardPathOverride(
  unsigned slot, const char* path)
{
  if (slot >= 2)
    return;

  std::lock_guard<std::mutex> lock(g_memory_card_path_override_mutex);
  g_memory_card_path_overrides[slot] = path ? path : "";
}

static std::string GetMemoryCardPathOverride(unsigned slot)
{
  if (slot >= 2)
    return {};

  std::lock_guard<std::mutex> lock(g_memory_card_path_override_mutex);
  return g_memory_card_path_overrides[slot];
}

// EmuCoreR Android frontend hook: lets the app choose where replacement
// textures (vram-write-*.png and friends) are loaded from.
extern "C" __attribute__((visibility("default"))) void EmuCoreRSetTextureReplacementsPathOverride(
  const char* path)
{
  SetTextureReplacementsPathOverride(path ? path : "");
}

// Reports whether a disc image is actually mounted. The core deliberately
// boots the BIOS with no media when a supplied image cannot be opened, so the
// frontend needs this to turn that silent fallback into a launch failure.
extern "C" __attribute__((visibility("default"))) bool EmuCoreRHasDiscMedia()
{
  return System::IsValid() && g_cdrom.HasMedia();
}

// The pad mode each port reports to the game, refreshed on every input poll on the emulation
// thread: 1 analog (DualShock with analog on), 0 digital, -1 no pad or another device.
static std::atomic<int> s_pad_analog_state[NUM_CONTROLLER_AND_CARD_PORTS] = {};

// EmuCoreR Android frontend hook: lets the second display fit its touch gamepad and touchpad to
// whether the running game uses the analog sticks or only the digital pad.
extern "C" __attribute__((visibility("default"))) int EmuCoreRGetPadAnalogState(int port)
{
  if (port < 0 || port >= static_cast<int>(NUM_CONTROLLER_AND_CARD_PORTS) || !System::IsValid())
    return -1;
  return s_pad_analog_state[port].load(std::memory_order_relaxed);
}

// EmuCoreR Android frontend hook: while the game only loads from the disc, the app doesn't wait between frames.
extern "C" __attribute__((visibility("default"))) bool EmuCoreRIsLoading()
{
  return System::IsValid() && System::IsLoading();
}

// EmuCoreR Android frontend hook: how many pictures the game has made, for its own frame rate. Goes round at the end of
// its range. Only for the thread that runs the frames.
extern "C" __attribute__((visibility("default"))) uint32_t EmuCoreRGetGamePictureCount()
{
  return System::GetGamePictureCount();
}

// EmuCoreR Android frontend hook: frames of sound that are still being mixed after ecr_run() and come to the audio
// callback in a moment. Only for the thread that runs the frames.
extern "C" __attribute__((visibility("default"))) uint32_t EmuCoreRGetFramesToUpload()
{
  return g_spu.GetFramesToUpload();
}

// EmuCoreR Android frontend hook: the game goes back in time for as long as this is on. False if that is switched off.
extern "C" __attribute__((visibility("default"))) bool EmuCoreRSetRewinding(bool enabled)
{
  return System::SetRewinding(enabled);
}

// EmuCoreR Android frontend hook: lets the app add the thread that draws to its performance hint
// session. 0 without such a thread.
extern "C" __attribute__((visibility("default"))) int EmuCoreRGetGpuThreadId()
{
  return GPUCommandThread::GetThreadId();
}

// EmuCoreR Android frontend hooks: hardware frames are drawn and presented on a thread of the core.
// Between Pause and Resume that thread doesn't exist, and what it had is with the caller: the OpenGL
// context and the right to use the Vulkan device. Sync waits for the frames that were sent to it.
extern "C" __attribute__((visibility("default"))) void EmuCoreRPauseRenderer()
{
  GPU::PauseRenderer();
}

extern "C" __attribute__((visibility("default"))) void EmuCoreRResumeRenderer()
{
  GPU::ResumeRenderer();
}

extern "C" __attribute__((visibility("default"))) void EmuCoreRSyncRenderer()
{
  GPU::SyncRenderer();
}

extern "C" __attribute__((visibility("default"))) void EmuCoreRSaveCardsWhilePaused()
{
  if (System::IsShutdown())
    return;

  for (uint32_t i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
  {
    if (MemoryCard* const card = g_pad.GetMemoryCard(i))
      card->SaveWhilePaused();
  }
}

extern "C" __attribute__((visibility("default"))) bool EmuCoreRChangeDisc(const char* path)
{
  return g_host_interface_storage.ChangeDisc(path);
}

// EmuCoreR Android frontend hook: reads the game serial from a disc image
// without booting it, so the library, cheats and the texture catalog all match
// packs by the same code the running game reports. The returned buffer is
// thread-local and valid until the next call on the same thread.
extern "C" __attribute__((visibility("default"))) const char* EmuCoreRGetDiscGameCode(
  const char* path)
{
  static thread_local std::string game_code;

  if (!path || !*path)
    return nullptr;

  Common::Error error;
  std::unique_ptr<CDImage> image = CDImage::Open(path, CDImage::OpenFlags::None, &error);
  if (!image)
    return nullptr;

  game_code = System::GetGameCodeForImage(image.get(), false);
  return game_code.empty() ? nullptr : game_code.c_str();
}

// The patches of some games are for one revision only, and this tells the revisions apart: 16 hexadecimal digits.
extern "C" __attribute__((visibility("default"))) const char* EmuCoreRGetDiscGameHash(const char* path)
{
  static thread_local std::string game_hash;

  if (!path || !*path)
    return nullptr;

  Common::Error error;
  std::unique_ptr<CDImage> image = CDImage::Open(path, CDImage::OpenFlags::None, &error);
  if (!image)
    return nullptr;

  const std::optional<uint64_t> hash = System::GetGameHashForImage(image.get());
  if (!hash.has_value())
    return nullptr;

  game_hash = StringUtil::StdStringFromFormat("%016" PRIX64, hash.value());
  return game_hash.c_str();
}

// The discs the frontend serves can be asked for their game code before the first session starts.
extern "C" __attribute__((visibility("default"))) void EmuCoreRInitFileAccess(ecr_environment_t environment)
{
  vfs_hybrid_init(environment, nullptr);
}

// ---------------------------------------------------------------------------
// EmuCoreR Android frontend hook: rcheevos CD reader backed by the emulation
// core's CDImage, so achievement hashing understands every container the core
// can mount (CUE/BIN, ISO, CHD, PBP, ECM, MDS, M3U). The rcheevos library has
// no CHD support of its own, and hashing must match what the core actually
// plays instead of re-parsing the disc with a different implementation.
//
// The special track selectors mirror RC_HASH_CDTRACK_* from rc_hash.h; the
// frontend passes them through unchanged.
// ---------------------------------------------------------------------------
namespace
{
struct EmuCoreRDiscReaderHandle
{
  std::unique_ptr<CDImage> image;
  // rcheevos addresses sectors relative to the start of the volume (the PVD
  // lives at sector 16 and ISO9660 extents are volume-relative), while CDImage
  // uses its own disc space where a CHD data track can start at LBA 150. The
  // reader translates by this base LBA.
  uint32_t base_lba = 0;
};

const CDImage::Track* SelectTrackForRcheevos(const std::vector<CDImage::Track>& tracks, uint32_t track)
{
  switch (track)
  {
    case 0xFFFFFFFFu:  // first data track
      for (const CDImage::Track& candidate : tracks)
      {
        if (candidate.control.data)
          return &candidate;
      }
      return nullptr;

    case 0xFFFFFFFEu:  // last track
      return tracks.empty() ? nullptr : &tracks.back();

    case 0xFFFFFFFDu:  // largest track
    {
      const CDImage::Track* largest = nullptr;
      for (const CDImage::Track& candidate : tracks)
      {
        if (!largest || candidate.length > largest->length)
          largest = &candidate;
      }
      return largest;
    }

    case 0xFFFFFFFCu:  // first track of the second session
    {
      const CDImage::Track* fallback = nullptr;
      for (const CDImage::Track& candidate : tracks)
      {
        if (!candidate.control.data)
          continue;
        if (!fallback)
          fallback = &candidate;
        if (candidate.track_number > tracks.front().track_number)
          return &candidate;
      }
      return fallback;
    }

    default:
      for (const CDImage::Track& candidate : tracks)
      {
        if (candidate.track_number == track)
          return &candidate;
      }
      return nullptr;
  }
}

uint32_t FindTrackDataStartLba(const CDImage& image, uint32_t track_number, uint32_t fallback)
{
  uint32_t pregap_start = 0;
  bool have_pregap = false;
  for (const CDImage::Index& index : image.GetIndices())
  {
    if (index.track_number != track_number)
      continue;
    if (!index.is_pregap)
      return index.start_lba_on_disc;
    if (!have_pregap)
    {
      pregap_start = index.start_lba_on_disc;
      have_pregap = true;
    }
  }
  return have_pregap ? pregap_start : fallback;
}
}  // namespace

extern "C" __attribute__((visibility("default"))) void* EmuCoreRDiscReaderOpen(
  const char* path, uint32_t track)
{
  if (!path || !*path)
    return nullptr;

  Common::Error error;
  std::unique_ptr<CDImage> image = CDImage::Open(path, CDImage::OpenFlags::None, &error);
  if (!image || image->GetTrackCount() == 0)
    return nullptr;

  const CDImage::Track* selected = SelectTrackForRcheevos(image->GetTracks(), track);
  if (!selected)
    return nullptr;

  std::unique_ptr<EmuCoreRDiscReaderHandle> handle = std::make_unique<EmuCoreRDiscReaderHandle>();
  handle->base_lba = FindTrackDataStartLba(*image, selected->track_number, selected->start_lba);
  handle->image = std::move(image);
  return handle.release();
}

extern "C" __attribute__((visibility("default"))) uint32_t EmuCoreRDiscReaderFirstSector(void*)
{
  // Volume-relative space: the PVD is always at sector 16.
  return 0;
}

extern "C" __attribute__((visibility("default"))) uint32_t EmuCoreRDiscReaderReadSector(
  void* handle, uint32_t sector, void* buffer, uint32_t requested_bytes)
{
  EmuCoreRDiscReaderHandle* reader = static_cast<EmuCoreRDiscReaderHandle*>(handle);
  if (!reader || !buffer || requested_bytes == 0)
    return 0;

  uint8_t* out = static_cast<uint8_t*>(buffer);
  uint32_t remaining = requested_bytes;
  uint32_t total = 0;
  while (remaining > 0)
  {
    if (!reader->image->Seek(reader->base_lba + sector))
      break;

    uint8_t raw[CDImage::RAW_SECTOR_SIZE];
    if (!reader->image->ReadRawSector(raw, nullptr))
      break;

    // rcheevos works on the 2048-byte user area. Data sectors carry it after
    // the 16-byte Mode 1 header or the 24-byte Mode 2 (XA) header.
    uint32_t data_offset = 0;
    if (raw[0] == 0x00 && raw[1] == 0xFF && raw[11] == 0x00)
      data_offset = (raw[15] == 2) ? 24 : 16;

    const uint32_t available = static_cast<uint32_t>(CDImage::DATA_SECTOR_SIZE);
    const uint32_t take = remaining < available ? remaining : available;
    std::memcpy(out, raw + data_offset, take);
    out += take;
    remaining -= take;
    total += take;
    ++sector;
  }
  return total;
}

extern "C" __attribute__((visibility("default"))) void EmuCoreRDiscReaderClose(void* handle)
{
  delete static_cast<EmuCoreRDiscReaderHandle*>(handle);
}

ECR_API unsigned ecr_api_version(void)
{
  return ECR_API_VERSION;
}

ECR_API void ecr_init(void)
{
  g_host_interface_storage.Initialize();
}

ECR_API void ecr_deinit(void)
{
  g_host_interface_storage.Shutdown();
}

ECR_API void ecr_get_system_info(struct ecr_system_info* info)
{
  std::memset(info, 0, sizeof(*info));

#if defined(_DEBUG)
  info->library_name = "ECR Debug";
#else
  info->library_name = "ECR";
#endif

  info->library_version = "1.1.2 ";
  info->valid_extensions = "exe|psexe|cue|bin|img|iso|chd|pbp|ecm|mds|psf|m3u";
  info->need_fullpath = true;
  info->block_extract = false;
}

ECR_API void ecr_get_system_av_info(struct ecr_system_av_info* info)
{
  g_host_interface_storage.ecr_get_system_av_info(info);
}

ECR_API void ecr_set_controller_port_device(unsigned port, unsigned device)
{
  g_host_interface_storage.ecr_set_controller_port_device(port, device);
  g_host_interface_storage.UpdateCoreOptionsDisplay(true);
}

ECR_API void ecr_reset(void)
{
  g_host_interface_storage.ResetSystem();
}

ECR_API void ecr_run(void)
{
  g_host_interface_storage.ecr_run_frame();
}

ECR_API void ecr_show_frame(void)
{
  g_host_interface_storage.ShowFrame();
}

ECR_API size_t ecr_serialize_size(void)
{
  return g_host_interface_storage.ecr_serialize_size();
}

ECR_API bool ecr_serialize(void* data, size_t size)
{
  return g_host_interface_storage.ecr_serialize(data, size);
}

ECR_API bool ecr_unserialize(const void* data, size_t size)
{
  return g_host_interface_storage.ecr_unserialize(data, size);
}

ECR_API void ecr_cheat_reset(void)
{
  g_host_interface_storage.ecr_cheat_reset();
}

ECR_API void ecr_cheat_set(unsigned index, bool enabled, const char* code)
{
  g_host_interface_storage.ecr_cheat_set(index, enabled, code);
}

ECR_API bool ecr_load_game(const struct ecr_game_info* game)
{
  return g_host_interface_storage.ecr_load_game(game);
}

ECR_API bool ecr_load_game_special(unsigned game_type, const struct ecr_game_info* info, size_t num_info)
{
  return false;
}

ECR_API void ecr_unload_game(void)
{
  g_host_interface_storage.DestroySystem();
}

ECR_API unsigned ecr_get_region(void)
{
  return g_host_interface_storage.ecr_get_region();
}

ECR_API void* ecr_get_memory_data(unsigned id)
{
  return g_host_interface_storage.ecr_get_memory_data(id);
}

ECR_API size_t ecr_get_memory_size(unsigned id)
{
  return g_host_interface_storage.ecr_get_memory_size(id);
}

ECR_API void ecr_set_environment(ecr_environment_t f)
{
  struct ecr_log_callback log_cb;
  g_ecr_environment_callback = f;
  g_host_interface_storage.ecr_set_environment();

  // Local-first VFS dispatch with frontend fallback (VFS API v4,
  // degrading to v3/v1 frontends automatically): local files keep a
  // real fd and stay mappable (ECR_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS /
  // filestream_get_mapped_ptr), while URI-shaped paths - and, on
  // sandboxed platforms, local open failures - fall through to the
  // frontend interface.  Replaces the wholesale filestream_vfs_init()
  // pattern, which routed every read through the frontend and made
  // mappings unreachable.  No-op when the frontend has no VFS.
  log_cb.log = NULL;
  g_ecr_environment_callback(ECR_ENVIRONMENT_GET_LOG_INTERFACE, &log_cb);
  vfs_hybrid_init(g_ecr_environment_callback, log_cb.log);
}

ECR_API void ecr_set_video_refresh(ecr_video_refresh_t f)
{
  g_ecr_video_refresh_callback = f;
}

ECR_API void ecr_set_audio_sample(ecr_audio_sample_t f)
{
  g_ecr_audio_sample_callback = f;
}

ECR_API void ecr_set_audio_sample_batch(ecr_audio_sample_batch_t f)
{
  g_ecr_audio_sample_batch_callback = f;
}

ECR_API void ecr_set_input_poll(ecr_input_poll_t f)
{
  g_ecr_input_poll_callback = f;
}

ECR_API void ecr_set_input_state(ecr_input_state_t f)
{
  g_ecr_input_state_callback = f;
}

HostInterface g_host_interface_storage;
HostInterface* g_host_interface;
#define P_THIS (&g_host_interface_storage)

#define ECR_DEVICE_PS_CONTROLLER ECR_DEVICE_SUBCLASS(ECR_DEVICE_JOYPAD, 0)
#define ECR_DEVICE_PS_DUALSHOCK ECR_DEVICE_SUBCLASS(ECR_DEVICE_ANALOG, 0)
#define ECR_DEVICE_PS_ANALOG_JOYSTICK ECR_DEVICE_SUBCLASS(ECR_DEVICE_ANALOG, 1)
#define ECR_DEVICE_PS_NEGCON ECR_DEVICE_SUBCLASS(ECR_DEVICE_ANALOG, 2)
#define ECR_DEVICE_PS_NEGCON_RUMBLE ECR_DEVICE_SUBCLASS(ECR_DEVICE_ANALOG, 3)
#define ECR_DEVICE_PS_GUNCON ECR_DEVICE_SUBCLASS(ECR_DEVICE_LIGHTGUN, 0)
#define ECR_DEVICE_PS_MOUSE ECR_DEVICE_SUBCLASS(ECR_DEVICE_MOUSE, 0)

ecr_environment_t g_ecr_environment_callback;
ecr_video_refresh_t g_ecr_video_refresh_callback;
ecr_audio_sample_t g_ecr_audio_sample_callback;
ecr_audio_sample_batch_t g_ecr_audio_sample_batch_callback;
ecr_input_poll_t g_ecr_input_poll_callback;
ecr_input_state_t g_ecr_input_state_callback;

static bool s_skip_video_this_frame = false;
bool g_ecr_skip_audio_this_frame = false;

static ecr_log_callback s_libecr_log_callback = {};
static bool s_libecr_log_callback_valid = false;
static bool s_libecr_log_callback_registered = false;
static bool libecr_supports_option_categories = false;
static bool analog_pressed = false;
static bool port_allowed = false;
static unsigned libecr_msg_interface_version = 0;
static int analog_index = -1;

static void LibecrLogCallback(void* pUserParam, const char* channelName, const char* functionName, LogLevel level,
                                const char* message)
{
  static constexpr std::array<ecr_log_level, static_cast<std::size_t>(LogLevel::Count)> levels = {
    {ECR_LOG_ERROR, ECR_LOG_ERROR, ECR_LOG_WARN, ECR_LOG_INFO, ECR_LOG_INFO, ECR_LOG_INFO, ECR_LOG_INFO,
     ECR_LOG_DEBUG, ECR_LOG_DEBUG, ECR_LOG_DEBUG}};

  s_libecr_log_callback.log(levels[static_cast<std::size_t>(level)], "[%s] %s\n",
                              (level <= LogLevel::Perf) ? functionName : channelName, message);
}

HostInterface::HostInterface()
{
  g_host_interface = this;
}

HostInterface::~HostInterface()
{
  if (System::IsValid())
  {
    DestroySystem();
  }

  // should be cleaned up by the context destroy, but just in case
  if (m_hw_render_display)
  {
    m_hw_render_display->DestroyRenderDevice();
    m_hw_render_display.reset();
  }

  g_host_interface = nullptr;
}

#include "libecr/libecr_core_options.h"

void HostInterface::ecr_set_environment()
{
  libecr_supports_option_categories = false;
  libecr_set_core_options(g_ecr_environment_callback, &libecr_supports_option_categories);

  // Allow the core to be started with no content, which boots into the BIOS.
  bool support_no_game = true;
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_SUPPORT_NO_GAME, &support_no_game);

  ecr_core_options_update_display_callback opts_update_display_cb = {UpdateCoreOptionsDisplayCallback};
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK, &opts_update_display_cb);

  static const struct ecr_controller_description pads[] = {
      { "Digital Controller (Gamepad)", ECR_DEVICE_JOYPAD },
      { "Analog Controller (DualShock)", ECR_DEVICE_PS_DUALSHOCK },
      { "Analog Joystick", ECR_DEVICE_PS_ANALOG_JOYSTICK },
      { "NeGcon", ECR_DEVICE_PS_NEGCON },
      { "NeGcon Rumble", ECR_DEVICE_PS_NEGCON_RUMBLE },
      { "Namco GunCon", ECR_DEVICE_PS_GUNCON },
      { "PlayStation Mouse", ECR_DEVICE_PS_MOUSE },
      { NULL, 0 },
  };

  static const struct ecr_controller_description pads_mt[] = {
      { "Digital Controller (Gamepad)", ECR_DEVICE_JOYPAD },
      { "Analog Controller (DualShock)", ECR_DEVICE_PS_DUALSHOCK },
      { "Analog Joystick", ECR_DEVICE_PS_ANALOG_JOYSTICK },
      { "NeGcon", ECR_DEVICE_PS_NEGCON },
      { "NeGcon Rumble", ECR_DEVICE_PS_NEGCON_RUMBLE },
      { "PlayStation Mouse", ECR_DEVICE_PS_MOUSE },
      { NULL, 0 },
  };

  static const struct ecr_controller_description pads_mt2[] = {
      { "Digital Controller (Gamepad)", ECR_DEVICE_JOYPAD },
      { "Analog Controller (DualShock)", ECR_DEVICE_PS_DUALSHOCK },
      { "Analog Joystick", ECR_DEVICE_PS_ANALOG_JOYSTICK },
      { "PlayStation Mouse", ECR_DEVICE_PS_MOUSE },
      { NULL, 0 },
  };

  static const struct ecr_controller_info ports[] = {
   	  { pads, 8 },
   	  { pads, 8 },
   	  { pads_mt, 7 },
   	  { pads_mt, 7 },
   	  { pads_mt2, 5 },
   	  { pads_mt2, 5 },
   	  { pads_mt2, 5 },
   	  { pads_mt2, 5 },
      { NULL, 0 },
  };

  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CONTROLLER_INFO, (void *)ports);

  InitLogging();
}

void HostInterface::InitInterfaces()
{
  InitRumbleInterface();
  InitDiskControlInterface();

  libecr_msg_interface_version = 0;
  g_ecr_environment_callback(ECR_ENVIRONMENT_GET_MESSAGE_INTERFACE_VERSION, &libecr_msg_interface_version);

  unsigned dummy = 0;
  m_supports_input_bitmasks = g_ecr_environment_callback(ECR_ENVIRONMENT_GET_INPUT_BITMASKS, &dummy);
}

void HostInterface::InitLogging()
{
  if (s_libecr_log_callback_registered)
    return;

  s_libecr_log_callback_valid =
    g_ecr_environment_callback(ECR_ENVIRONMENT_GET_LOG_INTERFACE, &s_libecr_log_callback);

  if (s_libecr_log_callback_valid)
  {
    Log::RegisterCallback(LibecrLogCallback, nullptr);
    s_libecr_log_callback_registered = true;
  }
}

bool HostInterface::Initialize()
{
  /* Reset disk control info struct */
  P_THIS->m_disk_control_info.has_sub_images      = false;
  P_THIS->m_disk_control_info.initial_image_index = 0;
  P_THIS->m_disk_control_info.image_index         = 0;
  P_THIS->m_disk_control_info.image_count         = 0;
  P_THIS->m_disk_control_info.sub_images_parent_path.clear();
  P_THIS->m_disk_control_info.image_paths.clear();
  P_THIS->m_disk_control_info.image_labels.clear();

  InitInterfaces();
  LoadSettings();
  FixIncompatibleSettings(true);
  UpdateLogging();

  return true;
}

void HostInterface::Shutdown()
{
  libecr_supports_option_categories = false;

  // Used to delegate to a base-class HostInterface::Shutdown that did
  // exactly this; folded in here after the inheritance was removed.
  if (!System::IsShutdown())
    System::Shutdown();

  /* Reset disk control info struct */
  P_THIS->m_disk_control_info.has_sub_images      = false;
  P_THIS->m_disk_control_info.initial_image_index = 0;
  P_THIS->m_disk_control_info.image_index         = 0;
  P_THIS->m_disk_control_info.image_count         = 0;
  P_THIS->m_disk_control_info.sub_images_parent_path.clear();
  P_THIS->m_disk_control_info.image_paths.clear();
  P_THIS->m_disk_control_info.image_labels.clear();
}

void HostInterface::ReportError(const char* message)
{
  AddFormattedOSDMessage(10.0f, "ERROR: %s", message);
  Log_ErrorPrint(message);
}

void HostInterface::ReportMessage(const char* message)
{
  AddOSDMessage(message, 5.0f);
  Log_InfoPrint(message);
}

bool HostInterface::ConfirmMessage(const char* message)
{
  Log_InfoPrintf("Confirm: %s", message);
  return false;
}

void HostInterface::GetGameInfo(const char* path, CDImage* image, std::string* code, std::string* title)
{
  // Just use the filename for now... we don't have the game list. Unless we can pull this from the frontend somehow?
  *title = FileSystem::GetFileTitleFromPath(path);

  if (image)
    *code = System::GetGameCodeForImage(image, true);
  else
    code->clear();
}

static const char* GetSaveDirectory()
{
  const char* save_directory = nullptr;
  if (!g_ecr_environment_callback(ECR_ENVIRONMENT_GET_SAVE_DIRECTORY, &save_directory) || !save_directory)
    save_directory = "saves";

  return save_directory;
}

std::string HostInterface::GetSharedMemoryCardPath(uint32_t slot) const
{
  const std::string override_path = GetMemoryCardPathOverride(slot);
  if (!override_path.empty())
    return override_path;

  return StringUtil::StdStringFromFormat("%s" FS_OSPATH_SEPARATOR_STR "duckstation_shared_card_%d.mcd",
                                         GetSaveDirectory(), slot + 1);
}

std::string HostInterface::GetGameMemoryCardPath(const char* game_code, uint32_t slot) const
{
  return StringUtil::StdStringFromFormat("%s" FS_OSPATH_SEPARATOR_STR "%s_%d.mcd", GetSaveDirectory(), game_code,
                                         slot + 1);
}

std::string HostInterface::GetShaderCacheBasePath() const
{
  // Use the system directory, and failing that, the downloads directory.
  const char* cache_directory_ptr = nullptr;
  if (!g_ecr_environment_callback(ECR_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &cache_directory_ptr) || !cache_directory_ptr)
  {
    cache_directory_ptr = nullptr;
    if (!g_ecr_environment_callback(ECR_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY, &cache_directory_ptr) ||
        !cache_directory_ptr)
    {
      Log_WarningPrint("No shader cache directory available, startup will be slower.");
      return std::string();
    }
  }

  // Use a directory named "ecr" in the system/downloads directory.
  std::string shader_cache_path = StringUtil::StdStringFromFormat(
    "%s" FS_OSPATH_SEPARATOR_STR "ecr" FS_OSPATH_SEPARATOR_STR, cache_directory_ptr);
  if (   !path_is_directory(shader_cache_path.c_str())
      && !path_mkdir(shader_cache_path.c_str()))
  {
    Log_ErrorPrintf("Failed to create shader cache directory: '%s'", shader_cache_path.c_str());
    return std::string();
  }

  Log_InfoPrintf("Shader cache directory: '%s'", shader_cache_path.c_str());
  return shader_cache_path;
}

std::string HostInterface::GetStringSettingValue(const char* section, const char* key,
                                                         const char* default_value /*= ""*/)
{
  TinyString name;
  name.Format("ecr_%s_%s", section, key);
  ecr_variable var{name, default_value};
  if (g_ecr_environment_callback(ECR_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
    return var.value;
  return default_value;
}

void HostInterface::DisplayLoadingScreen(const char* message, int progress_min /*= -1*/,
		                                 int progress_max /*= -1*/, int progress_value /*= -1*/)
{
  // Render progress feedback through the ECR frontend so that
  // long-running setup steps (shader precompilation, texture preload)
  // don't look like the core has hung.
  //
  // The DuckStation HostInterface contract is documented at the
  // top of host_interface.h: this is called repeatedly during
  // bounded long operations with (current, total) progress counters,
  // and is throttled by the caller to ~10 Hz. Callers in
  // ECR are:
  //
  //   - GPU_HW::ShaderCompileProgressTracker::Increment (every
  //     compiled shader, throttled to >=100ms)
  //   - texture_replacements.cpp preload loop (every replacement
  //     texture)
  //   - HostInterfaceProgressCallback (legacy generic progress)
  //
  // For the ECR target, the cleanest mapping is
  // ECR_ENVIRONMENT_SET_MESSAGE_EXT with type =
  // ECR_MESSAGE_TYPE_PROGRESS, which RetroArch renders as a
  // dedicated progress widget in the upper-right corner rather
  // than a generic OSD line. When the frontend's message interface
  // version is too old to support EXT (libecr_msg_interface_version
  // == 0, i.e. cores running on RA builds pre-2020 or other
  // frontends that haven't adopted v1), fall back to plain
  // SET_MESSAGE with the formatted progress text in the message
  // body, so the user still sees "Compiling Shaders 47/112"
  // instead of a frozen window.
  if (!message || !*message)
    return;

  // Compute progress percentage. The DisplayLoadingScreen contract
  // passes progress_min as the starting count (typically 0) and
  // progress_max as the total; -1 across the trio means
  // 'indeterminate', which RetroArch represents with progress = -1
  // on SET_MESSAGE_EXT.
  int progress_pct = -1;
  if (progress_max > 0 && progress_value >= 0 && progress_value <= progress_max)
  {
    progress_pct = static_cast<int>(
      (static_cast<long>(progress_value) * 100l) / static_cast<long>(progress_max));
    if (progress_pct < 0)
      progress_pct = 0;
    else if (progress_pct > 100)
      progress_pct = 100;
  }

  // Build the displayed string. Including the percentage in the
  // text body matters even when SET_MESSAGE_EXT is available,
  // because the ECR spec explicitly says progress is a hint
  // - some frontends (and RetroArch with certain notification
  // styles) drop the progress widget and only show the text.
  char text[256];
  if (progress_max > 0 && progress_value >= 0)
  {
    std::snprintf(text, sizeof(text), "%s %d/%d", message, progress_value, progress_max);
  }
  else
  {
    std::snprintf(text, sizeof(text), "%s", message);
  }
  text[sizeof(text) - 1] = '\0';

  if (libecr_msg_interface_version >= 1)
  {
    ecr_message_ext msg = {};
    msg.msg = text;
    // 1000 ms duration with ~10 Hz update cadence means each frame
    // of the progress is overwritten by the next one well before
    // it expires, and the widget stays visible smoothly. The last
    // call (after CompileShaders returns) ages out naturally after
    // one second.
    msg.duration = 1000u;
    // Priority 3 matches what the ECR header documents as
    // 'frontend-generated notifications' tier; shader compilation
    // is roughly that level of importance and we don't want to
    // outrank game-relevant messages with lower priority later.
    msg.priority = 3u;
    msg.level = ECR_LOG_INFO;
    msg.target = ECR_MESSAGE_TARGET_OSD;
    msg.type = ECR_MESSAGE_TYPE_PROGRESS;
    msg.progress = static_cast<int8_t>(progress_pct);
    g_ecr_environment_callback(ECR_ENVIRONMENT_SET_MESSAGE_EXT, &msg);
    return;
  }

  // Fallback for frontends without SET_MESSAGE_EXT. The text
  // already contains 'N/M', so the user gets the same information
  // (minus the progress widget).
  ecr_message legacy = {};
  legacy.msg = text;
  // SET_MESSAGE measures duration in frames; assume the
  // ~60 fps NTSC refresh rate if the system isn't running yet (we're
  // most often called from CompileShaders during boot, before
  // System::GetVerticalFrequency() can return a real value).
  legacy.frames = 60u;
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_MESSAGE, &legacy);
}


void HostInterface::AddOSDMessage(std::string message, float duration /*= 2.0f*/)
{
  if (!g_settings.display_show_osd_messages)
    return;

  ecr_message msg = {};
  msg.msg = message.c_str();
  msg.frames = static_cast<uint32_t>(duration * (System::IsShutdown() ? 60.0f : System::GetVerticalFrequency()));
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_MESSAGE, &msg);
}

void HostInterface::OnMemoryCardEvent(const std::string& path, MemoryCardEvent event)
{
  // Forward to the frontend, which notifies the player from the app UI instead
  // of drawing the core's own OSD text over the game.
  if (path.empty())
    return;

  emucorer_memory_card_event data = {path.c_str(), static_cast<emucorer_memory_card_event_type>(event)};
  g_ecr_environment_callback(EMUCORER_ENVIRONMENT_MEMORY_CARD_EVENT, &data);
}

void HostInterface::ecr_get_system_av_info(struct ecr_system_av_info* info)
{
  const bool use_resolution_scale = (g_settings.gpu_renderer != GPURenderer::Software);
  // The app asks for the frame rate at any time, which must not hide a change it has not been told of yet.
  GetSystemAVInfo(info, use_resolution_scale);
}

void HostInterface::GetSystemAVInfo(struct ecr_system_av_info* info, bool use_resolution_scale)
{
  // base reflects the current output texture size, which CAN change
  // with downsample mode (Box pre-scales internal rendering down to
  // 1x so the frontend texture is base_width = display * 1, while
  // Disabled / Adaptive keep the upscaled output at display *
  // gpu_resolution_scale). base changes are picked up by
  // UpdateGeometry via ECR_ENVIRONMENT_SET_GEOMETRY which the
  // ECR spec guarantees will NOT reinitialise drivers.
  //
  // max reflects the upper bound on the texture handed to the
  // frontend across the entire session. Critically, max is keyed
  // ONLY off gpu_resolution_scale, not the downsample-aware
  // GetResolutionScale() helper. Box mode could in principle hand
  // back a smaller texture (VRAM_WIDTH * 1) than max
  // (VRAM_WIDTH * gpu_resolution_scale), and that is perfectly
  // legal ECR behaviour - the frontend allocates the larger
  // backing texture, the core fills only the lower-left
  // base_width x base_height region. Locking max to
  // gpu_resolution_scale means toggling downsample mode does NOT
  // change max and therefore does NOT require
  // ECR_ENVIRONMENT_SET_SYSTEM_AV_INFO (which forces an ECR
  // hw context reinit and a multi-second freeze). Only an actual
  // gpu_resolution_scale change needs SET_SYSTEM_AV_INFO; downsample
  // mode changes route through SET_GEOMETRY instead.
  const uint32_t base_scale = use_resolution_scale ? GetResolutionScale() : 1u;
  const uint32_t max_scale = use_resolution_scale ? std::max<uint32_t>(g_settings.gpu_resolution_scale, 1u) : 1u;

  std::memset(info, 0, sizeof(*info));

  info->geometry.base_width = (m_display ? m_display->GetDisplayWidth() : GPU_MAX_DISPLAY_WIDTH) * base_scale;
  info->geometry.base_height = (m_display ? m_display->GetDisplayHeight() : GPU_MAX_DISPLAY_HEIGHT) * base_scale;
  info->geometry.aspect_ratio = (m_display ? m_display->GetDisplayAspectRatio() : (g_gpu ? g_gpu->GetDisplayAspectRatio() : g_settings.GetDisplayAspectRatioValue()));
  info->geometry.max_width = VRAM_WIDTH * max_scale;
  info->geometry.max_height = VRAM_HEIGHT * max_scale;

  info->timing.fps = (System::IsValid()) ? System::GetVerticalFrequency() : 60.0;
  info->timing.sample_rate = static_cast<double>(LibecrAudioStream::SAMPLE_RATE);
}

bool HostInterface::UpdateSystemAVInfo(bool use_resolution_scale)
{
  // The frontend may make its own things for the frames anew.
  const GPU::RendererPause pause;

  struct ecr_system_av_info avi;
  GetSystemAVInfo(&avi, use_resolution_scale);
  if (!g_ecr_environment_callback(ECR_ENVIRONMENT_SET_SYSTEM_AV_INFO, &avi))
    return false;

  m_display->ResizeRenderWindow(avi.geometry.base_width, avi.geometry.base_height);
  m_last_aspect_ratio        = avi.geometry.aspect_ratio;
  m_last_vertical_frequency  = static_cast<float>(avi.timing.fps);
  return true;
}

void HostInterface::UpdateGeometry()
{
  const GPU::RendererPause pause;

  struct ecr_system_av_info avi;
  const bool use_resolution_scale = (g_settings.gpu_renderer != GPURenderer::Software);
  GetSystemAVInfo(&avi, use_resolution_scale);

  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_GEOMETRY, &avi.geometry);

  m_display->ResizeRenderWindow(avi.geometry.base_width, avi.geometry.base_height);
  m_last_aspect_ratio = avi.geometry.aspect_ratio;
}

void HostInterface::UpdateLogging()
{
  Log::SetFilterLevel(g_settings.log_level);
}

bool HostInterface::UpdateGameSettings()
{
  std::unique_ptr<GameSettings::Entry> new_game_settings;

  if (!System::IsShutdown() && !System::GetRunningCode().empty())
  {
    new_game_settings = GetSettingsForGame(System::GetRunningCode());
    if (new_game_settings)
      Log_InfoPrintf("Game settings found for %s", System::GetRunningCode().c_str());
  }

  if (new_game_settings == m_game_settings)
    return false;

  m_game_settings = std::move(new_game_settings);
  return true;
}

void HostInterface::ApplyGameSettings()
{
  if (!g_settings.apply_game_settings || !m_game_settings)
    return;

  m_game_settings->ApplySettings(System::GetState() == System::State::Starting);
}

bool HostInterface::ecr_load_game(const struct ecr_game_info* game)
{
  std::shared_ptr<SystemBootParameters> bp = std::make_shared<SystemBootParameters>();
  // A null game (or null path) means the frontend started the core with no
  // content; boot into the BIOS by leaving the filename empty. System::Boot
  // already handles an empty filename as a BIOS boot.
  if (game && game->path)
    bp->filename = game->path;
  bp->media_playlist_index = P_THIS->m_disk_control_info.initial_image_index;
  bp->force_software_renderer = !m_hw_render_callback_valid;

  struct ecr_input_descriptor desc[] = {
#define JOYP(port)                                                                                                     \
  {port, ECR_DEVICE_JOYPAD, 0, ECR_DEVICE_ID_JOYPAD_LEFT, "D-Pad Left"},                                           \
    {port, ECR_DEVICE_JOYPAD, 0, ECR_DEVICE_ID_JOYPAD_UP, "D-Pad Up"},                                             \
    {port, ECR_DEVICE_JOYPAD, 0, ECR_DEVICE_ID_JOYPAD_DOWN, "D-Pad Down"},                                         \
    {port, ECR_DEVICE_JOYPAD, 0, ECR_DEVICE_ID_JOYPAD_RIGHT, "D-Pad Right"},                                       \
    {port, ECR_DEVICE_JOYPAD, 0, ECR_DEVICE_ID_JOYPAD_B, "Cross"},                                                 \
    {port, ECR_DEVICE_JOYPAD, 0, ECR_DEVICE_ID_JOYPAD_A, "Circle"},                                                \
    {port, ECR_DEVICE_JOYPAD, 0, ECR_DEVICE_ID_JOYPAD_X, "Triangle"},                                              \
    {port, ECR_DEVICE_JOYPAD, 0, ECR_DEVICE_ID_JOYPAD_Y, "Square"},                                                \
    {port, ECR_DEVICE_JOYPAD, 0, ECR_DEVICE_ID_JOYPAD_L, "L1"},                                                    \
    {port, ECR_DEVICE_JOYPAD, 0, ECR_DEVICE_ID_JOYPAD_L2, "L2"},                                                   \
    {port, ECR_DEVICE_JOYPAD, 0, ECR_DEVICE_ID_JOYPAD_L3, "L3"},                                                   \
    {port, ECR_DEVICE_JOYPAD, 0, ECR_DEVICE_ID_JOYPAD_R, "R1"},                                                    \
    {port, ECR_DEVICE_JOYPAD, 0, ECR_DEVICE_ID_JOYPAD_R2, "R2"},                                                   \
    {port, ECR_DEVICE_JOYPAD, 0, ECR_DEVICE_ID_JOYPAD_R3, "R3"},                                                   \
    {port, ECR_DEVICE_JOYPAD, 0, ECR_DEVICE_ID_JOYPAD_SELECT, "Select"},                                           \
    {port, ECR_DEVICE_JOYPAD, 0, ECR_DEVICE_ID_JOYPAD_START, "Start"},                                             \
    {port, ECR_DEVICE_ANALOG, ECR_DEVICE_INDEX_ANALOG_LEFT, ECR_DEVICE_ID_ANALOG_X, "Left Analog X"},            \
    {port, ECR_DEVICE_ANALOG, ECR_DEVICE_INDEX_ANALOG_LEFT, ECR_DEVICE_ID_ANALOG_Y, "Left Analog Y"},            \
    {port, ECR_DEVICE_ANALOG, ECR_DEVICE_INDEX_ANALOG_RIGHT, ECR_DEVICE_ID_ANALOG_X, "Right Analog X"},          \
    {port, ECR_DEVICE_ANALOG, ECR_DEVICE_INDEX_ANALOG_RIGHT, ECR_DEVICE_ID_ANALOG_Y, "Right Analog Y"},

    JOYP(0) JOYP(1) JOYP(2) JOYP(3) JOYP(4) JOYP(5) JOYP(6) JOYP(7)

      {},
  };

  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_INPUT_DESCRIPTORS, desc);

  if (!BootSystem(std::move(bp)))
    return false;

  if (g_settings.gpu_renderer != GPURenderer::Software)
  {
    if (!m_hw_render_callback_valid)
      RequestHardwareRendererContext();
    else
      SwitchToHardwareRenderer();
  }

  /* Initialise disk control info struct */
  if (System::HasMedia())
  {
    if (System::HasMediaSubImages())
    {
      const std::string& parent_path = System::GetMediaFileName();
      if (parent_path.empty())
      {
        DestroySystem();
        return false;
      }

      P_THIS->m_disk_control_info.has_sub_images         = true;
      P_THIS->m_disk_control_info.image_index            = System::GetMediaSubImageIndex();
      P_THIS->m_disk_control_info.image_count            = System::GetMediaSubImageCount();
      P_THIS->m_disk_control_info.sub_images_parent_path = parent_path;

      for (uint32_t i = 0; i < P_THIS->m_disk_control_info.image_count; i++)
      {
        const std::string& sub_image_path = System::GetMediaSubImagePath(i);
        if (sub_image_path.empty())
        {
          DestroySystem();
          return false;
        }

        const std::string& sub_image_label = System::GetMediaSubImageTitle(i);
        if (sub_image_label.empty())
        {
          DestroySystem();
          return false;
        }

        P_THIS->m_disk_control_info.image_paths.push_back(sub_image_path);
        P_THIS->m_disk_control_info.image_labels.push_back(sub_image_label);
      }
    }
    else
    {
      const std::string& image_path = System::GetMediaFileName();
      if (image_path.empty())
      {
        DestroySystem();
        return false;
      }

      const std::string_view image_label = FileSystem::GetFileTitleFromPath(image_path);
      if (image_label.empty())
      {
        DestroySystem();
        return false;
      }

      P_THIS->m_disk_control_info.has_sub_images = false;
      P_THIS->m_disk_control_info.image_index    = 0;
      P_THIS->m_disk_control_info.image_count    = 1;
      P_THIS->m_disk_control_info.sub_images_parent_path.clear();

      P_THIS->m_disk_control_info.image_paths.push_back(image_path);
      P_THIS->m_disk_control_info.image_labels.push_back(std::string(image_label));
    }
  }

  struct ecr_core_option_display option_display;
  option_display.visible = false;
  switch (System::GetRegion())
  {
      case  ConsoleRegion::NTSC_J:
      {
         option_display.key = "ecr_BIOS_PathNTSCU";
         g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
         option_display.key = "ecr_BIOS_PathPAL";
         g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);

         break;
      }

      case  ConsoleRegion::NTSC_U:
      {
         option_display.key = "ecr_BIOS_PathNTSCJ";
         g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
         option_display.key = "ecr_BIOS_PathPAL";
         g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);

         break;
      }

      case  ConsoleRegion::PAL:
      {
         option_display.key = "ecr_BIOS_PathNTSCU";
         g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
         option_display.key = "ecr_BIOS_PathNTSCJ";
         g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);

         break;
      }
  }

  return true;
}

void HostInterface::ecr_set_controller_port_device(uint32_t port, uint32_t device)
{
  if (pad_device[port] != device)
  {
    controller_dirty = true;
    pad_device[port] = device;
  }
}

void HostInterface::ecr_run_frame()
{
  // Refresh the per-frame A/V skip flags. If the frontend is doing
  // single-instance runahead (or any equivalent skip-frame mechanism) it
  // calls ecr_run with AV bits cleared; we still simulate the frame but
  // suppress audio output and video output to the frontend for that frame.
  // Failure or unsupported callback => assume both enabled (the spec says
  // "the core should assume that the frontend will not skip any steps").
  {
    int flags = 0;
    if (g_ecr_environment_callback(ECR_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE, &flags))
    {
      s_skip_video_this_frame = (flags & ECR_AV_ENABLE_VIDEO) == 0;
      g_ecr_skip_audio_this_frame = (flags & ECR_AV_ENABLE_AUDIO) == 0;
    }
    else
    {
      s_skip_video_this_frame = false;
      g_ecr_skip_audio_this_frame = false;
    }
  }

  if (HasCoreVariablesChanged() || controller_dirty)
  {
    controller_dirty = false;
    UpdateSettings();
  }

  UpdateControllers();

  m_display_outdated = false;
  System::RunFrame();

  for (uint32_t i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
  {
    if (MemoryCard* const card = g_pad.GetMemoryCard(i))
      card->CheckSave();
  }

  // Detect post-frame timing changes from the PSX side. The CRTC config
  // can change mid-game (NTSC <-> PAL detection, interlace toggle,
  // overclock change), and that updates both the aspect ratio and the
  // vertical refresh that the SPU/audio resampling are pegged to.
  //
  // Aspect-only changes go through SET_GEOMETRY (cheap, no pipeline
  // teardown). A change in vertical refresh requires SET_SYSTEM_AV_INFO
  // because SET_GEOMETRY does not carry the timing struct - if we
  // don't re-issue full av_info, the frontend keeps resampling audio
  // at the stale fps ratio and the audio drifts.
  const float aspect_ratio        = m_display->GetDisplayAspectRatio();
  const float vertical_frequency  = (System::IsValid()) ? System::GetVerticalFrequency() : m_last_vertical_frequency;

  if (vertical_frequency != m_last_vertical_frequency)
  {
    UpdateSystemAVInfo(g_settings.gpu_renderer != GPURenderer::Software);
  }
  else if (aspect_ratio != m_last_aspect_ratio)
  {
    UpdateGeometry();
  }

  PresentFrame(!s_skip_video_this_frame && System::HasPictureToShow());

  if (g_settings.audio_fast_hook)
    g_spu.UploadToFrontend(!g_ecr_skip_audio_this_frame);
}

void HostInterface::ShowFrame()
{
  if (System::IsShutdown())
    return;

  if (HasCoreVariablesChanged() || controller_dirty)
  {
    controller_dirty = false;
    UpdateSettings();
    m_display_outdated = true;
  }

  if (m_display_outdated)
  {
    m_display_outdated = false;
    g_gpu->RemakeDisplay();
    if (m_display->GetDisplayAspectRatio() != m_last_aspect_ratio)
      UpdateGeometry();
  }

  PresentFrame(true);
}

void HostInterface::PresentFrame(bool show)
{
  if (show)
    g_ecr_environment_callback(EMUCORER_ENVIRONMENT_FRAME_READY, nullptr);

  const HostDisplay::FrameInfo info = m_display->GetFrameInfo(show);
  if (g_gpu)
    g_gpu->Present(info);
  else
    m_display->Render(info);
}

unsigned HostInterface::ecr_get_region()
{
  return System::IsPALRegion() ? ECR_REGION_PAL : ECR_REGION_NTSC;
}

size_t HostInterface::ecr_serialize_size()
{
  return System::MAX_SAVE_STATE_SIZE;
}

bool HostInterface::ecr_serialize(void* data, size_t size)
{
  std::unique_ptr<ByteStream> stream = ByteStream_CreateMemoryStream(data, static_cast<uint32_t>(size));
  return System::SaveState(stream.get());
}

bool HostInterface::ecr_unserialize(const void* data, size_t size)
{
  // Same-binary runahead can retain compiled CPU blocks. The frontend state
  // still uses the full serialized layout produced by ecr_serialize.
  ecr_savestate_context ctx = ECR_SAVESTATE_CONTEXT_NORMAL;
  bool preserve_code_cache = false;
  if (g_ecr_environment_callback(ECR_ENVIRONMENT_GET_SAVESTATE_CONTEXT, &ctx))
  {
    preserve_code_cache = (ctx == ECR_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE ||
                           ctx == ECR_SAVESTATE_CONTEXT_RUNAHEAD_SAME_BINARY);
  }

  std::unique_ptr<ByteStream> stream = ByteStream_CreateReadOnlyMemoryStream(data, static_cast<uint32_t>(size));
  // Runahead and netplay states come from this core; only a state from elsewhere (a file, normal context)
  // can be rejected part way through, so only those pay for a copy of the running state to fall back to.
  const bool restore_on_failure = !preserve_code_cache && ctx != ECR_SAVESTATE_CONTEXT_ROLLBACK_NETPLAY;
  // The next frame makes the picture. A paused game has none.
  m_display_outdated = true;
  return System::LoadState(stream.get(), preserve_code_cache, restore_on_failure);
}

void* HostInterface::ecr_get_memory_data(unsigned id)
{
  switch (id)
  {
    case ECR_MEMORY_SYSTEM_RAM:
      if (!System::IsShutdown())
        return Bus::g_ram;
      break;
    case ECR_MEMORY_SAVE_RAM:
    {
      const MemoryCardType type = g_settings.memory_card_types[0];
      if (System::IsShutdown()  || type != MemoryCardType::Ecr)
        break;
      MemoryCard* const card               = g_pad.GetMemoryCard(0);
      MemoryCardImage::DataArray& data     = card->GetData();
      return data.data();
    }

    default:
      break;
  }

  return nullptr;
}

size_t HostInterface::ecr_get_memory_size(unsigned id)
{
  switch (id)
  {
    case ECR_MEMORY_SYSTEM_RAM:
      return Bus::g_ram_size;

    case ECR_MEMORY_SAVE_RAM:
    {
      const MemoryCardType type = g_settings.memory_card_types[0];
      if (System::IsShutdown()  || type != MemoryCardType::Ecr)
        break;
      return 128 * 1024;
    }
    default:
      break;
  }
  return 0;
}

void HostInterface::ecr_cheat_reset()
{
  System::SetCheatList(nullptr);
}

void HostInterface::ecr_cheat_set(unsigned index, bool enabled, const char* code)
{
  CheatList* cl = System::GetCheatList();
  if (!cl)
  {
    System::SetCheatList(std::make_unique<CheatList>());
    cl = System::GetCheatList();
  }

  CheatCode cc;
  cc.description = StringUtil::StdStringFromFormat("Cheat%u", index);
  cc.enabled     = true;
  if (!CheatList::ParseLibecrCheat(&cc, code))
    Log_ErrorPrintf("Failed to parse cheat %u '%s'", index, code);

  cl->SetCode(index, std::move(cc));
}

void HostInterface::AcquireHostDisplay()
{
  WindowInfo wi;
  // start in software mode, switch to hardware later
  struct ecr_system_av_info avi;
  g_host_interface_storage.GetSystemAVInfo(&avi, false);

  wi.surface_width  = avi.geometry.base_width;
  wi.surface_height = avi.geometry.base_height;

  m_display         = std::make_unique<LibecrHostDisplay>();
  m_display->CreateRenderDevice(wi, {}, false, false);
  m_display->InitializeRenderDevice({}, false, false);
}

void HostInterface::ReleaseHostDisplay()
{
  if (m_hw_render_display)
  {
    m_hw_render_display->DestroyRenderDevice();
    m_hw_render_display.reset();
  }

  m_display->DestroyRenderDevice();
  m_display.reset();
}

void HostInterface::OnControllerTypeChanged(uint32_t slot) {}

bool HostInterface::UpdateCoreOptionsDisplay(bool controller)
{
  LibecrSettingsInterface si;

  static CPUExecutionMode cpu_execution_mode_prev;
  static CPUFastmemMode cpu_fastmem_mode_prev;
  static bool hardware_renderer_prev;
  static bool pgxp_enable_prev;
  static bool support_perspective_prev;
  static MultitapMode multitap_mode_prev;
  static bool vram_rewrite_replacements_prev;
  static bool cdrom_preload_enable_prev;
  static DisplayAspectRatio aspect_ratio_prev;
  static bool pgxp_depth_buffer_enable_prev;

  const CPUExecutionMode cpu_execution_mode =
    Settings::ParseCPUExecutionMode(
      si.GetStringValue("CPU", "ExecutionMode", Settings::GetCPUExecutionModeName(Settings::DEFAULT_CPU_EXECUTION_MODE)).c_str())
      .value_or(Settings::DEFAULT_CPU_EXECUTION_MODE);
  const CPUFastmemMode cpu_fastmem_mode =
    Settings::ParseCPUFastmemMode(
      si.GetStringValue("CPU", "FastmemMode", Settings::GetCPUFastmemModeName(Settings::DEFAULT_CPU_FASTMEM_MODE)).c_str())
      .value_or(Settings::DEFAULT_CPU_FASTMEM_MODE);
  const bool cpu_recompiler = (cpu_execution_mode == CPUExecutionMode::Recompiler);
  const bool cpu_fastmem_rewrite = (cpu_recompiler && cpu_fastmem_mode == CPUFastmemMode::MMap);

  const GPURenderer gpu_renderer =
    Settings::ParseRendererName(
      si.GetStringValue("GPU", "Renderer", Settings::GetRendererName(Settings::DEFAULT_GPU_RENDERER)).c_str())
      .value_or(Settings::DEFAULT_GPU_RENDERER);
  const bool hardware_renderer = (gpu_renderer != GPURenderer::Software);
  const bool pgxp_enable = (hardware_renderer && si.GetBoolValue("GPU", "PGXPEnable", false));
  const bool support_perspective = pgxp_enable;

  const MultitapMode multitap_mode =
    Settings::ParseMultitapModeName(si.GetStringValue("ControllerPorts", "MultitapMode", Settings::GetMultitapModeName(Settings::DEFAULT_MULTITAP_MODE)).c_str())
      .value_or(Settings::DEFAULT_MULTITAP_MODE);

  const bool vram_rewrite_replacements = (hardware_renderer && si.GetBoolValue("TextureReplacements", "EnableVRAMWriteReplacements", false));
  const bool cdrom_preload_enable = si.GetBoolValue("CDROM", "LoadImageToRAM", false);

  const DisplayAspectRatio aspect_ratio =
    Settings::ParseDisplayAspectRatio(
      si.GetStringValue("Display", "AspectRatio", Settings::GetDisplayAspectRatioName(Settings::DEFAULT_DISPLAY_ASPECT_RATIO)).c_str())
      .value_or(Settings::DEFAULT_DISPLAY_ASPECT_RATIO);
  const bool custom_aspect_ratio = (aspect_ratio == DisplayAspectRatio::Custom);

  const bool pgxp_depth_buffer_enable = (pgxp_enable && si.GetBoolValue("GPU", "PGXPDepthBuffer", false));

  if (!controller)
  {
    if (cpu_execution_mode == cpu_execution_mode_prev && cpu_fastmem_mode == cpu_fastmem_mode_prev && hardware_renderer == hardware_renderer_prev &&
        pgxp_enable == pgxp_enable_prev && support_perspective == support_perspective_prev && multitap_mode == multitap_mode_prev &&
        vram_rewrite_replacements == vram_rewrite_replacements_prev && cdrom_preload_enable == cdrom_preload_enable_prev &&
        aspect_ratio == aspect_ratio_prev && pgxp_depth_buffer_enable == pgxp_depth_buffer_enable_prev
        )
    {
      return false;
    }
  }

  cpu_execution_mode_prev = cpu_execution_mode;
  cpu_fastmem_mode_prev = cpu_fastmem_mode;
  hardware_renderer_prev = hardware_renderer;
  pgxp_enable_prev = pgxp_enable;
  support_perspective_prev = support_perspective;
  multitap_mode_prev = multitap_mode;
  vram_rewrite_replacements_prev = vram_rewrite_replacements;
  cdrom_preload_enable_prev = cdrom_preload_enable;
  aspect_ratio_prev = aspect_ratio;
  pgxp_depth_buffer_enable_prev = pgxp_depth_buffer_enable;

  struct ecr_core_option_display option_display;

  option_display.visible = cpu_recompiler;
  option_display.key = "ecr_CPU_RecompilerICache";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
  option_display.key = "ecr_CPU_RecompilerBlockLinking";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
  option_display.key = "ecr_CPU_RecompilerMemoryExceptions";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
  option_display.key = "ecr_CPU_FastmemMode";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);

  option_display.visible = cpu_fastmem_rewrite;
  option_display.key = "ecr_CPU_FastmemRewrite";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);

  option_display.visible = hardware_renderer;
  option_display.key = "ecr_GPU_UseSoftwareRendererForReadbacks";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
  option_display.key = "ecr_GPU_MSAA";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
  option_display.key = "ecr_GPU_TrueColor";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
  option_display.key = "ecr_GPU_ScaledDithering";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
  option_display.key = "ecr_GPU_ChromaSmoothing24Bit";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
  option_display.key = "ecr_GPU_TextureFilter";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
  option_display.key = "ecr_GPU_DownsampleMode";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
  option_display.key = "ecr_GPU_ResolutionScale";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
  option_display.key = "ecr_TextureReplacements_EnableVRAMWriteReplacements";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
  option_display.key = "ecr_GPU_PGXPEnable";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);

  option_display.visible = pgxp_enable;
  option_display.key = "ecr_GPU_PGXPCulling";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
  option_display.key = "ecr_GPU_PGXPTextureCorrection";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
  option_display.key = "ecr_GPU_PGXPDepthBuffer";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
  option_display.key = "ecr_GPU_PGXPVertexCache";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
  option_display.key = "ecr_GPU_PGXPCPU";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
  option_display.key = "ecr_GPU_PGXPPreserveProjFP";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
  option_display.key = "ecr_GPU_PGXPTolerance";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);

  option_display.visible = support_perspective;
  option_display.key = "ecr_GPU_PGXPColorCorrection";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);

  option_display.visible = vram_rewrite_replacements;
  option_display.key = "ecr_TextureReplacements_PreloadTextures";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);

  option_display.visible = !cdrom_preload_enable;
  option_display.key = "ecr_CDROM_PreCacheCHD";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);

  option_display.visible = pgxp_depth_buffer_enable;
  option_display.key = "ecr_GPU_PGXPDepthClearThreshold";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);

  for (uint32_t i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
  {
    if (multitap_mode == MultitapMode::Port1Only || multitap_mode == MultitapMode::Port2Only)
      port_allowed = (i < 5);
    else if (multitap_mode == MultitapMode::BothPorts)
      port_allowed = true;
    else
      port_allowed = (i < 2);

    const uint32_t active_controller = pad_device[i];
    const bool analog_active = (port_allowed && (active_controller == ECR_DEVICE_PS_DUALSHOCK || active_controller == ECR_DEVICE_PS_ANALOG_JOYSTICK ||
                                active_controller == ECR_DEVICE_PS_NEGCON || active_controller == ECR_DEVICE_PS_NEGCON_RUMBLE));
    const bool dualshock_active = (port_allowed && active_controller == ECR_DEVICE_PS_DUALSHOCK);
    const bool negcon_active = (port_allowed && (active_controller == ECR_DEVICE_PS_NEGCON || active_controller == ECR_DEVICE_PS_NEGCON_RUMBLE));
    const bool guncon_active = (port_allowed && active_controller == ECR_DEVICE_PS_GUNCON);

    option_display.visible = analog_active;
    option_display.key = (TinyString::FromFormat("ecr_Controller%u_AxisScale", (i + 1)));
    g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
    option_display.key = (TinyString::FromFormat("ecr_Controller%u_VibrationBias", (i + 1)));
    g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);

    option_display.visible = dualshock_active;
    option_display.key = (TinyString::FromFormat("ecr_Controller%u_AnalogDPadInDigitalMode", (i + 1)));
    g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
    option_display.key = (TinyString::FromFormat("ecr_Controller%u_ForceAnalog", (i + 1)));
    g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);

    option_display.visible = negcon_active;
    option_display.key = (TinyString::FromFormat("ecr_Controller%u_SteeringDeadzone", (i + 1)));
    g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
    option_display.key = (TinyString::FromFormat("ecr_Controller%u_TwistResponse", (i + 1)));
    g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);

    option_display.visible = guncon_active;
    option_display.key = (TinyString::FromFormat("ecr_Controller%u_XScale", (i + 1)));
    g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
    option_display.key = (TinyString::FromFormat("ecr_Controller%u_YScale", (i + 1)));
    g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
  }

  const bool guncon_aspect = (pad_device[0] == ECR_DEVICE_PS_GUNCON || pad_device[1] == ECR_DEVICE_PS_GUNCON);
  const bool show_custom_ar = (!guncon_aspect && custom_aspect_ratio);

  option_display.visible = guncon_aspect;
  option_display.key = "ecr_Controller_ShowCrosshair";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);

  option_display.visible = !guncon_aspect;
  option_display.key = "ecr_Display_AspectRatio";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);

  option_display.visible = show_custom_ar;
  option_display.key = "ecr_Display_CustomAspectRatioNumerator";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);
  option_display.key = "ecr_Display_CustomAspectRatioDenominator";
  g_ecr_environment_callback(ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display);

  return true;
}
bool HostInterface::HasCoreVariablesChanged()
{
  bool changed = false;
  return (g_ecr_environment_callback(ECR_ENVIRONMENT_GET_VARIABLE_UPDATE, &changed) && changed);
}

std::string HostInterface::GetBIOSDirectory()
{
  // Assume BIOS files are located in system directory.
  const char* system_directory = nullptr;
  if (!g_ecr_environment_callback(ECR_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &system_directory))
    return {};
  return system_directory;
}

void HostInterface::LoadSettings()
{
  LibecrSettingsInterface si;
  g_settings.Load(si);

  // turn percentage into fraction for overclock
  const uint32_t overclock_percent = static_cast<uint32_t>(std::max(si.GetIntValue("CPU", "Overclock", 100), 1));
  Settings::CPUOverclockPercentToFraction(overclock_percent, &g_settings.cpu_overclock_numerator,
                                          &g_settings.cpu_overclock_denominator);
  g_settings.cpu_overclock_enable = (overclock_percent != 100);
  g_settings.UpdateOverclockActive();

  // convert msaa settings
  const std::string msaa = si.GetStringValue("GPU", "MSAA", "1");
  g_settings.gpu_multisamples = StringUtil::FromChars<uint32_t>(msaa).value_or(1);
  g_settings.gpu_per_sample_shading = StringUtil::EndsWith(msaa, "-ssaa");

  for (uint32_t i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
  {
    // workaround to make sure controller specific settings don't require a re-init
    switch (pad_device[i])
    {
      case ECR_DEVICE_JOYPAD:
      case ECR_DEVICE_PS_CONTROLLER:
        g_settings.controller_types[i] = ControllerType::DigitalController;
        break;

      case ECR_DEVICE_PS_DUALSHOCK:
        g_settings.controller_types[i] = ControllerType::AnalogController;
        break;

      case ECR_DEVICE_PS_ANALOG_JOYSTICK:
        g_settings.controller_types[i] = ControllerType::AnalogJoystick;
        break;

      case ECR_DEVICE_PS_NEGCON:
        g_settings.controller_types[i] = ControllerType::NeGcon;
        break;

      case ECR_DEVICE_PS_NEGCON_RUMBLE:
        g_settings.controller_types[i] = ControllerType::NeGconRumble;
        break;

      case ECR_DEVICE_PS_GUNCON:
        g_settings.controller_types[i] = ControllerType::NamcoGunCon;
        break;

      case ECR_DEVICE_PS_MOUSE:
        g_settings.controller_types[i] = ControllerType::PlayStationMouse;
        break;

      case ECR_DEVICE_NONE:
      default:
        g_settings.controller_types[i] = ControllerType::None;
        break;
    }
    // Ensure we don't use the standalone memcard directory in shared mode.
    g_settings.memory_card_paths[i] = GetSharedMemoryCardPath(i);
  }
}

void HostInterface::UpdateSettings()
{
  // The renderer reads the settings while it draws, and the sound while it is mixed.
  const GPU::RendererPause pause;
  g_spu.FinishPendingSamples();

  Settings old_settings(std::move(g_settings));
  LoadSettings();
  ApplyGameSettings();

  if (System::IsValid())
  {
    if (g_settings.gpu_renderer != old_settings.gpu_renderer)
    {
      ReportFormattedMessage("Renderer switch pending, please restart the core to apply.");
      g_settings.gpu_renderer = old_settings.gpu_renderer;
    }
  }

  FixIncompatibleSettings(false);

  if (System::IsValid())
  {
    const bool resolution_scale_changed =
      (g_settings.gpu_resolution_scale != old_settings.gpu_resolution_scale);
    const bool downsample_mode_changed =
      (g_settings.gpu_downsample_mode != old_settings.gpu_downsample_mode);

    if ((resolution_scale_changed || downsample_mode_changed) &&
        g_settings.gpu_renderer != GPURenderer::Software)
    {
      // ECR_ENVIRONMENT_SET_SYSTEM_AV_INFO is heavy: most ECR
      // frontends respond to it by tearing down the hardware
      // rendering context (swapchain, FBOs, the lot) and asking the
      // core to rebuild from scratch. On Vulkan with the new
      // dimensioned batch pipeline cache, that is catastrophic - it
      // wipes every filter / true_color / scaled_dithering sub-cube
      // the worker has built up and forces a several-second cold-
      // cache warm-up.
      //
      // We only need the heavy path when geometry.max_width /
      // max_height ACTUALLY change. Per ECR spec
      // SET_SYSTEM_AV_INFO is the only way to grow those.
      // SET_GEOMETRY explicitly ignores max changes but updates base
      // dimensions and aspect ratio without driver reinit.
      //
      // GetSystemAVInfo locks max to gpu_resolution_scale, so only
      // a true resolution_scale change moves max. Downsample mode
      // moves base only (Box -> base / N, otherwise base * N). The
      // SET_GEOMETRY path is correct - and crucial - for any
      // downsample-only change.
      if (resolution_scale_changed)
      {
        ReportMessage("Resolution changed, updating system AV info...");
        UpdateSystemAVInfo(true);

        if (!g_settings.IsUsingSoftwareRenderer())
        {
          if (!m_hw_render_callback_valid)
            RequestHardwareRendererContext();
          else if (!m_using_hardware_renderer)
            SwitchToHardwareRenderer();
        }
      }
      else
      {
        // Downsample-only change. Just update base / aspect via
        // SET_GEOMETRY; no driver reinit, no swapchain rebuild, no
        // batch pipeline cache wipe. GPU_HW_Vulkan::UpdateSettings
        // handles the downsample resource swap in <2 ms via
        // CreateDownsampleResources / DestroyDownsampleResources.
        UpdateGeometry();
      }

      // The frontend may keep its hardware context when AV geometry changes.
      // Preserve the scale difference so the GPU rebuilds its own targets.
    }

    if (g_settings.memory_card_types[0] != old_settings.memory_card_types[0])
    {
      ReportFormattedMessage("Changing memory card 1 type will apply on core reload, to prevent save loss.");
      g_settings.memory_card_types[0] = old_settings.memory_card_types[0];
    }

    if (g_settings.gpu_use_software_renderer_for_readbacks != old_settings.gpu_use_software_renderer_for_readbacks)
    {
      if (g_settings.gpu_use_software_renderer_for_readbacks)
         ReportFormattedMessage("Enabling of software renderer for readbacks pending. Please restart the core to apply.");
      else
         ReportFormattedMessage("Disabling of software renderer for readbacks pending. Please restart the core to apply.");

      g_settings.gpu_use_software_renderer_for_readbacks = old_settings.gpu_use_software_renderer_for_readbacks;
    }

    if (g_settings.audio_fast_hook != old_settings.audio_fast_hook)
    {
      ReportFormattedMessage("Changing audio hook will apply on core reload.");
      g_settings.audio_fast_hook = old_settings.audio_fast_hook;
    }
  }

  CheckForSettingsChanges(old_settings);
}

void HostInterface::OnRunningGameChanged(const std::string& path, CDImage* image, const std::string& game_code,
                                                 const std::string& game_title)
{
  if (UpdateGameSettings())
    UpdateSettings();
}

void HostInterface::InitRumbleInterface()
{
  m_rumble_interface_valid = g_ecr_environment_callback(ECR_ENVIRONMENT_GET_RUMBLE_INTERFACE, &m_rumble_interface);
}

void HostInterface::UpdateControllers()
{
  g_ecr_input_poll_callback();

  for (uint32_t i = 0; i < NUM_CONTROLLER_AND_CARD_PORTS; i++)
  {
    switch (g_settings.controller_types[i])
    {
      case ControllerType::None:
        break;

      case ControllerType::DigitalController:
        UpdateControllersDigitalController(i);
        break;

      case ControllerType::AnalogController:
        UpdateControllersAnalogController(i);
        break;

      case ControllerType::AnalogJoystick:
        UpdateControllersAnalogJoystick(i);
        break;

      case ControllerType::NeGcon:
        UpdateControllersNeGcon(i);
        break;

      case ControllerType::NeGconRumble:
        UpdateControllersNeGconRumble(i);
        break;

      case ControllerType::NamcoGunCon:
        UpdateControllersNamcoGunCon(i);
        break;

      case ControllerType::PlayStationMouse:
        UpdateControllersPlayStationMouse(i);
        break;

      default:
        break;
    }

    // Ask the live device rather than the settings, so a pad swapped in mid-game is never cast wrongly.
    int analog_state = -1;
    if (const Controller* pad = System::GetController(i))
    {
      const ControllerType type = pad->GetType();
      if (type == ControllerType::AnalogController)
        analog_state = static_cast<const AnalogController*>(pad)->IsAnalogMode() ? 1 : 0;
      else if (type == ControllerType::DigitalController)
        analog_state = 0;
    }
    s_pad_analog_state[i].store(analog_state, std::memory_order_relaxed);
  }
}

void HostInterface::UpdateControllersDigitalController(uint32_t index)
{
  DigitalController* controller = static_cast<DigitalController*>(System::GetController(index));

  static constexpr std::array<std::pair<DigitalController::Button, uint32_t>, 14> mapping = {
    {{DigitalController::Button::Left, ECR_DEVICE_ID_JOYPAD_LEFT},
     {DigitalController::Button::Right, ECR_DEVICE_ID_JOYPAD_RIGHT},
     {DigitalController::Button::Up, ECR_DEVICE_ID_JOYPAD_UP},
     {DigitalController::Button::Down, ECR_DEVICE_ID_JOYPAD_DOWN},
     {DigitalController::Button::Circle, ECR_DEVICE_ID_JOYPAD_A},
     {DigitalController::Button::Cross, ECR_DEVICE_ID_JOYPAD_B},
     {DigitalController::Button::Triangle, ECR_DEVICE_ID_JOYPAD_X},
     {DigitalController::Button::Square, ECR_DEVICE_ID_JOYPAD_Y},
     {DigitalController::Button::Start, ECR_DEVICE_ID_JOYPAD_START},
     {DigitalController::Button::Select, ECR_DEVICE_ID_JOYPAD_SELECT},
     {DigitalController::Button::L1, ECR_DEVICE_ID_JOYPAD_L},
     {DigitalController::Button::L2, ECR_DEVICE_ID_JOYPAD_L2},
     {DigitalController::Button::R1, ECR_DEVICE_ID_JOYPAD_R},
     {DigitalController::Button::R2, ECR_DEVICE_ID_JOYPAD_R2}}};

  if (m_supports_input_bitmasks)
  {
    const uint16_t active = g_ecr_input_state_callback(index, ECR_DEVICE_JOYPAD, 0, ECR_DEVICE_ID_JOYPAD_MASK);
    for (const auto& it : mapping)
      controller->SetButtonState(it.first, (active & (static_cast<uint16_t>(1u) << it.second)) != 0u);
  }
  else
  {
    for (const auto& it : mapping)
    {
      const int16_t state = g_ecr_input_state_callback(index, ECR_DEVICE_JOYPAD, 0, it.second);
      controller->SetButtonState(it.first, state != 0);
    }
  }
}

void HostInterface::UpdateControllersAnalogController(uint32_t index)
{
  AnalogController* controller = static_cast<AnalogController*>(System::GetController(index));

  static constexpr std::array<std::pair<AnalogController::Button, uint32_t>, 16> button_mapping = {
    {{AnalogController::Button::Left, ECR_DEVICE_ID_JOYPAD_LEFT},
     {AnalogController::Button::Right, ECR_DEVICE_ID_JOYPAD_RIGHT},
     {AnalogController::Button::Up, ECR_DEVICE_ID_JOYPAD_UP},
     {AnalogController::Button::Down, ECR_DEVICE_ID_JOYPAD_DOWN},
     {AnalogController::Button::Circle, ECR_DEVICE_ID_JOYPAD_A},
     {AnalogController::Button::Cross, ECR_DEVICE_ID_JOYPAD_B},
     {AnalogController::Button::Triangle, ECR_DEVICE_ID_JOYPAD_X},
     {AnalogController::Button::Square, ECR_DEVICE_ID_JOYPAD_Y},
     {AnalogController::Button::Start, ECR_DEVICE_ID_JOYPAD_START},
     {AnalogController::Button::Select, ECR_DEVICE_ID_JOYPAD_SELECT},
     {AnalogController::Button::L1, ECR_DEVICE_ID_JOYPAD_L},
     {AnalogController::Button::L2, ECR_DEVICE_ID_JOYPAD_L2},
     {AnalogController::Button::L3, ECR_DEVICE_ID_JOYPAD_L3},
     {AnalogController::Button::R1, ECR_DEVICE_ID_JOYPAD_R},
     {AnalogController::Button::R2, ECR_DEVICE_ID_JOYPAD_R2},
     {AnalogController::Button::R3, ECR_DEVICE_ID_JOYPAD_R3}}};

  static constexpr std::array<std::pair<AnalogController::Axis, std::pair<uint32_t, uint32_t>>, 4> axis_mapping = {
    {{AnalogController::Axis::LeftX, {ECR_DEVICE_INDEX_ANALOG_LEFT, ECR_DEVICE_ID_ANALOG_X}},
     {AnalogController::Axis::LeftY, {ECR_DEVICE_INDEX_ANALOG_LEFT, ECR_DEVICE_ID_ANALOG_Y}},
     {AnalogController::Axis::RightX, {ECR_DEVICE_INDEX_ANALOG_RIGHT, ECR_DEVICE_ID_ANALOG_X}},
     {AnalogController::Axis::RightY, {ECR_DEVICE_INDEX_ANALOG_RIGHT, ECR_DEVICE_ID_ANALOG_Y}}}};

  // Read all 16 ECR_DEVICE_ID_JOYPAD_* buttons into a single uint16_t
  // bitmask so we can drive both SetButtonState() and the analog-mode
  // combo-press detection below from one source. The bitmask path
  // costs one callback into the ECR frontend; the fallback path
  // costs sixteen, but that's still strictly fewer than the previous
  // code, which made sixteen-or-one for the loop and then eight more
  // unconditionally for PadCombo_L1..PadCombo_Select.
  uint16_t active;
  if (m_supports_input_bitmasks)
  {
    active = g_ecr_input_state_callback(index, ECR_DEVICE_JOYPAD, 0, ECR_DEVICE_ID_JOYPAD_MASK);
  }
  else
  {
    active = 0u;
    for (uint32_t id = 0; id < 16u; id++)
    {
      if (g_ecr_input_state_callback(index, ECR_DEVICE_JOYPAD, 0, id) != 0)
        active |= static_cast<uint16_t>(1u << id);
    }
  }

  for (const auto& it : button_mapping)
    controller->SetButtonState(it.first, (active & (static_cast<uint16_t>(1u) << it.second)) != 0u);

  for (const auto& it : axis_mapping)
  {
    const int16_t state = g_ecr_input_state_callback(index, ECR_DEVICE_ANALOG, it.second.first, it.second.second);
    controller->SetAxisState(static_cast<int32_t>(it.first), std::clamp(static_cast<float>(state) / 32767.0f, -1.0f, 1.0f));
  }

  if (m_rumble_interface_valid && g_settings.controller_enable_rumble)
  {
    const uint16_t strong = static_cast<uint16_t>(static_cast<uint32_t>(controller->GetVibrationMotorStrength(0) * 65535.0f));
    const uint16_t weak = static_cast<uint16_t>(static_cast<uint32_t>(controller->GetVibrationMotorStrength(1) * 65535.0f));
    m_rumble_interface.set_rumble_state(index, ECR_RUMBLE_STRONG, strong);
    m_rumble_interface.set_rumble_state(index, ECR_RUMBLE_WEAK, weak);
  }

  // Derive the analog-mode combo-press flags from the bitmask we
  // already have, instead of re-querying the frontend eight more
  // times. Compiler will fold the shifts at compile time since the
  // ECR_DEVICE_ID_JOYPAD_* values are constants.
  const bool PadCombo_L1     = (active & (1u << ECR_DEVICE_ID_JOYPAD_L))      != 0u;
  const bool PadCombo_R1     = (active & (1u << ECR_DEVICE_ID_JOYPAD_R))      != 0u;
  const bool PadCombo_L2     = (active & (1u << ECR_DEVICE_ID_JOYPAD_L2))     != 0u;
  const bool PadCombo_R2     = (active & (1u << ECR_DEVICE_ID_JOYPAD_R2))     != 0u;
  const bool PadCombo_L3     = (active & (1u << ECR_DEVICE_ID_JOYPAD_L3))     != 0u;
  const bool PadCombo_R3     = (active & (1u << ECR_DEVICE_ID_JOYPAD_R3))     != 0u;
  const bool PadCombo_Start  = (active & (1u << ECR_DEVICE_ID_JOYPAD_START))  != 0u;
  const bool PadCombo_Select = (active & (1u << ECR_DEVICE_ID_JOYPAD_SELECT)) != 0u;
  int analog_press_status = 0;

  // Check if we're allowed to press the analog button, and then set the selected combo.
  if (!analog_pressed)
  {
    switch (g_settings.controller_analog_combo)
    {
      case 1:
        analog_press_status = (PadCombo_L1 && PadCombo_R1 && PadCombo_L3 && PadCombo_R3);
        break;

      case 2:
        analog_press_status = (PadCombo_L1 && PadCombo_R1 && PadCombo_L2 && PadCombo_R2 && PadCombo_Start && PadCombo_Select);
        break;

      case 3:
        analog_press_status = (PadCombo_L1 && PadCombo_R1 && PadCombo_Select);
        break;

      case 4:
        analog_press_status = (PadCombo_L1 && PadCombo_R1 && PadCombo_Start);
        break;

      case 5:
        analog_press_status = (PadCombo_L1 && PadCombo_R1 && PadCombo_L3);
        break;

      case 6:
        analog_press_status = (PadCombo_L1 && PadCombo_R1 && PadCombo_R3);
        break;

      case 7:
        analog_press_status = (PadCombo_L2 && PadCombo_R2 && PadCombo_Select);
        break;

      case 8:
        analog_press_status = (PadCombo_L2 && PadCombo_R2 && PadCombo_Start);
        break;

      case 9:
        analog_press_status = (PadCombo_L2 && PadCombo_R2 && PadCombo_L3);
        break;

      case 10:
        analog_press_status = (PadCombo_L2 && PadCombo_R2 && PadCombo_R3);
        break;

      case 11:
        analog_press_status = (PadCombo_L3 && PadCombo_R3);
        break;
    }
  }

  // Workaround for the fact it will otherwise spam the analog button.
  if (analog_press_status)
  {
    analog_index = index;
    analog_pressed = true;
    controller->SetButtonState(AnalogController::Button::Analog, (analog_press_status));
    analog_press_status = 0;
  }

  // Check if all possible combo buttons are released and the index matches the player slot.
  // Also make sure having another DualShock plugged in doesn't prematurely clear the button block.
  if (((uint32_t)analog_index == index) && analog_pressed &&
       !PadCombo_L1 && !PadCombo_R1 && !PadCombo_L2 && !PadCombo_R2 && !PadCombo_L3 && !PadCombo_R3 && !PadCombo_Start && !PadCombo_Select)
  {
    analog_pressed = false;
    analog_index = -1;
  }
}

void HostInterface::UpdateControllersAnalogJoystick(uint32_t index)
{
  AnalogJoystick* controller = static_cast<AnalogJoystick*>(System::GetController(index));

  static constexpr std::array<std::pair<AnalogJoystick::Button, uint32_t>, 16> button_mapping = {
    {{AnalogJoystick::Button::Left, ECR_DEVICE_ID_JOYPAD_LEFT},
     {AnalogJoystick::Button::Right, ECR_DEVICE_ID_JOYPAD_RIGHT},
     {AnalogJoystick::Button::Up, ECR_DEVICE_ID_JOYPAD_UP},
     {AnalogJoystick::Button::Down, ECR_DEVICE_ID_JOYPAD_DOWN},
     {AnalogJoystick::Button::Circle, ECR_DEVICE_ID_JOYPAD_A},
     {AnalogJoystick::Button::Cross, ECR_DEVICE_ID_JOYPAD_B},
     {AnalogJoystick::Button::Triangle, ECR_DEVICE_ID_JOYPAD_X},
     {AnalogJoystick::Button::Square, ECR_DEVICE_ID_JOYPAD_Y},
     {AnalogJoystick::Button::Start, ECR_DEVICE_ID_JOYPAD_START},
     {AnalogJoystick::Button::Select, ECR_DEVICE_ID_JOYPAD_SELECT},
     {AnalogJoystick::Button::L1, ECR_DEVICE_ID_JOYPAD_L},
     {AnalogJoystick::Button::L2, ECR_DEVICE_ID_JOYPAD_L2},
     {AnalogJoystick::Button::L3, ECR_DEVICE_ID_JOYPAD_L3},
     {AnalogJoystick::Button::R1, ECR_DEVICE_ID_JOYPAD_R},
     {AnalogJoystick::Button::R2, ECR_DEVICE_ID_JOYPAD_R2},
     {AnalogJoystick::Button::R3, ECR_DEVICE_ID_JOYPAD_R3}}};

  static constexpr std::array<std::pair<AnalogJoystick::Axis, std::pair<uint32_t, uint32_t>>, 4> axis_mapping = {
    {{AnalogJoystick::Axis::LeftX, {ECR_DEVICE_INDEX_ANALOG_LEFT, ECR_DEVICE_ID_ANALOG_X}},
     {AnalogJoystick::Axis::LeftY, {ECR_DEVICE_INDEX_ANALOG_LEFT, ECR_DEVICE_ID_ANALOG_Y}},
     {AnalogJoystick::Axis::RightX, {ECR_DEVICE_INDEX_ANALOG_RIGHT, ECR_DEVICE_ID_ANALOG_X}},
     {AnalogJoystick::Axis::RightY, {ECR_DEVICE_INDEX_ANALOG_RIGHT, ECR_DEVICE_ID_ANALOG_Y}}}};

  if (m_supports_input_bitmasks)
  {
    const uint16_t active = g_ecr_input_state_callback(index, ECR_DEVICE_JOYPAD, 0, ECR_DEVICE_ID_JOYPAD_MASK);
    for (const auto& it : button_mapping)
      controller->SetButtonState(it.first, (active & (static_cast<uint16_t>(1u) << it.second)) != 0u);
  }
  else
  {
    for (const auto& it : button_mapping)
    {
      const int16_t state = g_ecr_input_state_callback(index, ECR_DEVICE_JOYPAD, 0, it.second);
      controller->SetButtonState(it.first, state != 0);
    }
  }

  for (const auto& it : axis_mapping)
  {
    const int16_t state = g_ecr_input_state_callback(index, ECR_DEVICE_ANALOG, it.second.first, it.second.second);
    controller->SetAxisState(static_cast<int32_t>(it.first), std::clamp(static_cast<float>(state) / 32767.0f, -1.0f, 1.0f));
  }
}

void HostInterface::UpdateControllersNeGcon(uint32_t index)
{
  NeGcon* controller = static_cast<NeGcon*>(System::GetController(index));

  static constexpr std::array<std::pair<NeGcon::Button, uint32_t>, 8> button_mapping = {
    {{NeGcon::Button::Left, ECR_DEVICE_ID_JOYPAD_LEFT},
     {NeGcon::Button::Right, ECR_DEVICE_ID_JOYPAD_RIGHT},
     {NeGcon::Button::Up, ECR_DEVICE_ID_JOYPAD_UP},
     {NeGcon::Button::Down, ECR_DEVICE_ID_JOYPAD_DOWN},
     {NeGcon::Button::A, ECR_DEVICE_ID_JOYPAD_A},
     {NeGcon::Button::B, ECR_DEVICE_ID_JOYPAD_X},
     {NeGcon::Button::Start, ECR_DEVICE_ID_JOYPAD_START},
     {NeGcon::Button::R, ECR_DEVICE_ID_JOYPAD_R}}};

  static constexpr std::array<std::pair<NeGcon::Axis, std::pair<uint32_t, uint32_t>>, 4> axis_mapping = {
    {{NeGcon::Axis::Steering, {ECR_DEVICE_INDEX_ANALOG_LEFT, ECR_DEVICE_ID_ANALOG_X}},
     {NeGcon::Axis::I, {ECR_DEVICE_INDEX_ANALOG_BUTTON, ECR_DEVICE_ID_JOYPAD_B}},
     {NeGcon::Axis::II, {ECR_DEVICE_INDEX_ANALOG_BUTTON, ECR_DEVICE_ID_JOYPAD_Y}},
     {NeGcon::Axis::L, {ECR_DEVICE_INDEX_ANALOG_BUTTON, ECR_DEVICE_ID_JOYPAD_L}}}};

  if (m_supports_input_bitmasks)
  {
    const uint16_t active = g_ecr_input_state_callback(index, ECR_DEVICE_JOYPAD, 0, ECR_DEVICE_ID_JOYPAD_MASK);
    for (const auto& it : button_mapping)
      controller->SetButtonState(it.first, (active & (static_cast<uint16_t>(1u) << it.second)) != 0u);
  }
  else
  {
    for (const auto& it : button_mapping)
    {
      const int16_t state = g_ecr_input_state_callback(index, ECR_DEVICE_JOYPAD, 0, it.second);
      controller->SetButtonState(it.first, state != 0);
    }
  }

  for (const auto& it : axis_mapping)
  {
    int16_t state = g_ecr_input_state_callback(index, ECR_DEVICE_ANALOG, it.second.first, it.second.second);
    if (state == 0 && it.second.second == ECR_DEVICE_ID_JOYPAD_B)
    {
        state = g_ecr_input_state_callback(index, ECR_DEVICE_ANALOG, it.second.first, ECR_DEVICE_ID_JOYPAD_R2);
    }
    else if (state == 0 && it.second.second == ECR_DEVICE_ID_JOYPAD_Y)
    {
        state = g_ecr_input_state_callback(index, ECR_DEVICE_ANALOG, it.second.first, ECR_DEVICE_ID_JOYPAD_L2);
    }

    controller->SetAxisState(static_cast<int32_t>(it.first), std::clamp(static_cast<float>(state) / 32767.0f, -1.0f, 1.0f));
  }

}

void HostInterface::UpdateControllersNeGconRumble(uint32_t index)
{
  NeGconRumble* controller = static_cast<NeGconRumble*>(System::GetController(index));

  static constexpr std::array<std::pair<NeGconRumble::Button, uint32_t>, 8> button_mapping = {
    {{NeGconRumble::Button::Left, ECR_DEVICE_ID_JOYPAD_LEFT},
     {NeGconRumble::Button::Right, ECR_DEVICE_ID_JOYPAD_RIGHT},
     {NeGconRumble::Button::Up, ECR_DEVICE_ID_JOYPAD_UP},
     {NeGconRumble::Button::Down, ECR_DEVICE_ID_JOYPAD_DOWN},
     {NeGconRumble::Button::A, ECR_DEVICE_ID_JOYPAD_A},
     {NeGconRumble::Button::B, ECR_DEVICE_ID_JOYPAD_X},
     {NeGconRumble::Button::Start, ECR_DEVICE_ID_JOYPAD_START},
     {NeGconRumble::Button::R, ECR_DEVICE_ID_JOYPAD_R}}};

  static constexpr std::array<std::pair<NeGconRumble::Axis, std::pair<uint32_t, uint32_t>>, 4> axis_mapping = {
    {{NeGconRumble::Axis::Steering, {ECR_DEVICE_INDEX_ANALOG_LEFT, ECR_DEVICE_ID_ANALOG_X}},
     {NeGconRumble::Axis::I, {ECR_DEVICE_INDEX_ANALOG_BUTTON, ECR_DEVICE_ID_JOYPAD_B}},
     {NeGconRumble::Axis::II, {ECR_DEVICE_INDEX_ANALOG_BUTTON, ECR_DEVICE_ID_JOYPAD_Y}},
     {NeGconRumble::Axis::L, {ECR_DEVICE_INDEX_ANALOG_BUTTON, ECR_DEVICE_ID_JOYPAD_L}}}};

  // Same pattern as UpdateControllersAnalogController - read once into
  // a uint16_t bitmask (one ECR callback when the frontend supports it,
  // eight buttons via the fallback loop when not), then drive both the
  // SetButtonState pass and the analog-mode-toggle detection from it
  // without re-querying.
  uint16_t active;
  if (m_supports_input_bitmasks)
  {
    active = g_ecr_input_state_callback(index, ECR_DEVICE_JOYPAD, 0, ECR_DEVICE_ID_JOYPAD_MASK);
  }
  else
  {
    active = 0u;
    for (uint32_t id = 0; id < 16u; id++)
    {
      if (g_ecr_input_state_callback(index, ECR_DEVICE_JOYPAD, 0, id) != 0)
        active |= static_cast<uint16_t>(1u << id);
    }
  }

  for (const auto& it : button_mapping)
    controller->SetButtonState(it.first, (active & (static_cast<uint16_t>(1u) << it.second)) != 0u);

  for (const auto& it : axis_mapping)
  {
    int16_t state = g_ecr_input_state_callback(index, ECR_DEVICE_ANALOG, it.second.first, it.second.second);
    if (state == 0 && it.second.second == ECR_DEVICE_ID_JOYPAD_B)
    {
        state = g_ecr_input_state_callback(index, ECR_DEVICE_ANALOG, it.second.first, ECR_DEVICE_ID_JOYPAD_R2);
    }
    else if (state == 0 && it.second.second == ECR_DEVICE_ID_JOYPAD_Y)
    {
        state = g_ecr_input_state_callback(index, ECR_DEVICE_ANALOG, it.second.first, ECR_DEVICE_ID_JOYPAD_L2);
    }

    controller->SetAxisState(static_cast<int32_t>(it.first), std::clamp(static_cast<float>(state) / 32767.0f, -1.0f, 1.0f));
  }

  if (m_rumble_interface_valid && g_settings.controller_enable_rumble)
  {
    const uint16_t strong = static_cast<uint16_t>(static_cast<uint32_t>(controller->GetVibrationMotorStrength(0) * 65535.0f));
    const uint16_t weak = static_cast<uint16_t>(static_cast<uint32_t>(controller->GetVibrationMotorStrength(1) * 65535.0f));
    m_rumble_interface.set_rumble_state(index, ECR_RUMBLE_STRONG, strong);
    m_rumble_interface.set_rumble_state(index, ECR_RUMBLE_WEAK, weak);
  }

  // All this is retained from UpdateControllersAnalogController because we can't map the Analog button normally due to input spam...
  const bool Analog_Select = (active & (1u << ECR_DEVICE_ID_JOYPAD_SELECT)) != 0u;
  int analog_press_status = 0;

  // Check if we're allowed to press the analog button, and then set the selected combo.
  if (!analog_pressed)
    analog_press_status = Analog_Select;

  // Workaround for the fact it will otherwise spam the analog button.
  if (analog_press_status)
  {
    analog_index = index;
    analog_pressed = true;
    controller->SetButtonState(NeGconRumble::Button::Analog, (analog_press_status));
    analog_press_status = 0;
  }

  // Check if all possible combo buttons are released and the index matches the player slot.
  // Also make sure having another DualShock plugged in doesn't prematurely clear the button block.
  if (((uint32_t)analog_index == index) && analog_pressed && !Analog_Select)
  {
    analog_pressed = false;
    analog_index = -1;
  }

}

void HostInterface::UpdateControllersNamcoGunCon(uint32_t index)
{
  NamcoGunCon* controller = static_cast<NamcoGunCon*>(System::GetController(index));

  static constexpr std::array<std::pair<NamcoGunCon::Button, uint32_t>, 4> button_mapping = {
    {{NamcoGunCon::Button::Trigger, ECR_DEVICE_ID_LIGHTGUN_TRIGGER},
     {NamcoGunCon::Button::ShootOffscreen, ECR_DEVICE_ID_LIGHTGUN_RELOAD},
     {NamcoGunCon::Button::A, ECR_DEVICE_ID_LIGHTGUN_AUX_A},
     {NamcoGunCon::Button::B, ECR_DEVICE_ID_LIGHTGUN_AUX_B}}};

  for (const auto& it : button_mapping)
  {
    const int16_t state = g_ecr_input_state_callback(index, ECR_DEVICE_LIGHTGUN, 0, it.second);
    controller->SetButtonState(it.first, state != 0);
  }

  // Mouse range is between -32767 & 32767
  const int16_t gun_x = g_ecr_input_state_callback(index, ECR_DEVICE_LIGHTGUN, 0, ECR_DEVICE_ID_LIGHTGUN_SCREEN_X);
  const int16_t gun_y = g_ecr_input_state_callback(index, ECR_DEVICE_LIGHTGUN, 0, ECR_DEVICE_ID_LIGHTGUN_SCREEN_Y);
  const bool offscreen =
    g_ecr_input_state_callback(index, ECR_DEVICE_LIGHTGUN, 0, ECR_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN) != 0;
  const int32_t pos_x = offscreen ? 0 : (((static_cast<int32_t>(gun_x) + 0x7FFF) * m_display->GetWindowWidth())  / 0xFFFF);
  const int32_t pos_y = offscreen ? 0 : (((static_cast<int32_t>(gun_y) + 0x7FFF) * m_display->GetWindowHeight()) / 0xFFFF);

  // The cached display mouse position is what NamcoGunCon::UpdatePosition
  // reads during a SIO Transfer to compute the gun's beam-tick / scanline
  // pair, so the host position is part of the PSX-visible input fingerprint
  // that runahead has to track. A position change with no button change
  // would otherwise leave s_runahead_replay_pending false and the replayed
  // simulation would aim at last frame's pixel.
  if (pos_x != m_display->GetMousePositionX() || pos_y != m_display->GetMousePositionY())
    System::SetRunaheadReplayFlag();
  m_display->SetMousePosition(pos_x, pos_y);
  // Cache the normalized 16-bit gun state for the HW renderers. They
  // use it to draw the cursor overlay at their own render-target
  // resolution; reading input again from inside Render() would be
  // a second input_state call without an intervening poll, which is
  // undefined per the ECR spec.
  m_display->SetLightgunState(gun_x, gun_y, offscreen);

}

void HostInterface::UpdateControllersPlayStationMouse(uint32_t index)
{
  PlayStationMouse* controller = static_cast<PlayStationMouse*>(System::GetController(index));

  static constexpr std::array<std::pair<PlayStationMouse::Button, uint32_t>, 2> button_mapping = {
    {{PlayStationMouse::Button::Left, ECR_DEVICE_ID_MOUSE_LEFT},
     {PlayStationMouse::Button::Right, ECR_DEVICE_ID_MOUSE_RIGHT}}};

  for (const auto& it : button_mapping)
  {
    const int16_t state = g_ecr_input_state_callback(index, ECR_DEVICE_MOUSE, 0, it.second);
    controller->SetButtonState(it.first, state != 0);
  }

  const int16_t mouse_x = g_ecr_input_state_callback(index, ECR_DEVICE_MOUSE, 0, ECR_DEVICE_ID_MOUSE_X);
  const int16_t mouse_y = g_ecr_input_state_callback(index, ECR_DEVICE_MOUSE, 0, ECR_DEVICE_ID_MOUSE_Y);
  const int32_t pos_x = (m_display->GetMousePositionX() + mouse_x);
  const int32_t pos_y = (m_display->GetMousePositionY() + mouse_y);

  // PlayStationMouse::UpdatePosition reads the cached display position
  // during a SIO Transfer to compute the per-frame delta the PSX sees,
  // so a non-zero raw mouse delta is a PSX-visible input change.
  // Runahead has to know about it or the replay will see an outdated
  // mouse motion.
  if (mouse_x != 0 || mouse_y != 0)
    System::SetRunaheadReplayFlag();
  m_display->SetMousePosition(pos_x, pos_y);

}

bool HostInterface::UpdateCoreOptionsDisplayCallback()
{
  return P_THIS->UpdateCoreOptionsDisplay(false);
}

static std::optional<GPURenderer> EcrHwContextToRenderer(ecr_hw_context_type type)
{
  switch (type)
  {
    case ECR_HW_CONTEXT_OPENGL:
    case ECR_HW_CONTEXT_OPENGL_CORE:
    case ECR_HW_CONTEXT_OPENGLES3:
    case ECR_HW_CONTEXT_OPENGLES_VERSION:
      return GPURenderer::HardwareOpenGL;

    case ECR_HW_CONTEXT_VULKAN:
      return GPURenderer::HardwareVulkan;

    default:
      return std::nullopt;
  }
}

static std::optional<GPURenderer> RenderAPIToRenderer(HostDisplay::RenderAPI api)
{
  switch (api)
  {
    case HostDisplay::RenderAPI::OpenGL:
    case HostDisplay::RenderAPI::OpenGLES:
      return GPURenderer::HardwareOpenGL;

    case HostDisplay::RenderAPI::Vulkan:
      return GPURenderer::HardwareVulkan;

    default:
      return std::nullopt;
  }
}

bool HostInterface::RequestHardwareRendererContext()
{
  ecr_variable renderer_variable{"ecr_GPU_Renderer",
                                   Settings::GetRendererName(Settings::DEFAULT_GPU_RENDERER)};
  if (!g_ecr_environment_callback(ECR_ENVIRONMENT_GET_VARIABLE, &renderer_variable) || !renderer_variable.value)
    renderer_variable.value = Settings::GetRendererName(Settings::DEFAULT_GPU_RENDERER);

  GPURenderer renderer = Settings::ParseRendererName(renderer_variable.value).value_or(Settings::DEFAULT_GPU_RENDERER);
  unsigned preferred_renderer = 0;
  g_ecr_environment_callback(ECR_ENVIRONMENT_GET_PREFERRED_HW_RENDER, &preferred_renderer);
  if (std::strcmp(renderer_variable.value, "Auto") == 0)
  {
    std::optional<GPURenderer> preferred_gpu_renderer =
      EcrHwContextToRenderer(static_cast<ecr_hw_context_type>(preferred_renderer));
    if (preferred_gpu_renderer.has_value())
      renderer = preferred_gpu_renderer.value();
  }

  Log_InfoPrintf("Renderer = %s", Settings::GetRendererName(renderer));
  if (renderer == GPURenderer::Software)
  {
    m_hw_render_callback_valid = false;
    return false;
  }

  Log_InfoPrintf("Requesting hardware renderer context for %s", Settings::GetRendererName(renderer));

  m_hw_render_callback = {};
  m_hw_render_callback.context_reset = HardwareRendererContextReset;
  m_hw_render_callback.context_destroy = HardwareRendererContextDestroy;

  switch (renderer)
  {
    case GPURenderer::HardwareVulkan:
      m_hw_render_callback_valid = LibecrVulkanHostDisplay::RequestHardwareRendererContext(&m_hw_render_callback);
      break;

    case GPURenderer::HardwareOpenGL:
    {
      const bool prefer_gles =
        (preferred_renderer == ECR_HW_CONTEXT_OPENGLES2 || preferred_renderer == ECR_HW_CONTEXT_OPENGLES_VERSION);
      m_hw_render_callback_valid =
        LibecrOpenGLHostDisplay::RequestHardwareRendererContext(&m_hw_render_callback, prefer_gles);
    }
    break;

    default:
      Log_ErrorPrintf("Unhandled renderer %s", Settings::GetRendererName(renderer));
      m_hw_render_callback_valid = false;
      break;
  }

  return m_hw_render_callback_valid;
}

void HostInterface::HardwareRendererContextReset()
{
  Log_InfoPrintf("Hardware context reset, type = %u",
                 static_cast<unsigned>(g_host_interface_storage.m_hw_render_callback.context_type));

  g_host_interface_storage.m_hw_render_callback_valid = true;
  g_host_interface_storage.SwitchToHardwareRenderer();
}

void HostInterface::SwitchToHardwareRenderer()
{
  const GPU::RendererPause pause;

  struct ecr_system_av_info avi;
  g_host_interface_storage.GetSystemAVInfo(&avi, true);

  WindowInfo wi;
  wi.display_connection = &g_host_interface_storage.m_hw_render_callback;
  wi.surface_width      = avi.geometry.base_width;
  wi.surface_height     = avi.geometry.base_height;

  // use the existing device if we just resized the window
  std::optional<GPURenderer> renderer;
  std::unique_ptr<HostDisplay> display = std::move(m_hw_render_display);
  if (display)
  {
    Log_InfoPrintf("Using existing hardware display");
    renderer = RenderAPIToRenderer(display->GetRenderAPI());
    if (!display->ChangeRenderWindow(wi) || !display->CreateResources())
    {
      Log_ErrorPrintf("Failed to recreate resources after reinit");
      display->DestroyRenderDevice();
      display.reset();
    }
  }

  if (!display)
  {
    renderer = EcrHwContextToRenderer(m_hw_render_callback.context_type);
    if (!renderer.has_value())
    {
      Log_ErrorPrintf("Unknown context type %u", static_cast<unsigned>(m_hw_render_callback.context_type));
      return;
    }

    switch (renderer.value())
    {
      case GPURenderer::HardwareOpenGL:
        display = std::make_unique<LibecrOpenGLHostDisplay>();
        break;

      case GPURenderer::HardwareVulkan:
        display = std::make_unique<LibecrVulkanHostDisplay>();
        break;

      default:
        Log_ErrorPrintf("Unhandled renderer '%s'", Settings::GetRendererName(renderer.value()));
        return;
    }
    if (!display || !display->CreateRenderDevice(wi, {}, false, false) ||
        !display->InitializeRenderDevice(GetShaderCacheBasePath(), false, false))
    {
      Log_ErrorPrintf("Failed to create hardware host display");
      return;
    }
  }

  std::swap(display, g_host_interface_storage.m_display);
  System::RecreateGPU(renderer.value());
  display->DestroyRenderDevice();
  m_using_hardware_renderer = true;
}

void HostInterface::HardwareRendererContextDestroy()
{
  Log_InfoPrintf("Hardware context destroyed");

  const GPU::RendererPause pause;

  // switch back to software
  if (g_host_interface_storage.m_using_hardware_renderer)
    g_host_interface_storage.SwitchToSoftwareRenderer();

  if (g_host_interface_storage.m_hw_render_display)
  {
    g_host_interface_storage.m_hw_render_display->DestroyRenderDevice();
    g_host_interface_storage.m_hw_render_display.reset();
  }

  g_host_interface_storage.m_hw_render_callback_valid = false;
}

void HostInterface::SwitchToSoftwareRenderer()
{
  Log_InfoPrintf("Switching to software renderer");

  const GPU::RendererPause pause;

  // keep the hw renderer around in case we need it later
  // but keep it active until we've recreated the GPU so we can save the state
  std::unique_ptr<HostDisplay> save_display;
  if (m_using_hardware_renderer)
  {
    save_display = std::move(m_display);
    m_using_hardware_renderer = false;
  }

  struct ecr_system_av_info avi;
  g_host_interface_storage.GetSystemAVInfo(&avi, false);

  WindowInfo wi;
  wi.surface_width = avi.geometry.base_width;
  wi.surface_height = avi.geometry.base_height;

  m_display = std::make_unique<LibecrHostDisplay>();
  m_display->CreateRenderDevice(wi, {}, false, false);
  m_display->InitializeRenderDevice({}, false, false);
  System::RecreateGPU(GPURenderer::Software, false);

  if (save_display)
  {
    save_display->DestroyResources();
    m_hw_render_display = std::move(save_display);
  }
}

bool HostInterface::ChangeDisc(const char* path)
{
  if (!System::IsValid() || !path || !*path || !System::InsertMedia(path))
    return false;

  // InsertMedia opens the replacement before touching the current drive. A
  // rejected image leaves both the old media and all guest state intact.
  // Refresh the disk list only after success, including container sub-images.
  m_disk_control_info = {};
  m_disk_control_info.has_sub_images = System::HasMediaSubImages();
  m_disk_control_info.image_index = System::GetMediaSubImageIndex();
  if (m_disk_control_info.has_sub_images)
  {
    m_disk_control_info.sub_images_parent_path = System::GetMediaFileName();
    m_disk_control_info.image_count = System::GetMediaSubImageCount();
    for (uint32_t i = 0; i < m_disk_control_info.image_count; i++)
    {
      m_disk_control_info.image_paths.push_back(System::GetMediaSubImagePath(i));
      m_disk_control_info.image_labels.push_back(System::GetMediaSubImageTitle(i));
    }
  }
  else
  {
    const std::string image_path = System::GetMediaFileName();
    m_disk_control_info.image_count = 1;
    m_disk_control_info.image_paths.push_back(image_path);
    m_disk_control_info.image_labels.emplace_back(FileSystem::GetFileTitleFromPath(image_path));
  }
  return true;
}

bool HostInterface::DiskControlSetEjectState(bool ejected)
{
  if (System::IsShutdown())
    return false;

  if (ejected)
  {
    if (!System::HasMedia())
      return false;

    System::RemoveMedia();
  }
  else
  {
    if (System::HasMedia())
      return false;

    if (P_THIS->m_disk_control_info.has_sub_images)
    {
      if (!System::InsertMedia(P_THIS->m_disk_control_info.sub_images_parent_path.c_str()))
        return false;

      if (!System::SwitchMediaSubImage(P_THIS->m_disk_control_info.image_index))
        return false;
    }
    else if (!System::InsertMedia(P_THIS->m_disk_control_info.image_paths[P_THIS->m_disk_control_info.image_index].c_str()))
      return false;
  }

  return true;
}

bool HostInterface::DiskControlGetEjectState()
{
  if (System::IsShutdown())
    return false;

  return !System::HasMedia();
}

unsigned HostInterface::DiskControlGetImageIndex()
{
  return (unsigned)P_THIS->m_disk_control_info.image_index;
}

bool HostInterface::DiskControlSetImageIndex(unsigned index)
{
  if (System::IsShutdown() ||
      System::HasMedia() ||
      (index >= P_THIS->m_disk_control_info.image_count))
    return false;

  P_THIS->m_disk_control_info.image_index = (uint32_t)index;
  return true;
}

unsigned HostInterface::DiskControlGetNumImages()
{
  return (unsigned)P_THIS->m_disk_control_info.image_count;
}

bool HostInterface::DiskControlReplaceImageIndex(unsigned index, const ecr_game_info* info)
{
#define CASE_COMPARE strcasecmp

  if (System::IsShutdown() ||
      System::HasMedia() ||
      (index >= P_THIS->m_disk_control_info.image_count))
    return false;

  /* Multi-image content cannot be modified */
  if (P_THIS->m_disk_control_info.has_sub_images)
    return false;

  if (!info)
  {
    /* Remove specified image */
    P_THIS->m_disk_control_info.image_count--;

    if (index < P_THIS->m_disk_control_info.image_index)
      P_THIS->m_disk_control_info.image_index--;

    P_THIS->m_disk_control_info.image_paths.erase(
        P_THIS->m_disk_control_info.image_paths.begin() + index);
    P_THIS->m_disk_control_info.image_labels.erase(
        P_THIS->m_disk_control_info.image_labels.begin() + index);
    return true;
  }

  if (!info->path)
    return false;

  const char *extension = std::strrchr(info->path, '.');
  if (!extension)
    return false;

  /* We cannot 'insert' an M3U file
   * > New image must be 'single disk' content */
  if (CASE_COMPARE(extension, ".m3u") == 0)
    return false;

  const std::string_view image_label = FileSystem::GetFileTitleFromPath(info->path);
  if (image_label.empty())
    return false;

  P_THIS->m_disk_control_info.image_paths[index]  = info->path;
  P_THIS->m_disk_control_info.image_labels[index] = std::string(image_label);
  return true;
}

bool HostInterface::DiskControlAddImageIndex()
{
  if (System::IsShutdown())
    return false;

  /* Multi-image content cannot be modified */
  if (P_THIS->m_disk_control_info.has_sub_images)
    return false;

  P_THIS->m_disk_control_info.image_count++;
  P_THIS->m_disk_control_info.image_paths.push_back("");
  P_THIS->m_disk_control_info.image_labels.push_back("");
  return true;
}

bool HostInterface::DiskControlSetInitialImage(unsigned index, const char* path)
{
  /* Note: 'path' is ignored, since we cannot
   * determine the actual set path until after
   * content is loaded by the core emulation
   * code (at which point it is too late to
   * compare it with the value supplied here) */
  P_THIS->m_disk_control_info.initial_image_index = index;
  return true;
}

bool HostInterface::IsKnownMediaPath(const std::string& path) const
{
  size_t i;
  if (path.empty())
    return false;
  if (m_disk_control_info.has_sub_images && path == m_disk_control_info.sub_images_parent_path)
    return true;
  for (i = 0; i < m_disk_control_info.image_paths.size(); i++)
  {
    if (path == m_disk_control_info.image_paths[i])
      return true;
  }
  return false;
}

bool HostInterface::DiskControlGetImagePath(unsigned index, char* path, size_t len)
{
  if ((index >= P_THIS->m_disk_control_info.image_count) ||
      (index >= P_THIS->m_disk_control_info.image_paths.size()) ||
      P_THIS->m_disk_control_info.image_paths[index].empty())
    return false;

  strlcpy(path, P_THIS->m_disk_control_info.image_paths[index].c_str(), len);
  return true;
}

bool HostInterface::DiskControlGetImageLabel(unsigned index, char* label, size_t len)
{
  if ((index >= P_THIS->m_disk_control_info.image_count) ||
      (index >= P_THIS->m_disk_control_info.image_labels.size()) ||
      P_THIS->m_disk_control_info.image_labels[index].empty())
    return false;

  strlcpy(label, P_THIS->m_disk_control_info.image_labels[index].c_str(), len);
  return true;
}

void HostInterface::InitDiskControlInterface()
{
  unsigned version = 0;
  if (g_ecr_environment_callback(ECR_ENVIRONMENT_GET_DISK_CONTROL_INTERFACE_VERSION, &version) && version >= 1)
  {
    ecr_disk_control_ext_callback ext_cb = {
      &HostInterface::DiskControlSetEjectState, &HostInterface::DiskControlGetEjectState,
      &HostInterface::DiskControlGetImageIndex, &HostInterface::DiskControlSetImageIndex,
      &HostInterface::DiskControlGetNumImages,  &HostInterface::DiskControlReplaceImageIndex,
      &HostInterface::DiskControlAddImageIndex, &HostInterface::DiskControlSetInitialImage,
      &HostInterface::DiskControlGetImagePath,  &HostInterface::DiskControlGetImageLabel};
    if (g_ecr_environment_callback(ECR_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE, &ext_cb))
      return;
  }

  ecr_disk_control_callback cb = {
    &HostInterface::DiskControlSetEjectState, &HostInterface::DiskControlGetEjectState,
    &HostInterface::DiskControlGetImageIndex, &HostInterface::DiskControlSetImageIndex,
    &HostInterface::DiskControlGetNumImages,  &HostInterface::DiskControlReplaceImageIndex,
    &HostInterface::DiskControlAddImageIndex};
  if (!g_ecr_environment_callback(ECR_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE, &cb))
    Log_WarningPrint("Failed to set disk control interface");
}
