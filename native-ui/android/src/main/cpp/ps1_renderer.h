// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <GLES3/gl3.h>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <ctime>
#include <list>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ps1ui {

// Host bridge callbacks implemented in ps1_jni.cpp
void HostNotifyGameLaunch(const std::string& gamePath);
void HostNotifySaveLaunch(const std::string& gamePath, int slot);
void HostNotifyDeleteSave(const std::string& savePath);
void HostNotifyMemoryCardAction(int action);
void HostNotifyOpenGameSettings(const std::string& gamePath);
void HostNotifySettingsChanged(const int32_t* values, int count);
void HostNotifyExitRequested();
void HostPlaySfx(int kind);
void HostSetAudioSettings(bool keyTone, bool ambientSound);

bool HostRasterizeText(
    const std::string& text,
    float virtualFontSize,
    int style,
    float maxVirtualWidth,
    int maxLines,
    int align,
    float rasterScale,
    int& outTexW,
    int& outTexH,
    float& outLogW,
    float& outLogH,
    std::vector<uint8_t>& outRgba);

bool HostDecodeImage(
    const std::string& path,
    int maxDim,
    int& outW,
    int& outH,
    std::vector<uint8_t>& outRgba);

struct GameEntry {
    std::string title;
    std::string path;
    std::string serial;
    std::string coverPath;
    std::string sizeStr;
    std::string dateStr;
    int saveCount = 0;
    int latestSaveSlot = -1;
    std::string latestSavePath; // the disc the latest save belongs to
    int discCount = 1;
    std::vector<std::string> discLabels;
    std::vector<std::string> discPaths;
};

struct SaveEntry {
    std::string title;
    std::string slotLabel;
    int slotNum = 0;
    std::string dateStr;
    std::string sizeStr;
    std::string serial;
    std::string previewPath;
    std::string savePath;
    std::string gamePath;
};

struct MemoryCardEntry {
    std::string name;
    std::string sizeStr;
    std::string dateStr;
};

struct ShellSettings {
    int theme = 0;           // 0 = Classic Blue, 1 = PSone Silver, 2 = Original Slate
    int aspectMode = 0;      // 0 = Auto Full Screen, 1 = 16:9, 2 = 4:3
    int orbsMode = 0;        // 0 = Normal, 1 = Calm, 2 = Static
    int scanlinesMode = 0;   // 0 = Off, 1 = Subtle, 2 = Classic
    int bootAnimMode = 0;    // 0 = Full, 1 = Fast, 2 = Off
    bool keyTone = true;
    bool ambientSound = false;
    bool swapConfirm = false;
    bool touchControls = true;
    bool time24h = true;
    int dateFormat = 0;      // 0 = DD/MM/YYYY, 1 = MM/DD/YYYY, 2 = YYYY/MM/DD
    bool keepScreenOn = true;
};

struct SystemStatus {
    int batteryLevel = 100;
    bool batteryCharging = false;
    bool wifiConnected = false;
    bool bluetoothConnected = false;
    bool audioMuted = false;
    std::string freeStorage;
    std::string deviceName;
    std::string appVersion;
    std::string biosStatus;
    bool biosValid = true;
};

enum ScreenId {
    SCREEN_MAIN_MENU = 0,
    SCREEN_GAMES = 1,
    SCREEN_MEMORY_CARD = 2,
    SCREEN_SETTINGS = 3
};

// Matches Ps1ShellHost.CARD_*.
enum MemoryCardAction {
    CARD_NEXT_SLOT1 = 1,
    CARD_NEXT_SLOT2 = 2,
    CARD_SWAP = 3,
    CARD_CREATE_SLOT1 = 4,
    CARD_CREATE_SLOT2 = 5
};

enum OverlayId {
    OVERLAY_NONE = 0,
    OVERLAY_EXIT_CONFIRM = 1,
    OVERLAY_GAME_OPTIONS = 2,
    OVERLAY_GAME_INFO = 3,
    OVERLAY_DISC_PICKER = 4,
    OVERLAY_DELETE_CONFIRM = 5,
    OVERLAY_RESTORE_CONFIRM = 6,
    OVERLAY_SYSTEM_INFO = 7,
    OVERLAY_TOUCH_GUIDE = 8
};

enum KeyCode {
    KEY_UP = 0,
    KEY_DOWN = 1,
    KEY_LEFT = 2,
    KEY_RIGHT = 3,
    KEY_CONFIRM = 4,
    KEY_BACK = 5,
    KEY_OPTIONS = 6,
    KEY_SECONDARY = 7,
    KEY_PREV_TAB = 8,
    KEY_NEXT_TAB = 9,
    KEY_START = 10,
    KEY_HOLD_CONFIRM = 11 // a held OK of a TV remote
};

