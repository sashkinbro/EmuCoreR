// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
//
// RetroAchievements bridge for the Android frontend.
//
// rcheevos' rc_client is driven from the emulation thread: one do_frame per
// emulated frame, with HTTP requests executed on a worker thread and their
// responses pumped back on the client thread. Kotlin polls the JSON state and
// event queue and owns the account token persistence.

#include <jni.h>

#include <android/log.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

#include <ecr_api.h>

#include "jni_string.h"
#include "achievement_overlay.h"
#include "rc_api_request.h"
#include "rc_client.h"
#include "rc_consoles.h"
#include "rc_error.h"
#include "rc_hash.h"
#include "rc_libretro.h"

#define RA_TAG "EmuCoreR-RA"
#ifndef NDEBUG
#define RALOGI(...) __android_log_print(ANDROID_LOG_INFO, RA_TAG, __VA_ARGS__)
#else
#define RALOGI(...) ((void)0)
#endif
#define RALOGW(...) __android_log_print(ANDROID_LOG_WARN, RA_TAG, __VA_ARGS__)
#define RALOGE(...) __android_log_print(ANDROID_LOG_ERROR, RA_TAG, __VA_ARGS__)

namespace {

// ---------------------------------------------------------------------------
// Java HTTP bridge
// ---------------------------------------------------------------------------
JavaVM* g_vm = nullptr;
jclass g_http_class = nullptr;
jclass g_http_response_class = nullptr;
jmethodID g_http_request_method = nullptr;
jfieldID g_http_status_field = nullptr;
jfieldID g_http_body_field = nullptr;

struct PendingHttpRequest
{
  std::string url;
  std::string post_data;
  std::string content_type;
  rc_client_server_callback_t callback = nullptr;
  void* callback_data = nullptr;
};

struct CompletedHttpResponse
{
  rc_client_server_callback_t callback = nullptr;
  void* callback_data = nullptr;
  std::string body;
  int status = RC_API_SERVER_RESPONSE_CLIENT_ERROR;
};

// ---------------------------------------------------------------------------
// Client state
// ---------------------------------------------------------------------------
struct AchievementsState
{
  std::recursive_mutex mutex;
  rc_client_t* client = nullptr;
  rc_libretro_memory_regions_t memory_regions{};
  bool memory_initialized = false;
  const void* memory_ram = nullptr;
  bool enabled = false;
  bool hardcore = false;
  bool unofficial = false;
  bool encore = false;
  std::string last_error;
  std::deque<std::string> events;
  std::atomic<bool> has_game{false};
  // Hardcore was turned on in the middle of a game, so the game has to start over.
  std::atomic<bool> game_reset_wanted{false};
  bool login_pending = false;
  int login_result = RC_OK;
  int load_result = RC_OK;

  // What is shown during play: the switches and the indicators as they stand.
  bool leaderboard_popups = true;
  bool indicators = true;
  bool trackers = true;
  bool sound_effects = true;
  ra_overlay::Table overlay;

