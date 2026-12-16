// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
//
// APerformanceHint session, resolved at run time so the library still loads on
// devices without it (the NDK API starts at Android 13; vendors may also return
// no manager or refuse a session). See android_adpf.h.
#include "android_adpf.h"

#include <android/log.h>
#include <dlfcn.h>

#include <mutex>

#define ADPF_TAG "EmuCoreR-ADPF"
#ifdef NDEBUG
#define ADPF_LOGI(...) ((void)0)
#define ADPF_LOGW(...) ((void)0)
#else
#define ADPF_LOGI(...) __android_log_print(ANDROID_LOG_INFO, ADPF_TAG, __VA_ARGS__)
#define ADPF_LOGW(...) __android_log_print(ANDROID_LOG_WARN, ADPF_TAG, __VA_ARGS__)
#endif

namespace emucorer::adpf {
namespace {

struct APerformanceHintManager;
struct APerformanceHintSession;

using FnGetManager = APerformanceHintManager *(*)();
using FnCreateSession = APerformanceHintSession *(*)(APerformanceHintManager *, const int32_t *, size_t, int64_t);
using FnUpdateTargetWorkDuration = int (*)(APerformanceHintSession *, int64_t);
using FnReportActualWorkDuration = int (*)(APerformanceHintSession *, int64_t);
using FnCloseSession = void (*)(APerformanceHintSession *);
using FnSetThreads = int (*)(APerformanceHintSession *, const int32_t *, size_t);

struct Api {
  bool attempted = false;
  bool available = false;
  FnGetManager getManager = nullptr;
  FnCreateSession createSession = nullptr;
  FnUpdateTargetWorkDuration updateTarget = nullptr;
  FnReportActualWorkDuration reportActual = nullptr;
  FnCloseSession closeSession = nullptr;
  FnSetThreads setThreads = nullptr;  // Android 14+
  APerformanceHintManager *manager = nullptr;
};

std::mutex s_mutex;
Api s_api;
APerformanceHintSession *s_session = nullptr;
std::vector<int32_t> s_sessionTids;
int64_t s_targetNs = 0;

bool EnsureLoadedLocked() {
  if (s_api.attempted) return s_api.available;
  s_api.attempted = true;

  void *libandroid = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
  if (libandroid == nullptr) {
    ADPF_LOGW("libandroid.so unavailable; performance hints disabled");
    return false;
  }
  s_api.getManager = reinterpret_cast<FnGetManager>(dlsym(libandroid, "APerformanceHint_getManager"));
  s_api.createSession = reinterpret_cast<FnCreateSession>(dlsym(libandroid, "APerformanceHint_createSession"));
  s_api.updateTarget = reinterpret_cast<FnUpdateTargetWorkDuration>(
      dlsym(libandroid, "APerformanceHint_updateTargetWorkDuration"));
  s_api.reportActual = reinterpret_cast<FnReportActualWorkDuration>(
      dlsym(libandroid, "APerformanceHint_reportActualWorkDuration"));
  s_api.closeSession = reinterpret_cast<FnCloseSession>(dlsym(libandroid, "APerformanceHint_closeSession"));
  s_api.setThreads = reinterpret_cast<FnSetThreads>(dlsym(libandroid, "APerformanceHint_setThreads"));
  if (s_api.getManager == nullptr || s_api.createSession == nullptr || s_api.updateTarget == nullptr ||
      s_api.reportActual == nullptr || s_api.closeSession == nullptr) {
    ADPF_LOGI("APerformanceHint API not present on this Android version");
    return false;
  }
  s_api.manager = s_api.getManager();
  s_api.available = s_api.manager != nullptr;
  if (!s_api.available) ADPF_LOGW("APerformanceHint manager unavailable");
  return s_api.available;
}

void CloseSessionLocked() {
  if (s_session != nullptr && s_api.closeSession != nullptr) {
    s_api.closeSession(s_session);
    ADPF_LOGI("Hint session closed");
  }
  s_session = nullptr;
  s_sessionTids.clear();
  s_targetNs = 0;
}

}  // namespace

void UpdateSessionThreads(const int32_t *tids, size_t count, int64_t targetNs) {
  std::vector<int32_t> threads = NormalizeThreads(tids, count);
  const int64_t target = ClampTargetNs(targetNs);

  std::lock_guard<std::mutex> lock(s_mutex);
  if (!EnsureLoadedLocked()) return;
  if (threads.empty() || target == 0) {
    CloseSessionLocked();
    return;
  }

  if (s_session != nullptr && s_sessionTids == threads) {
    if (s_targetNs != target && s_api.updateTarget(s_session, target) == 0) {
      s_targetNs = target;
      ADPF_LOGI("Hint session target %.2f ms", target / 1e6);
    }
    return;
  }

  if (s_session != nullptr && s_api.setThreads != nullptr &&
      s_api.setThreads(s_session, threads.data(), threads.size()) == 0) {
    s_sessionTids = std::move(threads);
    if (s_targetNs != target && s_api.updateTarget(s_session, target) == 0) s_targetNs = target;
    ADPF_LOGI("Hint session moved to %zu thread(s), target %.2f ms", s_sessionTids.size(), s_targetNs / 1e6);
    return;
  }

  CloseSessionLocked();
  s_session = s_api.createSession(s_api.manager, threads.data(), threads.size(), target);
  if (s_session == nullptr) {
    ADPF_LOGW("Hint session refused for %zu thread(s)", threads.size());
    return;
  }
  s_sessionTids = std::move(threads);
  s_targetNs = target;
  ADPF_LOGI("Hint session created for %zu thread(s) (first tid %d), target %.2f ms", s_sessionTids.size(),
            s_sessionTids[0], target / 1e6);
}

void ReportActualDuration(int64_t actualNs) {
  if (actualNs <= 0) return;
  std::unique_lock<std::mutex> lock(s_mutex, std::try_to_lock);
  if (!lock.owns_lock() || s_session == nullptr || !s_api.available) return;
  s_api.reportActual(s_session, std::clamp(actualNs, kMinActualNs, kMaxActualNs));
}

void Shutdown() {
  std::lock_guard<std::mutex> lock(s_mutex);
  CloseSessionLocked();
}

bool HasSession() {
  std::lock_guard<std::mutex> lock(s_mutex);
  return s_session != nullptr;
}

}  // namespace emucorer::adpf