// Games list tab kind (not a position). Recent is shown only once a played game is in the library.
enum GameTab {
    GAME_TAB_ALL = 0,
    GAME_TAB_RECENT = 1
};

enum SfxKind {
    SFX_MOVE = 0,
    SFX_CONFIRM = 1,
    SFX_CANCEL = 2,
    SFX_ERROR = 3,
    SFX_BOOT_INTRO = 4,
    SFX_DISC_LAUNCH = 5
};

enum TextStyle {
    STYLE_HEADER = 0,
    STYLE_GRAFFITI = 1,
    STYLE_BODY = 2,
    STYLE_BODY_BOLD = 3,
    STYLE_MONO = 4
};

struct RgbaColor {
    float r, g, b, a;
};

class Ps1Renderer {
public:
    static constexpr float kScreenHeight = 540.0f;

    Ps1Renderer() = default;
    ~Ps1Renderer() = default;

    bool Init();
    void Shutdown();
    void Resize(int width, int height);
    void Draw();

    void OnKey(int key);
    void OnTouchDown(float normX, float normY);
    void OnTouchMove(float normX, float normY);
    void OnTouchUp(float normX, float normY);
    void OnTouchCancel();
    void OnTouchTwoFingerBack();
    void OnTouchLongPress(float normX, float normY);

    void SetStrings(std::unordered_map<std::string, std::string> strings);
    void SetGames(std::vector<GameEntry> games);
    void SetSaves(std::vector<SaveEntry> saves);
    void SetMemoryCards(
        std::string slot1Name,
        std::string slot1Size,
        std::string slot1Status,
        std::string slot2Name,
        std::string slot2Size,
        std::string slot2Status,
        std::vector<MemoryCardEntry> cards);
    void SetSettings(const ShellSettings& settings);
    void SetSystemStatus(const SystemStatus& status);
    void SetTouchMode(bool active, bool showTutorial);
    // On a TV: no touch rows, and the keys of a remote (arrows, OK, Back) are shown when one is in use.
    void SetTvMode(bool tv, bool remote);
    void SetGamesLoading(bool loading);
    void SetSavesLoading(bool loading);
    void TriggerTransition(int kind); // 0 = initial/boot, 1 = returned from game
    // Recently played game paths, most recent first. Drives the "Recent" games tab.
    void SetRecentGames(std::vector<std::string> paths);

    // The place in the shell as of the last drawn frame, for any thread. False until there is one.
    struct Place {
        int screen = 0;
        int mainIndex = 0;
        int gameTab = GAME_TAB_RECENT;
        int saveSlot = 0;
        std::string gamePath;
    };
    bool GetPlace(Place& out) const;
    void SetPlace(const Place& place);

private:
    struct Vertex {
        float x, y;
        float u, v;
        float r, g, b, a;
    };

    struct TextCacheEntry {
        GLuint tex = 0;
        float logW = 0.0f;
        float logH = 0.0f;
        std::list<std::string>::iterator lruIt{};
    };

    struct ImageCacheEntry {
        GLuint tex = 0;
        int w = 0;
        int h = 0;
        std::list<std::string>::iterator lruIt{};
    };

    enum HitKind {
        HIT_MAIN_ROW = 1,
        HIT_GAME_ROW = 2,
        HIT_GAME_START = 3,
        HIT_GAME_CONTINUE = 4,
        HIT_GAME_OPTIONS = 5,
        HIT_MC_TAB = 6,
        HIT_MC_BLOCK = 7,
        HIT_MC_ACTION = 8,
        HIT_MC_PAGE_PREV = 9,
        HIT_MC_PAGE_NEXT = 10,
        HIT_SETTING_ROW = 11,
        HIT_SETTING_LEFT = 12,
        HIT_SETTING_RIGHT = 13,
        HIT_OVERLAY_ITEM = 14,
        HIT_OVERLAY_BACKDROP = 15,
        HIT_BOTTOM_ACTION = 16,
        HIT_CARD_SLOT = 17,
        HIT_GAME_TAB = 18
    };

    struct HitTarget {
        float x = 0.0f;
        float y = 0.0f;
        float w = 0.0f;
        float h = 0.0f;
        int kind = 0;
        int index = 0;
    };

    struct LayoutMetrics {
        float padX = 28.0f;
        float topBarH = 44.0f;
        float bottomBarH = 38.0f;
        float bodyTop = 64.0f;
        float bodyBot = 492.0f;
        float bodyH = 428.0f;
    };