  // HTTP worker.
  std::mutex http_mutex;
  std::condition_variable http_cv;
  std::deque<PendingHttpRequest> http_queue;
  std::deque<CompletedHttpResponse> http_completed;
  bool http_started = false;
};

AchievementsState g_state;

std::string JsonEscape(const char* value)
{
  if (value == nullptr)
    return {};

  std::string out;
  out.reserve(std::strlen(value));
  for (const char* p = value; *p != '\0'; ++p)
  {
    const unsigned char ch = static_cast<unsigned char>(*p);
    switch (ch)
    {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (ch < 0x20)
        {
          char buffer[8];
          std::snprintf(buffer, sizeof(buffer), "\\u%04x", ch);
          out += buffer;
        }
        else
        {
          out += static_cast<char>(ch);
        }
        break;
    }
  }
  return out;
}

void AppendJsonString(std::string* out, const char* value)
{
  *out += '"';
  *out += JsonEscape(value);
  *out += '"';
}

void PushEvent(const std::string& event)
{
  constexpr size_t MAX_EVENTS = 64;
  if (g_state.events.size() >= MAX_EVENTS)
    g_state.events.pop_front();
  g_state.events.push_back(event);
}

void PushSimpleEvent(const char* type)
{
  std::string event = "{\"type\":\"";
  event += type;
  event += "\"}";
  PushEvent(event);
}

// ---------------------------------------------------------------------------
// Memory access
// ---------------------------------------------------------------------------
void GetCoreMemoryInfo(uint32_t id, rc_libretro_core_memory_info_t* info)
{
  info->data = static_cast<uint8_t*>(ecr_get_memory_data(id));
  info->size = (info->data != nullptr) ? ecr_get_memory_size(id) : 0;
}

void ReleaseMemoryLocked()
{
  if (g_state.memory_initialized)
  {
    rc_libretro_memory_destroy(&g_state.memory_regions);
    g_state.memory_initialized = false;
  }
  std::memset(&g_state.memory_regions, 0, sizeof(g_state.memory_regions));
}

void InitMemoryLocked()
{
  ReleaseMemoryLocked();
  g_state.memory_ram = ecr_get_memory_data(ECR_MEMORY_SYSTEM_RAM);
  if (rc_libretro_memory_init(&g_state.memory_regions, nullptr, GetCoreMemoryInfo, RC_CONSOLE_PLAYSTATION))
    g_state.memory_initialized = true;
}

uint32_t ReadMemory(uint32_t address, uint8_t* buffer, uint32_t num_bytes, rc_client_t*)
{
  std::lock_guard<std::recursive_mutex> lock(g_state.mutex);
  if (!g_state.memory_initialized)
    return 0;

  // A state of a console with more or less memory has moved it.
  if (ecr_get_memory_data(ECR_MEMORY_SYSTEM_RAM) != g_state.memory_ram)
    InitMemoryLocked();

  return rc_libretro_memory_read(&g_state.memory_regions, address, buffer, num_bytes);
}

// ---------------------------------------------------------------------------
// HTTP worker
// ---------------------------------------------------------------------------
void PerformJavaRequest(JNIEnv* env, const PendingHttpRequest& request, CompletedHttpResponse* response)
{
  if (env == nullptr || g_http_class == nullptr || g_http_response_class == nullptr ||
      g_http_request_method == nullptr)
    return;

  jstring url = emucorer::jni::NewString(env, request.url);
  jstring post_data = request.post_data.empty() ? nullptr : emucorer::jni::NewString(env, request.post_data);
  jstring content_type = request.content_type.empty() ? nullptr : emucorer::jni::NewString(env, request.content_type);

  jobject result = env->CallStaticObjectMethod(g_http_class, g_http_request_method, url, post_data,
                                               content_type);
  if (env->ExceptionCheck())
  {
    env->ExceptionDescribe();
    env->ExceptionClear();
    result = nullptr;
  }

  if (result != nullptr)
  {
    response->status = env->GetIntField(result, g_http_status_field);
    auto body = static_cast<jbyteArray>(env->GetObjectField(result, g_http_body_field));
    if (body != nullptr)
    {
      const jsize length = env->GetArrayLength(body);
      response->body.resize(static_cast<size_t>(length));
      if (length > 0)
        env->GetByteArrayRegion(body, 0, length, reinterpret_cast<jbyte*>(response->body.data()));
      env->DeleteLocalRef(body);
    }
    env->DeleteLocalRef(result);
  }

  if (url != nullptr)
    env->DeleteLocalRef(url);
  if (post_data != nullptr)
    env->DeleteLocalRef(post_data);
  if (content_type != nullptr)
    env->DeleteLocalRef(content_type);
}

void PumpHttpResponsesLocked();

// rcheevos sends an unlock that didn't get through again after up to two minutes, but only when it is called. No frames
// call it while the game is paused or closed.
void IdleLocked()
{
  PumpHttpResponsesLocked();
  if (g_state.client != nullptr && g_state.enabled)
    rc_client_idle(g_state.client);
}

void HttpWorkerMain()
{
  using Clock = std::chrono::steady_clock;
  static constexpr std::chrono::seconds TIME_FOR_RETRIES{180};
  Clock::time_point retries_until{};

  JNIEnv* env = nullptr;
  if (g_vm != nullptr && g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK)
    env = nullptr;

  for (;;)
  {
    PendingHttpRequest request;
    {
      std::unique_lock<std::mutex> lock(g_state.http_mutex);
      const auto has_request = [] { return !g_state.http_queue.empty(); };
      if (Clock::now() >= retries_until)
        g_state.http_cv.wait(lock, has_request);
      else
        g_state.http_cv.wait_for(lock, std::chrono::seconds(1), has_request);
      if (has_request())
      {
        request = std::move(g_state.http_queue.front());
        g_state.http_queue.pop_front();
      }
    }
    if (request.callback == nullptr)
    {
      std::lock_guard<std::recursive_mutex> lock(g_state.mutex);
      if (!g_state.has_game.load(std::memory_order_relaxed))
        IdleLocked();
      continue;
    }

    CompletedHttpResponse response;
    response.callback = request.callback;
    response.callback_data = request.callback_data;
    PerformJavaRequest(env, request, &response);
    if (response.status < 0 || response.status == 429 || response.status >= 500)
      retries_until = Clock::now() + TIME_FOR_RETRIES;

    {
      std::lock_guard<std::mutex> lock(g_state.http_mutex);
      g_state.http_completed.push_back(std::move(response));
    }
    std::lock_guard<std::recursive_mutex> lock(g_state.mutex);
    if (!g_state.has_game.load(std::memory_order_relaxed))
      IdleLocked();
  }
}

void StartHttpWorkerLocked()
{
  if (g_state.http_started)
    return;
  g_state.http_started = true;
  std::thread(HttpWorkerMain).detach(); // for as long as the app runs
}

void ServerCall(const rc_api_request_t* request, rc_client_server_callback_t callback, void* callback_data,
                rc_client_t*)
{
  if (request == nullptr || request->url == nullptr || callback == nullptr)
    return;

  PendingHttpRequest pending;
  pending.url = request->url;
  if (request->post_data != nullptr)
    pending.post_data = request->post_data;
  if (request->content_type != nullptr)
    pending.content_type = request->content_type;
  pending.callback = callback;
  pending.callback_data = callback_data;

  StartHttpWorkerLocked();
  {
    std::lock_guard<std::mutex> lock(g_state.http_mutex);
    g_state.http_queue.push_back(std::move(pending));
  }
  g_state.http_cv.notify_one();
}

void PumpHttpResponsesLocked()
{
  std::deque<CompletedHttpResponse> completed;
  {
    std::lock_guard<std::mutex> lock(g_state.http_mutex);
    if (g_state.http_completed.empty())
      return;
    completed.swap(g_state.http_completed);
  }

  for (CompletedHttpResponse& response : completed)
  {
    rc_api_server_response_t server_response{};
    server_response.body = response.body.c_str();
    server_response.body_length = response.body.size();
    server_response.http_status_code = response.status;
    response.callback(&server_response, response.callback_data);
  }
}

// ---------------------------------------------------------------------------
// Events
// ---------------------------------------------------------------------------
const char* AchievementBucketName(uint8_t bucket)
{
  switch (bucket)
  {
    case RC_CLIENT_ACHIEVEMENT_BUCKET_LOCKED: return "locked";
    case RC_CLIENT_ACHIEVEMENT_BUCKET_UNLOCKED: return "unlocked";
    case RC_CLIENT_ACHIEVEMENT_BUCKET_UNSUPPORTED: return "unsupported";
    case RC_CLIENT_ACHIEVEMENT_BUCKET_UNOFFICIAL: return "unofficial";
    case RC_CLIENT_ACHIEVEMENT_BUCKET_RECENTLY_UNLOCKED: return "recently_unlocked";
    case RC_CLIENT_ACHIEVEMENT_BUCKET_ACTIVE_CHALLENGE: return "active_challenge";
    case RC_CLIENT_ACHIEVEMENT_BUCKET_ALMOST_THERE: return "almost_there";
    case RC_CLIENT_ACHIEVEMENT_BUCKET_UNSYNCED: return "unsynced";
    default: return "unknown";
  }
}

// RetroAchievements injects a zero-point "Warning: Unknown Emulator" entry into
// the core list for clients it does not trust. It must never appear in the UI.
bool IsUnsupportedEmulatorWarning(const rc_client_achievement_t* achievement)
{
  if (achievement == nullptr)
    return false;
  if (achievement->id == 101000001)
    return true;
  if (achievement->title != nullptr && strcmp(achievement->title, "Warning: Unknown Emulator") == 0)
    return true;
  return achievement->description != nullptr &&
         strstr(achievement->description, "Hardcore unlocks cannot be earned") != nullptr;
}

void ShowAchievementIndicator(int kind, const rc_client_achievement_t* achievement)
{
  if (achievement == nullptr || IsUnsupportedEmulatorWarning(achievement))
    return;

  char badge[256] = "";
  rc_client_achievement_get_image_url(achievement, RC_CLIENT_ACHIEVEMENT_STATE_UNLOCKED, badge, sizeof(badge));
  g_state.overlay.Show(kind, achievement->id, achievement->title,
                       kind == ra_overlay::PROGRESS ? achievement->measured_progress : "", badge);
}

void PushLeaderboardEvent(const char* type, const rc_client_leaderboard_t* leaderboard, const std::string& more = {})
{
  std::string json = "{\"type\":\"";
  json += type;
  json += "\",\"id\":" + std::to_string(leaderboard->id);
  json += ",\"title\":";
  AppendJsonString(&json, leaderboard->title);
  json += more;
  json += "}";
  PushEvent(json);
}

std::string IndicatorJson(const ra_overlay::Item& item)
{
  static const char* const KINDS[ra_overlay::KIND_COUNT] = {"challenge", "progress", "tracker"};
  std::string json = "{\"type\":\"indicator\",\"kind\":\"";
  json += KINDS[item.kind];
  json += "\",\"id\":" + std::to_string(item.id);
  json += ",\"active\":";
  json += item.active ? "true" : "false";
  json += ",\"title\":";
  AppendJsonString(&json, item.title.c_str());
  json += ",\"text\":";
  AppendJsonString(&json, item.text.c_str());
  json += ",\"badgeUrl\":";
  AppendJsonString(&json, item.badge.c_str());
  json += "}";
  return json;
}

void EventHandler(const rc_client_event_t* event, rc_client_t* client)
{
  if (event == nullptr)
    return;

  switch (event->type)
  {
    case RC_CLIENT_EVENT_ACHIEVEMENT_TRIGGERED:
    {
      const rc_client_achievement_t* achievement = event->achievement;
      if (achievement == nullptr || IsUnsupportedEmulatorWarning(achievement))
        break;

      char badge[256] = "";
      rc_client_achievement_get_image_url(achievement, RC_CLIENT_ACHIEVEMENT_STATE_UNLOCKED, badge, sizeof(badge));

      std::string json = "{\"type\":\"achievement_triggered\",\"id\":";
      json += std::to_string(achievement->id);
      json += ",\"title\":";
      AppendJsonString(&json, achievement->title);
      json += ",\"description\":";
      AppendJsonString(&json, achievement->description);
      json += ",\"points\":" + std::to_string(achievement->points);
      json += ",\"badgeUrl\":";
      AppendJsonString(&json, badge);
      json += "}";
      PushEvent(json);
      break;
    }

    case RC_CLIENT_EVENT_GAME_COMPLETED:
    {
      const rc_client_game_t* game = rc_client_get_game_info(client);
      std::string json = "{\"type\":\"game_completed\",\"title\":";
      AppendJsonString(&json, game != nullptr ? game->title : "");
      json += ",\"hardcore\":";
      json += rc_client_get_hardcore_enabled(client) ? "true" : "false";
      json += "}";
      PushEvent(json);
      break;
    }

    case RC_CLIENT_EVENT_SERVER_ERROR:
    {
      const rc_client_server_error_t* error = event->server_error;
      const std::string message = (error != nullptr && error->error_message != nullptr) ? error->error_message : "";
      g_state.last_error = message;
      std::string json = "{\"type\":\"server_error\",\"message\":";
      AppendJsonString(&json, message.c_str());
      json += "}";
      PushEvent(json);
      break;
    }

    case RC_CLIENT_EVENT_DISCONNECTED:
      PushSimpleEvent("disconnected");
      break;

    case RC_CLIENT_EVENT_RECONNECTED:
      PushSimpleEvent("reconnected");
      break;

    case RC_CLIENT_EVENT_RESET:
      // Enabling hardcore mode mid-game invalidates the current session.
      rc_client_reset(client);
      g_state.overlay.Clear();
      g_state.game_reset_wanted.store(true, std::memory_order_release);
      PushSimpleEvent("hardcore_reset");
      break;

    case RC_CLIENT_EVENT_ACHIEVEMENT_CHALLENGE_INDICATOR_SHOW:
      ShowAchievementIndicator(ra_overlay::CHALLENGE, event->achievement);
      break;

    case RC_CLIENT_EVENT_ACHIEVEMENT_CHALLENGE_INDICATOR_HIDE:
      if (event->achievement != nullptr)
        g_state.overlay.Hide(ra_overlay::CHALLENGE, event->achievement->id);
      break;

    case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_SHOW:
    case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_UPDATE:
      ShowAchievementIndicator(ra_overlay::PROGRESS, event->achievement);
      break;

    case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_HIDE:
      g_state.overlay.Hide(ra_overlay::PROGRESS, 0);
      break;

    // A tracker changes with every frame: only its newest text is kept until it is asked for.
    case RC_CLIENT_EVENT_LEADERBOARD_TRACKER_SHOW:
    case RC_CLIENT_EVENT_LEADERBOARD_TRACKER_UPDATE:
      if (event->leaderboard_tracker != nullptr)
      {
        g_state.overlay.Show(ra_overlay::TRACKER, event->leaderboard_tracker->id, "",
                             event->leaderboard_tracker->display, "");
      }
      break;

    case RC_CLIENT_EVENT_LEADERBOARD_TRACKER_HIDE:
      if (event->leaderboard_tracker != nullptr)
        g_state.overlay.Hide(ra_overlay::TRACKER, event->leaderboard_tracker->id);
      break;

    case RC_CLIENT_EVENT_LEADERBOARD_STARTED:
      if (g_state.leaderboard_popups && event->leaderboard != nullptr)
        PushLeaderboardEvent("leaderboard_started", event->leaderboard);
      break;

    case RC_CLIENT_EVENT_LEADERBOARD_FAILED:
      if (g_state.leaderboard_popups && event->leaderboard != nullptr)
        PushLeaderboardEvent("leaderboard_failed", event->leaderboard);
      break;

    case RC_CLIENT_EVENT_LEADERBOARD_SUBMITTED:
      // Its sound plays without the popup.
      if ((g_state.leaderboard_popups || g_state.sound_effects) && event->leaderboard != nullptr)
      {
        std::string more = ",\"score\":";
        AppendJsonString(&more, event->leaderboard->tracker_value);
        PushLeaderboardEvent("leaderboard_submitted", event->leaderboard, more);
      }
      break;

    case RC_CLIENT_EVENT_LEADERBOARD_SCOREBOARD:
      if (g_state.leaderboard_popups && event->leaderboard != nullptr && event->leaderboard_scoreboard != nullptr)
      {
        std::string more = ",\"score\":";
        AppendJsonString(&more, event->leaderboard_scoreboard->submitted_score);
        more += ",\"rank\":" + std::to_string(event->leaderboard_scoreboard->new_rank);
        more += ",\"entries\":" + std::to_string(event->leaderboard_scoreboard->num_entries);
        PushLeaderboardEvent("leaderboard_scoreboard", event->leaderboard, more);
      }
      break;

    default:
      break;
  }
}

void LoginCallback(int result, const char* error_message, rc_client_t* client, void*)
{
  g_state.login_pending = false;
  g_state.login_result = result;
  if (result == RC_OK)
  {
    g_state.last_error.clear();
    const rc_client_user_t* user = rc_client_get_user_info(client);
    std::string json = "{\"type\":\"login_success\",\"username\":";
    AppendJsonString(&json, user != nullptr ? user->username : "");
    json += "}";
    PushEvent(json);
  }
  else
  {
    g_state.last_error = error_message != nullptr ? error_message : "Login failed";
    std::string json = "{\"type\":\"login_failed\",\"message\":";
    AppendJsonString(&json, g_state.last_error.c_str());
    json += "}";
    PushEvent(json);
  }
}

void LoadGameCallback(int result, const char* error_message, rc_client_t* client, void*)
{
  g_state.load_result = result;
  if (result == RC_OK)
  {
    g_state.last_error.clear();
    const rc_client_game_t* game = rc_client_get_game_info(client);
    char badge[512] = "";
    if (game != nullptr)
      rc_client_game_get_image_url(game, badge, sizeof(badge));
    std::string json = "{\"type\":\"game_loaded\",\"id\":";
    json += std::to_string(game != nullptr ? game->id : 0);
    json += ",\"title\":";
    AppendJsonString(&json, game != nullptr ? game->title : "");
    json += ",\"badgeUrl\":";
    AppendJsonString(&json, badge);
    json += "}";
    PushEvent(json);
  }
  else
  {
    g_state.last_error = error_message != nullptr ? error_message : "Game load failed";
    std::string json = "{\"type\":\"game_load_failed\",\"message\":";
    AppendJsonString(&json, g_state.last_error.c_str());
    json += "}";
    PushEvent(json);
  }
}

// ---------------------------------------------------------------------------
// Client lifecycle
// ---------------------------------------------------------------------------
// Implemented by the ECR core (libecr_host_interface.cpp): a CD reader
// on top of the core's CDImage so rcheevos can hash CHD and every other
// container the core can mount.
extern "C" void* EmuCoreRDiscReaderOpen(const char* path, uint32_t track);
extern "C" uint32_t EmuCoreRDiscReaderReadSector(void* handle, uint32_t sector, void* buffer,
                                                 uint32_t requested_bytes);
extern "C" uint32_t EmuCoreRDiscReaderFirstSector(void* handle);
extern "C" void EmuCoreRDiscReaderClose(void* handle);

void* RC_CCONV DiscReaderOpenTrack(const char* path, uint32_t track)
{
  return EmuCoreRDiscReaderOpen(path, track);
}

size_t RC_CCONV DiscReaderReadSector(void* track_handle, uint32_t sector, void* buffer,
                                     size_t requested_bytes)
{
  return EmuCoreRDiscReaderReadSector(track_handle, sector, buffer, static_cast<uint32_t>(requested_bytes));
}

uint32_t RC_CCONV DiscReaderFirstTrackSector(void* track_handle)
{
  return EmuCoreRDiscReaderFirstSector(track_handle);
}

void RC_CCONV DiscReaderCloseTrack(void* track_handle)
{
  EmuCoreRDiscReaderClose(track_handle);
}

void EnsureHashSupportLocked()
{
  static bool hash_support_initialized = false;
  if (hash_support_initialized)
    return;

  hash_support_initialized = true;
  // rc_client does not install the default file/CD readers itself; without
  // this every identify attempt fails with "hash generation failed".
  rc_hash_init_custom_filereader(nullptr);

  rc_hash_cdreader_t cdreader{};
  cdreader.open_track = DiscReaderOpenTrack;
  cdreader.read_sector = DiscReaderReadSector;
  cdreader.first_track_sector = DiscReaderFirstTrackSector;
  cdreader.close_track = DiscReaderCloseTrack;
  rc_hash_init_custom_cdreader(&cdreader);
}

void EnsureClientLocked()
{
  if (g_state.client != nullptr)
    return;

  EnsureHashSupportLocked();
  g_state.client = rc_client_create(ReadMemory, ServerCall);
  if (g_state.client == nullptr)
  {
    RALOGE("rc_client_create failed");
    return;
  }

  rc_client_set_event_handler(g_state.client, EventHandler);
  rc_client_set_hardcore_enabled(g_state.client, g_state.hardcore ? 1 : 0);
  rc_client_set_unofficial_enabled(g_state.client, g_state.unofficial ? 1 : 0);
  rc_client_set_encore_mode_enabled(g_state.client, g_state.encore ? 1 : 0);
}

}  // namespace

