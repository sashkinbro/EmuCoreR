#pragma once
#include "common/util/string.h"
#include "core/system/settings.h"
#include "core/system/system.h"
#include "core/types.h"
#include <ecr_api.h>
#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

enum class LogLevel : uint8_t;

class LibecrAudioStream;
class ByteStream;
class CDImage;
class HostDisplay;

struct SystemBootParameters;

namespace BIOS {
struct ImageInfo;
}

namespace GameSettings {
struct Entry;
}

// HostInterface used to be an abstract base class with a single concrete
// subclass (LibecrHostInterface). The two-class layering predates the
// single-frontend build of ECR (derived from SwanStation / DuckStation) - but
// in this core, the only consumer is the ECR frontend, so the indirection
// bought nothing except a vtable on every method that used to be virtual.
//
// The two classes have been merged here. Methods that used to be on
// the base (BootSystem, GetBIOSImage, AddOSDMessage, the
// translation/error/OSD helpers, ...) are kept as plain non-virtual
// member functions; methods that used to be on the subclass (ecr_*,
// the controller update helpers, hardware renderer setup, the disk
// control callbacks) move in alongside them. Data members likewise.
class HostInterface
{
public:

  struct DiskControlInfo
  {
    bool has_sub_images;
    uint32_t initial_image_index;
    uint32_t image_index;
    uint32_t image_count;
    std::string sub_images_parent_path;
    std::vector<std::string> image_paths;
    std::vector<std::string> image_labels;
  };

  HostInterface();
  ~HostInterface();

  /// Access to host display.
  ALWAYS_INLINE HostDisplay* GetDisplay() const { return m_display.get(); }

  /// Access to host audio stream.
  ALWAYS_INLINE LibecrAudioStream* GetAudioStream() const { return m_audio_stream.get(); }

  ALWAYS_INLINE uint32_t GetResolutionScale() const
  {
    return (g_settings.gpu_downsample_mode == GPUDownsampleMode::Box) ? 1u : g_settings.gpu_resolution_scale;
  }

  /// Initializes the emulator frontend.
  bool Initialize();

  /// Shuts down the emulator frontend.
  void Shutdown();

  bool BootSystem(std::shared_ptr<SystemBootParameters> parameters);
  void ResetSystem();
  void DestroySystem();

  /* Whether path is content the frontend handed us (the loaded game or a disk control entry). */
  bool IsKnownMediaPath(const std::string& path) const;

  void ReportError(const char* message);
  void ReportMessage(const char* message);
  bool ConfirmMessage(const char* message);

  void ReportFormattedError(const char* format, ...) printflike(2, 3);
  void ReportFormattedMessage(const char* format, ...) printflike(2, 3);

  /// Adds OSD messages, duration is in seconds.
  void AddOSDMessage(std::string message, float duration = 2.0f);
  void AddFormattedOSDMessage(float duration, const char* format, ...) printflike(3, 4);

  /// Returns a path relative to the user directory.
  std::string GetUserDirectoryRelativePath(const char* format, ...) const printflike(2, 3);

  /// Displays a loading screen with the logo, rendered with ImGui. Use when executing possibly-time-consuming tasks
  /// such as compiling shaders when starting up.
  void DisplayLoadingScreen(const char* message, int progress_min = -1, int progress_max = -1, int progress_value = -1);

  /// Retrieves information about specified game from game list.
  void GetGameInfo(const char* path, CDImage* image, std::string* code, std::string* title);

  /// Returns the default path to a memory card.
  std::string GetSharedMemoryCardPath(uint32_t slot) const;

  /// Returns the default path to a memory card for a specific game.
  std::string GetGameMemoryCardPath(const char* game_code, uint32_t slot) const;

  /// Returns the path to the shader cache directory.
  std::string GetShaderCacheBasePath() const;

  /// Called when a memory card image was just flushed to disk after the guest
  /// wrote to it. The default implementation does nothing.
  enum class MemoryCardEvent : uint8_t
  {
    Saved,
    NotSaved,
    Replaced,
    Unreadable
  };
  virtual void OnMemoryCardEvent(const std::string& path, MemoryCardEvent event);