    // GL Setup / Teardown
    bool CompileShaders();
    GLuint CompileProgram(const char* vsSrc, const char* fsSrc);
    void ClearTextCache();
    void ClearImageCache();
    void EvictTextCacheIfNeeded();
    void EvictImageCacheIfNeeded();

    // Text & Images
    std::string TextOr(const std::string& key, const char* fallback) const;
    const TextCacheEntry& GetOrCreateText(
        const std::string& text,
        float fontSize,
        int style,
        float maxWidth,
        int maxLines = 1,
        int align = 0);
    // Never blocks: an image that is not there yet is decoded on a worker and drawn once it is.
    const ImageCacheEntry& GetOrCreateImage(const std::string& path);
    void UploadDecodedImages();
    void PublishWantedImages();
    void ImageWorker();
    void DrawText(
        const std::string& text,
        float x,
        float y,
        float fontSize,
        int style,
        const RgbaColor& color,
        float maxWidth = 0.0f,
        int maxLines = 1,
        int align = 0,
        float boxW = 0.0f);
    void MeasureText(
        const std::string& text,
        float fontSize,
        int style,
        float maxWidth,
        int maxLines,
        float& outW,
        float& outH);

    // Primitives
    void BeginQuadBatch();
    void FlushQuadBatch();
    void PushQuad(
        GLuint tex,
        float x, float y, float w, float h,
        const RgbaColor& cTop,
        const RgbaColor& cBot,
        float u0 = 0.0f, float v0 = 0.0f, float u1 = 1.0f, float v1 = 1.0f);
    void PushQuad(GLuint tex, float x, float y, float w, float h, const RgbaColor& c);
    void PushTriangle(
        float x0, float y0, const RgbaColor& c0,
        float x1, float y1, const RgbaColor& c1,
        float x2, float y2, const RgbaColor& c2);

    void DrawPanel(
        float x, float y, float w, float h,
        float radius,
        float borderPx,
        const RgbaColor& topCol,
        const RgbaColor& botCol,
        const RgbaColor& borderCol,
        const RgbaColor& glowCol = {0.0f, 0.0f, 0.0f, 0.0f});
    void DrawHeaderPlaque(const std::string& title, float alpha = 1.0f);
    void DrawGraffitiSplash(float x, float y, float w, float h, float seed, float focus, float alpha);
    void DrawOpticalDisc(float cx, float cy, float radius, float angleRad, float alpha);
    void DrawTriangleCursor(float cx, float cy, float size, float alpha);
    void DrawImageAspectFit(
        const ImageCacheEntry& img,
        float x, float y, float w, float h,
        float alpha,
        bool fillCrop = false);

    // Screen Drawing
    LayoutMetrics ComputeMetrics() const;
    void DrawBootIntro(float alpha);
    void DrawStatusBar(float alpha);
    void DrawBottomBar(float alpha);
    void DrawMainMenu(float alpha);
    void DrawGamesScreen(float alpha);
    void DrawMemoryCardScreen(float alpha);
    void DrawSettingsScreen(float alpha);
    void DrawLaunchStage();
    void DrawOverlay();
    void DrawConfirmDialog(
        const std::string& title,
        const std::string& message,
        const std::string& yesText,
        const std::string& noText,
        int focusedBtn);
    void DrawScanlinesPass();

    // State & Navigation Helpers
    void RegisterHit(float x, float y, float w, float h, int kind, int index = 0);
    const HitTarget* FindHit(float vx, float vy) const;
    bool SurfaceNormToVirtual(float normX, float normY, float& outVx, float& outVy) const;
    void SwitchScreen(int nextScreen);
    void StartLaunchGame(const std::string& path, const std::string& title, const std::string& serial, const std::string& coverPath);
    void StartLaunchQuickSave(const std::string& path, int slot, const std::string& title, const std::string& serial, const std::string& coverPath);
    void StartLaunchSave(int filteredIndex);
    void ContinueGame(const GameEntry& g);
    void ActivateGameLaunch(int gameIdx);
    void CycleSetting(int row, int delta);
    void PushSettingsToHost();
    std::vector<int> FilteredSaveIndices() const;
    // Games of the current tab as games_ indices; game_index_ is a position in this list.
    std::vector<int> FilteredGameIndices() const;
    // games_ index of the focused game, or -1 when the current tab is empty.
    int SelectedMasterGameIndex() const;
    std::vector<int> VisibleGameTabs() const;
    void SelectGameTab(int tab);
    void RebuildRecentIndices();
    void NormalizeGameTab();
    bool LocateGameInCurrentTab(const std::string& path);
    std::string SelectedGamePath() const;
    void SnapGameScrollToSelected();
    void ClampSelectionIndices();
    void RestoreGamePlace();
    void PublishPlace();
    float ScrollStep() const;
    void AdvanceFling();
    std::string FormatClockText() const;
    std::string FormatCurrentDateText() const;