// ---------------------------------------------------------------------------
// Exported to native_bridge.cpp
// ---------------------------------------------------------------------------
extern "C" void EmuCoreRAchievementsInitializeJava(JNIEnv* env)
{
  if (env == nullptr)
    return;

  jclass response_class = env->FindClass("com/sbro/emucorer/core/AchievementsHttpResponse");
  if (response_class == nullptr)
  {
    RALOGE("AchievementsHttpResponse class not found");
    env->ExceptionClear();
    return;
  }
  g_http_response_class = static_cast<jclass>(env->NewGlobalRef(response_class));
  env->DeleteLocalRef(response_class);
  if (g_http_response_class == nullptr)
    return;

  g_http_status_field = env->GetFieldID(g_http_response_class, "statusCode", "I");
  g_http_body_field = env->GetFieldID(g_http_response_class, "body", "[B");

  jclass http_class = env->FindClass("com/sbro/emucorer/core/AchievementsHttp");
  if (http_class == nullptr)
  {
    RALOGE("AchievementsHttp class not found");
    env->ExceptionClear();
    return;
  }
  g_http_class = static_cast<jclass>(env->NewGlobalRef(http_class));
  env->DeleteLocalRef(http_class);
  if (g_http_class == nullptr)
    return;

  g_http_request_method = env->GetStaticMethodID(
    g_http_class, "request",
    "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)Lcom/sbro/emucorer/core/AchievementsHttpResponse;");
}