  /// Returns a setting value from the configuration.
  std::string GetStringSettingValue(const char* section, const char* key, const char* default_value = "");

  /// Returns a boolean setting from the configuration.
  bool GetBoolSettingValue(const char* section, const char* key, bool default_value = false);

  /// Returns an integer setting from the configuration.
  int GetIntSettingValue(const char* section, const char* key, int default_value = 0);

  /// Returns a float setting from the configuration.
  float GetFloatSettingValue(const char* section, const char* key, float default_value = 0.0f);

  /// Translates a string to the current language.
  TinyString TranslateString(const char* context, const char* str, const char* disambiguation = nullptr,
                             int n = -1) const;
  std::string TranslateStdString(const char* context, const char* str, const char* disambiguation = nullptr,
                                 int n = -1) const;

  /// Returns the path to the directory to search for BIOS images.
  std::string GetBIOSDirectory();

  /// Loads the BIOS image for the specified region.
  std::optional<std::vector<uint8_t>> GetBIOSImage(ConsoleRegion region);

  void OnRunningGameChanged(const std::string& path, CDImage* image, const std::string& game_code,
                            const std::string& game_title);

  bool UpdateSystemAVInfo(bool use_resolution_scale);
  bool UpdateCoreOptionsDisplay(bool controller);

  // Called by frontend
  void ecr_set_environment();
  void ecr_get_system_av_info(struct ecr_system_av_info* info);
  bool ecr_load_game(const struct ecr_game_info* game);
  bool ChangeDisc(const char* path);
  void ecr_set_controller_port_device(uint32_t port, uint32_t device);
  void ecr_run_frame();
  void ShowFrame();
  unsigned ecr_get_region();
  size_t ecr_serialize_size();
  bool ecr_serialize(void* data, size_t size);
  bool ecr_unserialize(const void* data, size_t size);
  void* ecr_get_memory_data(unsigned id);
  size_t ecr_get_memory_size(unsigned id);
  void ecr_cheat_reset();
  void ecr_cheat_set(unsigned index, bool enabled, const char* code);

  // Display + settings hook-ups (used to be virtual, now plain).
  void AcquireHostDisplay();
  void ReleaseHostDisplay();
  void OnControllerTypeChanged(uint32_t slot);

  /// Checks and fixes up any incompatible settings.
  void FixIncompatibleSettings(bool display_osd_messages);

  /// Checks for settings changes, std::move() the old settings away for comparing beforehand.
  void CheckForSettingsChanges(const Settings& old_settings);

private:
  /// Switches the GPU renderer by saving state, recreating the display window, and restoring state (if needed).
  void RecreateSystem();

  /// Updates software cursor state, based on controllers.
  void UpdateSoftwareCursor();

  std::optional<std::vector<uint8_t>> FindBIOSImageInDirectory(ConsoleRegion region, const char* directory);
  bool HasCoreVariablesChanged();
  void InitInterfaces();
  void InitLogging();
  void InitDiskControlInterface();
  void InitRumbleInterface();

  void LoadSettings();
  void UpdateSettings();
  void UpdateControllers();
  void UpdateControllersDigitalController(uint32_t index);
  void UpdateControllersAnalogController(uint32_t index);
  void UpdateControllersAnalogJoystick(uint32_t index);
  void UpdateControllersNeGcon(uint32_t index);
  void UpdateControllersNeGconRumble(uint32_t index);
  void UpdateControllersNamcoGunCon(uint32_t index);
  void UpdateControllersPlayStationMouse(uint32_t index);
  void GetSystemAVInfo(struct ecr_system_av_info* info, bool use_resolution_scale);
  void UpdateGeometry();
  void PresentFrame(bool show);
  void UpdateLogging();

  bool UpdateGameSettings();
  void ApplyGameSettings();

  static bool ECR_CALLCONV UpdateCoreOptionsDisplayCallback();

  // Hardware renderer setup.
  bool RequestHardwareRendererContext();
  void SwitchToHardwareRenderer();
  void SwitchToSoftwareRenderer();

  static void HardwareRendererContextReset();
  static void HardwareRendererContextDestroy();