    // Theme Palette Helpers
    RgbaColor PanelTopColor(float alpha = 0.88f) const;
    RgbaColor PanelBotColor(float alpha = 0.92f) const;
    RgbaColor PanelBorderColor(float alpha = 0.9f) const;
    RgbaColor AccentColor(float alpha = 1.0f) const;
    RgbaColor PrimaryTextColor(float alpha = 1.0f) const;
    RgbaColor SecondaryTextColor(float alpha = 0.85f) const;

    // GL Resources
    bool gl_ready_ = false;
    GLuint vao_ = 0;
    GLuint vbo_ = 0;
    GLuint fs_vao_ = 0;
    GLuint fs_vbo_ = 0;
    GLuint white_tex_ = 0;

    GLuint prog_quad_ = 0;
    GLint quad_u_screen_ = -1;
    GLint quad_u_texture_ = -1;

    GLuint prog_bg_ = 0;
    GLint bg_u_screen_ = -1;
    GLint bg_u_theme_ = -1;
    GLint bg_u_spheres_ = -1;

    GLuint prog_graffiti_ = 0;
    GLint graf_u_screen_ = -1;
    GLint graf_u_rect_ = -1;
    GLint graf_u_seed_ = -1;
    GLint graf_u_focus_ = -1;
    GLint graf_u_alpha_ = -1;
    GLint graf_u_time_ = -1;
    GLint graf_u_theme_ = -1;

    GLuint prog_panel_ = 0;
    GLint pan_u_screen_ = -1;
    GLint pan_u_rect_ = -1;
    GLint pan_u_size_ = -1;
    GLint pan_u_radius_ = -1;
    GLint pan_u_border_px_ = -1;
    GLint pan_u_top_col_ = -1;
    GLint pan_u_bot_col_ = -1;
    GLint pan_u_border_col_ = -1;
    GLint pan_u_glow_col_ = -1;

    GLuint prog_disc_ = 0;
    GLint disc_u_screen_ = -1;
    GLint disc_u_rect_ = -1;
    GLint disc_u_angle_ = -1;
    GLint disc_u_alpha_ = -1;
    GLint disc_u_theme_ = -1;

    GLuint prog_scan_ = 0;
    GLint scan_u_viewport_ = -1;
    GLint scan_u_strength_ = -1;

    std::vector<Vertex> batch_verts_;
    GLuint batch_tex_ = 0;

    // Viewport & Scaling
    int surface_width_ = 1280;
    int surface_height_ = 720;
    float screen_width_ = 960.0f;
    int view_x_ = 0;
    int view_y_ = 0;
    int view_width_ = 1280;
    int view_height_ = 720;
    float raster_scale_ = 2.0f;
    float last_raster_scale_ = 0.0f;

    // Timing & Animations
    std::chrono::steady_clock::time_point last_frame_tp_;
    bool has_frame_tp_ = false;
    float time_sec_ = 0.0f;
    float frame_dt_ = 1.0f / 60.0f;
    float screen_fade_t_ = 1.0f;
    float cursor_x_ = 0.0f;
    float cursor_y_ = 0.0f;
    bool cursor_pos_init_ = false;
    float disc_spin_angle_ = 0.0f;

    bool boot_active_ = false;
    float boot_t_ = 0.0f;
    float boot_duration_ = 1.85f;
    bool boot_sfx_played_ = false;

    bool launching_ = false;
    bool launch_is_save_ = false;
    bool launch_dispatched_ = false;
    float launch_t_ = 0.0f;
    std::string launch_title_;
    std::string launch_serial_;
    std::string launch_cover_;
    std::string launch_path_;
    int launch_save_slot_ = 0;

    // Navigation State
    int screen_ = SCREEN_MAIN_MENU;
    int return_screen_ = SCREEN_MAIN_MENU;
    int overlay_ = OVERLAY_NONE;
    int main_index_ = 0;
    int game_index_ = 0;      // position within FilteredGameIndices()
    // Starts on Recent; NormalizeGameTab() falls back to All when nothing was played yet.
    int game_tab_ = GAME_TAB_RECENT;
    float game_scroll_y_ = 0.0f;
    float game_scroll_target_y_ = 0.0f;