extern "C" void EmuCoreRAchievementsSetJavaVm(JavaVM* vm)
{
  g_vm = vm;
}

extern "C" void EmuCoreRAchievementsOnFrame()
{
  if (!g_state.has_game.load(std::memory_order_relaxed))
    return;

  std::lock_guard<std::recursive_mutex> lock(g_state.mutex);
  PumpHttpResponsesLocked();
  if (g_state.client == nullptr || !g_state.enabled || !g_state.has_game.load(std::memory_order_relaxed))
    return;

  rc_client_do_frame(g_state.client);
}

// Called over and over while the game is paused.
extern "C" void EmuCoreRAchievementsWhilePaused()
{
  static std::chrono::steady_clock::time_point next{};
  const auto now = std::chrono::steady_clock::now();
  if (!g_state.has_game.load(std::memory_order_relaxed) || now < next)
    return;

  next = now + std::chrono::milliseconds(250);
  std::lock_guard<std::recursive_mutex> lock(g_state.mutex);
  IdleLocked();
}

// The game starts anew or goes on from another moment, so what the achievements had counted up to now is void.
extern "C" void EmuCoreRAchievementsOnReset()
{
  std::lock_guard<std::recursive_mutex> lock(g_state.mutex);
  if (g_state.client != nullptr && g_state.has_game.load(std::memory_order_relaxed))
    rc_client_reset(g_state.client);
  g_state.overlay.Clear();
}