  // Disk control callbacks
  static bool ECR_CALLCONV DiskControlSetEjectState(bool ejected);
  static bool ECR_CALLCONV DiskControlGetEjectState();
  static unsigned ECR_CALLCONV DiskControlGetImageIndex();
  static bool ECR_CALLCONV DiskControlSetImageIndex(unsigned index);
  static unsigned ECR_CALLCONV DiskControlGetNumImages();
  static bool ECR_CALLCONV DiskControlReplaceImageIndex(unsigned index, const ecr_game_info* info);
  static bool ECR_CALLCONV DiskControlAddImageIndex();
  static bool ECR_CALLCONV DiskControlSetInitialImage(unsigned index, const char* path);
  static bool ECR_CALLCONV DiskControlGetImagePath(unsigned index, char* path, size_t len);
  static bool ECR_CALLCONV DiskControlGetImageLabel(unsigned index, char* label, size_t len);

  std::unique_ptr<HostDisplay> m_display;
  std::unique_ptr<LibecrAudioStream> m_audio_stream;
  std::string m_user_directory;

  std::unique_ptr<GameSettings::Entry> m_game_settings;
  float m_last_aspect_ratio = 4.0f / 3.0f;
  // Tracks the most recently advertised vertical refresh so ecr_run_frame
  // can re-issue ECR_ENVIRONMENT_SET_SYSTEM_AV_INFO when the PSX changes
  // CRTC mode (e.g., NTSC <-> PAL). ECR_ENVIRONMENT_SET_GEOMETRY only
  // updates the geometry struct and the frontend never learns about the
  // new fps; an audio resampler driven by the stale ratio drifts.
  float m_last_vertical_frequency = 60.0f;

  /// A state was loaded and nothing has made its picture yet, see ShowFrame().
  bool m_display_outdated = false;

  std::array<uint32_t, NUM_CONTROLLER_AND_CARD_PORTS> pad_device = {ECR_DEVICE_JOYPAD};

  bool controller_dirty = false;

  ecr_hw_render_callback m_hw_render_callback = {};
  std::unique_ptr<HostDisplay> m_hw_render_display;
  bool m_hw_render_callback_valid = false;
  bool m_using_hardware_renderer = false;

  ecr_rumble_interface m_rumble_interface = {};
  bool m_rumble_interface_valid = false;
  bool m_supports_input_bitmasks = false;

  DiskControlInfo m_disk_control_info = {};
};

#define TRANSLATABLE(context, str) str

// The single HostInterface instance (storage) and the global pointer
// to it. The pointer is set in HostInterface's constructor and cleared
// in its destructor; pre-merge there used to be one each named
// g_libecr_host_interface (storage, of type LibecrHostInterface) and
// g_host_interface (pointer, of type HostInterface*). Both names had to
// exist because the abstract-base / concrete-subclass split required a
// separate concrete-typed singleton for the ECR entry-point
// callbacks to dispatch into. With the inheritance gone, that need
// goes away too, but the storage variable keeps the same role: every
// ecr_* function in libecr_host_interface.cpp dispatches
// into it.
extern HostInterface g_host_interface_storage;
extern HostInterface* g_host_interface;

// ECR callbacks
extern ecr_environment_t g_ecr_environment_callback;
extern ecr_video_refresh_t g_ecr_video_refresh_callback;
extern ecr_audio_sample_t g_ecr_audio_sample_callback;
extern ecr_audio_sample_batch_t g_ecr_audio_sample_batch_callback;
extern ecr_input_poll_t g_ecr_input_poll_callback;
extern ecr_input_state_t g_ecr_input_state_callback;

// Per-frame A/V skip flags driven by ECR_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE.
// When the frontend is running ahead via single-instance runahead (or fast-
// forwarding past audio for the same reason), it tells us per-frame to skip
// the video and/or audio output callbacks. We still simulate everything so
// the next "live" frame is correct - we just drop the frontend-side output
// for the discarded frames, avoiding audio glitches and wasted GPU work.
// Both default to false; see ecr_run_frame() for how they're refreshed.
extern bool g_ecr_skip_audio_this_frame;