    int mc_tab_ = 0;          // 0 = All Saves, 1 = Game Saves, 2 = PS1 Cards
    int mc_page_ = 0;
    int mc_slot_index_ = 0;   // 0..14 within page
    int mc_focus_pane_ = 0;   // 0 = Grid, 1 = Action Buttons, 2 = Tabs (on a TV)
    int mc_action_idx_ = 0;   // 0 = Load, 1 = Delete, 2 = Exit
    int mc_card_slot_idx_ = 0;
    std::vector<std::string> mc_filter_game_paths_; // every disc of the game
    std::string mc_filter_game_title_;

    int settings_index_ = 0;
    float settings_scroll_y_ = 0.0f;
    float settings_scroll_target_y_ = 0.0f;

    int dialog_btn_ = 1;      // 0 = YES, 1 = NO (safe default)
    int options_index_ = 0;
    int disc_picker_index_ = 0;
    std::string pending_delete_save_path_;

    // Touch Tracking
    bool touch_mode_active_ = false;
    bool tv_mode_ = false;
    bool remote_mode_ = false;
    static constexpr int kSettingsCount = 15;
    static constexpr int kTouchSettingsRow = 8;
    static constexpr int kTouchSettingsRows = 2;
    // The touch rows are left out on a TV.
    int SettingsShown() const { return tv_mode_ ? kSettingsCount - kTouchSettingsRows : kSettingsCount; }
    int SettingAt(int row) const { return (tv_mode_ && row >= kTouchSettingsRow) ? row + kTouchSettingsRows : row; }
    int KeyForHeldConfirm() const;
    bool touch_dragging_ = false;
    bool touch_moved_ = false;
    float touch_down_vx_ = 0.0f;
    float touch_down_vy_ = 0.0f;
    float touch_last_vy_ = 0.0f;
    int touch_drag_target_ = 0; // 1 = games list, 2 = settings list
    bool touch_consumed_ = false; // the long press did something, or the finger stopped a fling
    float touch_frame_delta_ = 0.0f;
    float touch_velocity_ = 0.0f; // virtual px per second
    int fling_target_ = 0;
    float fling_velocity_ = 0.0f;
    std::vector<HitTarget> hit_targets_;

    // Where to return in the games list once the library is there
    bool restore_pending_ = false;
    int restore_tab_ = GAME_TAB_RECENT;
    std::string restore_game_path_;

    mutable std::mutex place_mutex_;
    bool place_known_ = false;
    Place place_;

    // Host Data (GL thread only)
    std::unordered_map<std::string, std::string> strings_;
    std::vector<GameEntry> games_;
    std::vector<std::string> recent_paths_;   // most recent first
    std::vector<int> recent_indices_;         // games_ indices of recent_paths_, in order
    std::vector<SaveEntry> saves_;
    std::string slot1_card_name_;
    std::string slot1_card_size_;
    std::string slot1_card_status_;
    std::string slot2_card_name_;
    std::string slot2_card_size_;
    std::string slot2_card_status_;
    std::vector<MemoryCardEntry> memcards_;
    ShellSettings settings_;
    SystemStatus status_;
    bool games_loading_ = false;
    bool saves_loading_ = false;
    std::unordered_set<std::string> dirty_image_paths_;

    // Cover and preview decoding. The worker takes the first wanted image; every frame says anew what
    // it wants, so nothing is decoded for rows that were only scrolled past.
    struct DecodedImage {
        std::string path;
        int w = 0;
        int h = 0;
        std::vector<uint8_t> rgba;
    };
    std::vector<std::string> images_wanted_now_;
    std::mutex image_mutex_;
    std::condition_variable image_cv_;
    bool image_worker_started_ = false;
    std::vector<std::string> images_wanted_;
    std::string image_decoding_;
    bool image_decoding_stale_ = false;
    std::vector<DecodedImage> images_decoded_;

    // Cached once-per-second status bar string to avoid per-frame localtime_r syscalls
    std::time_t cached_status_sec_ = 0;
    int cached_status_battery_ = -1;
    bool cached_status_charging_ = false;
    bool cached_status_time24h_ = true;
    int cached_status_date_fmt_ = -1;
    std::string cached_status_line_;

    // LRU Texture Caches (GL thread only)
    std::unordered_map<std::string, TextCacheEntry> text_cache_;
    std::list<std::string> text_lru_;
    std::unordered_map<std::string, ImageCacheEntry> image_cache_;
    std::list<std::string> image_lru_;
};

} // namespace ps1ui