// True once after hardcore was turned on during a game; the caller then resets the console.
extern "C" bool EmuCoreRAchievementsTakeGameReset()
{
  return g_state.game_reset_wanted.load(std::memory_order_relaxed) &&
         g_state.game_reset_wanted.exchange(false, std::memory_order_acquire);
}

extern "C" void EmuCoreRAchievementsOnSessionEnd()
{
  std::lock_guard<std::recursive_mutex> lock(g_state.mutex);
  g_state.game_reset_wanted.store(false, std::memory_order_relaxed);
  g_state.has_game.store(false, std::memory_order_relaxed);
  if (g_state.client != nullptr)
    rc_client_unload_game(g_state.client);
  g_state.overlay.Clear();
  ReleaseMemoryLocked();
}

// ---------------------------------------------------------------------------
// JNI
// ---------------------------------------------------------------------------
extern "C" JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_achievementsSetEnabled(JNIEnv*, jobject, jboolean enabled)
{
  std::lock_guard<std::recursive_mutex> lock(g_state.mutex);
  g_state.enabled = enabled == JNI_TRUE;
  if (g_state.enabled && !g_state.has_game.load(std::memory_order_relaxed))
    EnsureClientLocked();
}

extern "C" JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_achievementsSetHardcore(JNIEnv*, jobject, jboolean enabled)
{
  std::lock_guard<std::recursive_mutex> lock(g_state.mutex);
  g_state.hardcore = enabled == JNI_TRUE;
  if (g_state.client != nullptr)
    rc_client_set_hardcore_enabled(g_state.client, g_state.hardcore ? 1 : 0);
}

// Whether the running game counts for hardcore: 1 yes, 0 no, 2 the server is being asked about it,
// -1 nobody has asked for this game yet.
extern "C" JNIEXPORT jint JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_achievementsHardcoreState(JNIEnv*, jobject)
{
  std::lock_guard<std::recursive_mutex> lock(g_state.mutex);
  if (!g_state.enabled || !g_state.hardcore)
    return 0;
  if (g_state.client == nullptr || !g_state.has_game.load(std::memory_order_relaxed))
    return -1;
  switch (rc_client_get_load_game_state(g_state.client))
  {
    case RC_CLIENT_LOAD_GAME_STATE_NONE:
    case RC_CLIENT_LOAD_GAME_STATE_ABORTED:
      return 0;
    case RC_CLIENT_LOAD_GAME_STATE_DONE:
      return rc_client_is_processing_required(g_state.client) ? 1 : 0;
    default:
      return 2;
  }
}

extern "C" JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_achievementsSetUnofficial(JNIEnv*, jobject, jboolean enabled)
{
  std::lock_guard<std::recursive_mutex> lock(g_state.mutex);
  g_state.unofficial = enabled == JNI_TRUE;
  if (g_state.client != nullptr)
    rc_client_set_unofficial_enabled(g_state.client, g_state.unofficial ? 1 : 0);
}

extern "C" JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_achievementsSetEncore(JNIEnv*, jobject, jboolean enabled)
{
  std::lock_guard<std::recursive_mutex> lock(g_state.mutex);
  g_state.encore = enabled == JNI_TRUE;
  if (g_state.client != nullptr)
    rc_client_set_encore_mode_enabled(g_state.client, g_state.encore ? 1 : 0);
}

namespace {

jstring LoginWithCredentials(JNIEnv* env, jobject, jstring user, jstring secret, bool use_token)
{
  if (user == nullptr || secret == nullptr)
    return nullptr;

  const std::string user_value = emucorer::jni::ToString(env, user);
  const std::string secret_value = emucorer::jni::ToString(env, secret);

  std::lock_guard<std::recursive_mutex> lock(g_state.mutex);
  EnsureClientLocked();
  if (g_state.client == nullptr)
    return nullptr;

  // The token is given anew with every game, as there may have been no connection before.
  const rc_client_user_t* logged_in = rc_client_get_user_info(g_state.client);
  if (use_token && (logged_in != nullptr || g_state.login_pending))
    return logged_in != nullptr ? emucorer::jni::NewString(env, logged_in->token != nullptr ? logged_in->token : "") : nullptr;

  StartHttpWorkerLocked();
  g_state.login_pending = true;
  if (use_token)
    rc_client_begin_login_with_token(g_state.client, user_value.c_str(), secret_value.c_str(), LoginCallback, nullptr);
  else
    rc_client_begin_login_with_password(g_state.client, user_value.c_str(), secret_value.c_str(), LoginCallback,
                                        nullptr);
  PumpHttpResponsesLocked();

  const rc_client_user_t* info = rc_client_get_user_info(g_state.client);
  return info != nullptr ? emucorer::jni::NewString(env, info->token != nullptr ? info->token : "") : nullptr;
}

}  // namespace

extern "C" JNIEXPORT jstring JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_achievementsLoginWithPassword(JNIEnv* env, jobject thiz, jstring user,
                                                                           jstring password)
{
  return LoginWithCredentials(env, thiz, user, password, false);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_achievementsLoginWithToken(JNIEnv* env, jobject thiz, jstring user,
                                                                        jstring token)
{
  return LoginWithCredentials(env, thiz, user, token, true);
}

extern "C" JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_achievementsLogout(JNIEnv*, jobject)
{
  std::lock_guard<std::recursive_mutex> lock(g_state.mutex);
  if (g_state.client != nullptr)
    rc_client_logout(g_state.client);
  g_state.overlay.Clear();
  g_state.login_pending = false;
}

extern "C" JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_achievementsLoadGame(JNIEnv* env, jobject, jstring path)
{
  if (path == nullptr)
    return;

  const std::string game_path = emucorer::jni::ToString(env, path);
  if (game_path.empty())
    return;

  std::lock_guard<std::recursive_mutex> lock(g_state.mutex);
  EnsureClientLocked();
  if (g_state.client == nullptr)
    return;

  // The core has to be running for SYSTEM_RAM to be readable.
  InitMemoryLocked();
  g_state.last_error.clear();
  g_state.overlay.Clear();
  g_state.load_result = RC_OK;

  StartHttpWorkerLocked();
  rc_client_begin_identify_and_load_game(g_state.client, RC_CONSOLE_PLAYSTATION, game_path.c_str(), nullptr, 0,
                                         LoadGameCallback, nullptr);
  g_state.has_game.store(true, std::memory_order_relaxed);
  PumpHttpResponsesLocked();
}

extern "C" JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_achievementsUnloadGame(JNIEnv*, jobject)
{
  std::lock_guard<std::recursive_mutex> lock(g_state.mutex);
  g_state.has_game.store(false, std::memory_order_relaxed);
  if (g_state.client != nullptr)
    rc_client_unload_game(g_state.client);
  g_state.overlay.Clear();
  ReleaseMemoryLocked();
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_achievementsStateJson(JNIEnv* env, jobject)
{
  std::lock_guard<std::recursive_mutex> lock(g_state.mutex);
  PumpHttpResponsesLocked();

  rc_client_t* client = g_state.client;
  const rc_client_user_t* user = client != nullptr ? rc_client_get_user_info(client) : nullptr;
  const rc_client_game_t* game = client != nullptr ? rc_client_get_game_info(client) : nullptr;
  rc_client_user_game_summary_t summary{};
  if (client != nullptr)
    rc_client_get_user_game_summary(client, &summary);

  // Keep the totals consistent with the filtered achievement list.
  uint32_t warning_total = 0;
  uint32_t warning_unlocked = 0;
  if (client != nullptr)
  {
    rc_client_achievement_list_t* warning_list = rc_client_create_achievement_list(
      client, RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE, RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_PROGRESS);
    if (warning_list != nullptr)
    {
      for (uint32_t bucket_index = 0; bucket_index < warning_list->num_buckets; ++bucket_index)
      {
        const rc_client_achievement_bucket_t& bucket = warning_list->buckets[bucket_index];
        for (size_t i = 0; i < bucket.num_achievements; ++i)
        {
          const rc_client_achievement_t* achievement = bucket.achievements[i];
          if (!IsUnsupportedEmulatorWarning(achievement))
            continue;
          ++warning_total;
          if (achievement->state == RC_CLIENT_ACHIEVEMENT_STATE_UNLOCKED)
            ++warning_unlocked;
        }
      }
      rc_client_destroy_achievement_list(warning_list);
    }
  }
  long total_achievements = static_cast<long>(summary.num_core_achievements) - static_cast<long>(warning_total);
  if (total_achievements < 0)
    total_achievements = 0;
  long unlocked_achievements =
    static_cast<long>(summary.num_unlocked_achievements) - static_cast<long>(warning_unlocked);
  if (unlocked_achievements < 0)
    unlocked_achievements = 0;

  char rich_presence[256] = "";
  if (client != nullptr)
    rc_client_get_rich_presence_message(client, rich_presence, sizeof(rich_presence));

  std::string json = "{";
  json += "\"available\":true";
  json += ",\"enabled\":";
  json += g_state.enabled ? "true" : "false";
  json += ",\"hardcore\":";
  json += g_state.hardcore ? "true" : "false";
  json += ",\"unofficial\":";
  json += g_state.unofficial ? "true" : "false";
  json += ",\"encore\":";
  json += g_state.encore ? "true" : "false";
  json += ",\"loggedIn\":";
  json += user != nullptr ? "true" : "false";
  json += ",\"gameLoaded\":";
  json += game != nullptr ? "true" : "false";
  json += ",\"loadCanBeRetried\":";
  json += (g_state.load_result == RC_NO_RESPONSE ||
           (g_state.load_result == RC_LOGIN_REQUIRED && g_state.login_result == RC_NO_RESPONSE)) ? "true" : "false";
  json += ",\"loadState\":";
  json += std::to_string(client != nullptr ? rc_client_get_load_game_state(client) : 0);
  json += ",\"richPresence\":";
  AppendJsonString(&json, rich_presence);
  json += ",\"lastError\":";
  AppendJsonString(&json, g_state.last_error.c_str());
  json += ",\"user\":";
  if (user != nullptr)
  {
    char avatar[512] = "";
    rc_client_user_get_image_url(user, avatar, sizeof(avatar));
    json += "{\"username\":";
    AppendJsonString(&json, user->username);
    json += ",\"displayName\":";
    AppendJsonString(&json, user->display_name);
    json += ",\"token\":";
    AppendJsonString(&json, user->token);
    json += ",\"score\":" + std::to_string(user->score);
    json += ",\"scoreSoftcore\":" + std::to_string(user->score_softcore);
    json += ",\"avatarUrl\":";
    AppendJsonString(&json, avatar);
    json += "}";
  }
  else
  {
    json += "null";
  }
  json += ",\"game\":";
  if (game != nullptr)
  {
    char badge[512] = "";
    rc_client_game_get_image_url(game, badge, sizeof(badge));
    json += "{\"id\":" + std::to_string(game->id);
    json += ",\"title\":";
    AppendJsonString(&json, game->title);
    json += ",\"badgeUrl\":";
    AppendJsonString(&json, badge);
    json += "}";
  }
  else
  {
    json += "null";
  }
  json += ",\"summary\":{\"total\":" + std::to_string(total_achievements);
  json += ",\"unlocked\":" + std::to_string(unlocked_achievements);
  json += ",\"unsupported\":" + std::to_string(summary.num_unsupported_achievements);
  json += ",\"points\":" + std::to_string(summary.points_core);
  json += ",\"pointsUnlocked\":" + std::to_string(summary.points_unlocked);
  json += ",\"beatenTime\":" + std::to_string(static_cast<long long>(summary.beaten_time));
  json += ",\"completedTime\":" + std::to_string(static_cast<long long>(summary.completed_time));
  json += "}}";
  return emucorer::jni::NewString(env, json);
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_achievementsAchievementsJson(JNIEnv* env, jobject)
{
  std::lock_guard<std::recursive_mutex> lock(g_state.mutex);
  if (g_state.client == nullptr)
    return emucorer::jni::NewString(env, "[]");

  rc_client_achievement_list_t* list = rc_client_create_achievement_list(
    g_state.client, RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE, RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_PROGRESS);
  if (list == nullptr)
    return emucorer::jni::NewString(env, "[]");

  std::string json = "[";
  bool first_item = true;
  for (uint32_t bucket_index = 0; bucket_index < list->num_buckets; ++bucket_index)
  {
    const rc_client_achievement_bucket_t& bucket = list->buckets[bucket_index];
    for (size_t i = 0; i < bucket.num_achievements; ++i)
    {
      const rc_client_achievement_t* achievement = bucket.achievements[i];
      if (achievement == nullptr || IsUnsupportedEmulatorWarning(achievement))
        continue;

      char badge[512] = "";
      char badge_locked[512] = "";
      rc_client_achievement_get_image_url(achievement, achievement->state, badge, sizeof(badge));
      rc_client_achievement_get_image_url(achievement, RC_CLIENT_ACHIEVEMENT_STATE_INACTIVE, badge_locked,
                                          sizeof(badge_locked));

      if (!first_item)
        json += ",";
      first_item = false;
      json += "{\"id\":" + std::to_string(achievement->id);
      json += ",\"title\":";
      AppendJsonString(&json, achievement->title);
      json += ",\"description\":";
      AppendJsonString(&json, achievement->description);
      json += ",\"points\":" + std::to_string(achievement->points);
      json += ",\"state\":" + std::to_string(achievement->state);
      json += ",\"bucket\":";
      AppendJsonString(&json, AchievementBucketName(achievement->bucket));
      json += ",\"unlocked\":" + std::string(achievement->state == RC_CLIENT_ACHIEVEMENT_STATE_UNLOCKED ? "true" : "false");
      json += ",\"unlockTime\":" + std::to_string(static_cast<long long>(achievement->unlock_time));
      json += ",\"measuredProgress\":";
      AppendJsonString(&json, achievement->measured_progress);
      json += ",\"measuredPercent\":" + std::to_string(achievement->measured_percent);
      json += ",\"rarity\":" + std::to_string(achievement->rarity);
      json += ",\"type\":" + std::to_string(achievement->type);
      json += ",\"badgeUrl\":";
      AppendJsonString(&json, badge);
      json += ",\"badgeLockedUrl\":";
      AppendJsonString(&json, badge_locked);
      json += "}";
    }
  }
  json += "]";

  rc_client_destroy_achievement_list(list);
  return emucorer::jni::NewString(env, json);
}

extern "C" JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_achievementsSetOverlayOptions(
    JNIEnv*, jobject, jboolean leaderboardPopups, jboolean indicators, jboolean trackers, jboolean soundEffects)
{
  std::lock_guard<std::recursive_mutex> lock(g_state.mutex);
  g_state.leaderboard_popups = leaderboardPopups == JNI_TRUE;
  g_state.sound_effects = soundEffects == JNI_TRUE;
  if (!g_state.indicators && indicators == JNI_TRUE)
  {
    g_state.overlay.Resend(ra_overlay::CHALLENGE);
    g_state.overlay.Resend(ra_overlay::PROGRESS);
  }
  if (!g_state.trackers && trackers == JNI_TRUE)
    g_state.overlay.Resend(ra_overlay::TRACKER);
  g_state.indicators = indicators == JNI_TRUE;
  g_state.trackers = trackers == JNI_TRUE;
}

extern "C" JNIEXPORT jstring JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_achievementsPollEventsJson(JNIEnv* env, jobject)
{
  std::lock_guard<std::recursive_mutex> lock(g_state.mutex);
  PumpHttpResponsesLocked();

  std::string json = "[";
  const auto add = [&json](const std::string& event) {
    if (json.size() > 1)
      json += ",";
    json += event;
  };
  if (g_state.overlay.TakeCleared())
    add("{\"type\":\"indicators_clear\"}");
  for (const std::string& event : g_state.events)
    add(event);
  g_state.events.clear();
  const bool wanted[ra_overlay::KIND_COUNT] = {g_state.indicators, g_state.indicators, g_state.trackers};
  g_state.overlay.Take(wanted, [&add](const ra_overlay::Item& item) { add(IndicatorJson(item)); });
  json += "]";
  return emucorer::jni::NewString(env, json);
}
