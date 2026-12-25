// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
//
// AAudio output. The stream runs at the rate of the device, which its fast path requires; the samples of the console
// are resampled on the thread that mixes them.
#include "audio_output.h"

#include <aaudio/AAudio.h>
#include <android/log.h>
#include <dlfcn.h>
#include <jni.h>

#include "audio_queue.h"

#define LOG_TAG "EmuCoreR"
#ifndef NDEBUG
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#else
#define LOGI(...) ((void)0)
#endif
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

// The core: frames of sound that it is still mixing, for the emulation thread.
extern "C" uint32_t EmuCoreRGetFramesToUpload();

namespace emucorer::audio {
namespace {

constexpr uint32_t kConsoleRate = 44100;
// Samples arrive once per emulated frame, so this much passes between two arrivals at the lowest frame rate.
constexpr int32_t kLongestFrameMs = 20;
// Part of the high water mark the frame pacing steers the queue to, see FramePacer.kt.
constexpr float kTargetFraction = 0.75f;

struct Output {
    AAudioStream* stream = nullptr;
    int32_t sample_rate = 0;
    // The frame pacing keeps the queue under this level.
    int32_t high_water_frames = 0;
    std::atomic<bool> failed{false};
    std::atomic<int64_t> last_error{0};
    std::atomic<int32_t> state{0};
    std::atomic<uint64_t> callback_frames{0};
    std::atomic<uint64_t> silence_frames{0};
};

// Both outlive the streams: a stream that was lost is replaced in the middle of the game.
SampleQueue s_queue;
Resampler s_resampler;
std::atomic<uint32_t> s_output_rate{kConsoleRate};

std::atomic<int32_t> s_latency_ms{50};
std::atomic<bool> s_low_latency{false};
std::atomic<float> s_gain{1.0f};

int32_t MsToFrames(int32_t ms, int32_t rate) { return static_cast<int32_t>(static_cast<int64_t>(ms) * rate / 1000); }

aaudio_data_callback_result_t DataCallback(AAudioStream*, void* user_data, void* audio_data, int32_t num_frames) {
    auto* output = static_cast<Output*>(user_data);
    if (num_frames <= 0) return AAUDIO_CALLBACK_RESULT_CONTINUE;

    // With the frame limit the level never gets two frames above the high water mark.
    const uint32_t frames = static_cast<uint32_t>(num_frames);
    const uint32_t limit =
        static_cast<uint32_t>(output->high_water_frames + MsToFrames(2 * kLongestFrameMs, output->sample_rate));
    const uint32_t keep = static_cast<uint32_t>(static_cast<float>(output->high_water_frames) * kTargetFraction);
    const uint32_t played = s_queue.Read(static_cast<int16_t*>(audio_data), frames, limit, keep,
                                         s_gain.load(std::memory_order_relaxed));
    output->callback_frames.fetch_add(frames, std::memory_order_relaxed);
    output->silence_frames.fetch_add(frames - played, std::memory_order_relaxed);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void ErrorCallback(AAudioStream*, void* user_data, aaudio_result_t error) {
    auto* output = static_cast<Output*>(user_data);
    output->last_error.store(error);
    output->state.store(0);
    output->failed.store(true);
}

void SetGameUsage(AAudioStreamBuilder* builder) {
    // API 28, and the app runs on 26.
    using SetUsage = void (*)(AAudioStreamBuilder*, int32_t);
    static const auto set_usage = reinterpret_cast<SetUsage>(dlsym(RTLD_DEFAULT, "AAudioStreamBuilder_setUsage"));
    if (set_usage != nullptr) set_usage(builder, 14);  // AAUDIO_USAGE_GAME
}

aaudio_result_t OpenStream(Output* output, bool low_latency) {
    AAudioStreamBuilder* builder = nullptr;
    aaudio_result_t result = AAudio_createStreamBuilder(&builder);
    if (result != AAUDIO_OK) return result;
    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setChannelCount(builder, 2);
    AAudioStreamBuilder_setBufferCapacityInFrames(builder, 2400);
    AAudioStreamBuilder_setPerformanceMode(
        builder, low_latency ? AAUDIO_PERFORMANCE_MODE_LOW_LATENCY : AAUDIO_PERFORMANCE_MODE_NONE);
    SetGameUsage(builder);
    AAudioStreamBuilder_setDataCallback(builder, DataCallback, output);
    AAudioStreamBuilder_setErrorCallback(builder, ErrorCallback, output);
    result = AAudioStreamBuilder_openStream(builder, &output->stream);
    AAudioStreamBuilder_delete(builder);
    if (result != AAUDIO_OK) output->stream = nullptr;
    return result;
}

Output* CreateOutput() {
    auto* output = new Output();
    const bool low_latency = s_low_latency.load();
    aaudio_result_t result = OpenStream(output, low_latency);
    if (result != AAUDIO_OK && low_latency) {
        // Some devices refuse the request outright.
        LOGI("AAudio low latency open failed (%d); retrying without", result);
        result = OpenStream(output, false);
    }
    if (result != AAUDIO_OK) {
        LOGE("AAudio open failed: %d", result);
        delete output;
        return nullptr;
    }

    // Never let the buffer collapse to the minimum of the platform: a couple of bursts of the fast path is not enough
    // on a busy device.
    const int32_t burst = AAudioStream_getFramesPerBurst(output->stream);
    int32_t device_buffer = std::clamp(burst * 2, 512, 1024);
    const int32_t capacity = AAudioStream_getBufferCapacityInFrames(output->stream);
    if (capacity > 0) device_buffer = std::min(device_buffer, capacity);
    AAudioStream_setBufferSizeInFrames(output->stream, device_buffer);

    // The latency setting is how much the queue holds. It has to last until the next frame has been emulated, and the
    // bursts that are taken from it must not look like a wrong level to the frame pacing.
    output->sample_rate = AAudioStream_getSampleRate(output->stream);
    const int32_t target =
        std::max({MsToFrames(s_latency_ms.load(), output->sample_rate),
                  MsToFrames(kLongestFrameMs, output->sample_rate) + burst, burst * 2});
    output->high_water_frames = static_cast<int32_t>(static_cast<float>(target) / kTargetFraction);

    const uint32_t rate = static_cast<uint32_t>(output->sample_rate);
    if (s_output_rate.exchange(rate) != rate) s_queue.Clear();
    LOGI("AAudio mode %d, %d Hz, burst %d, buffer %d, queue %d ms",
         static_cast<int>(AAudioStream_getPerformanceMode(output->stream)), output->sample_rate, burst,
         AAudioStream_getBufferSizeInFrames(output->stream), target * 1000 / output->sample_rate);
    return output;
}

Output* FromHandle(jlong handle) { return reinterpret_cast<Output*>(handle); }

}  // namespace

void Submit(const int16_t* data, size_t frames) {
    const uint32_t rate = s_output_rate.load(std::memory_order_relaxed);
    if (rate == kConsoleRate) {
        s_queue.Write(data, frames);
        return;
    }

    if (s_resampler.OutputRate() != rate) s_resampler.SetRates(kConsoleRate, rate);
    const std::vector<int16_t>& resampled = s_resampler.Process(data, frames);
    s_queue.Write(resampled.data(), resampled.size() / 2);
}

}  // namespace emucorer::audio

using namespace emucorer::audio;

extern "C" {

JNIEXPORT void JNICALL Java_com_sbro_emucorer_core_NativeCoreBridge_setAudioOutputLatencyMs(JNIEnv*, jobject,
                                                                                            jint milliseconds) {
    s_latency_ms.store(std::clamp(static_cast<int32_t>(milliseconds), 1, 500));
}

JNIEXPORT void JNICALL Java_com_sbro_emucorer_core_NativeCoreBridge_setAudioLowLatency(JNIEnv*, jobject,
                                                                                       jboolean enabled) {
    s_low_latency.store(enabled == JNI_TRUE);
}

JNIEXPORT void JNICALL Java_com_sbro_emucorer_core_NativeCoreBridge_setAudioGain(JNIEnv*, jobject, jfloat gain) {
    s_gain.store(gain >= 0.0f ? std::min(gain, 1.0f) : 0.0f, std::memory_order_relaxed);
}

JNIEXPORT jlong JNICALL Java_com_sbro_emucorer_core_NativeCoreBridge_createAudioOutput(JNIEnv*, jobject) {
    return reinterpret_cast<jlong>(CreateOutput());
}

JNIEXPORT void JNICALL Java_com_sbro_emucorer_core_NativeCoreBridge_destroyAudioOutput(JNIEnv*, jobject,
                                                                                       jlong handle) {
    Output* output = FromHandle(handle);
    if (output == nullptr) return;
    AAudioStream_requestStop(output->stream);
    AAudioStream_close(output->stream);
    delete output;
}

JNIEXPORT jint JNICALL Java_com_sbro_emucorer_core_NativeCoreBridge_startAudioOutput(JNIEnv*, jobject, jlong handle) {
    Output* output = FromHandle(handle);
    if (output == nullptr) return -1;
    const bool ok = AAudioStream_requestStart(output->stream) == AAUDIO_OK;
    output->state.store(ok ? 1 : 0);
    return ok ? 0 : -2;
}

JNIEXPORT jint JNICALL Java_com_sbro_emucorer_core_NativeCoreBridge_pauseAudioOutput(JNIEnv*, jobject, jlong handle) {
    Output* output = FromHandle(handle);
    if (output == nullptr) return -1;
    const bool ok = AAudioStream_requestPause(output->stream) == AAUDIO_OK;
    output->state.store(ok ? 2 : 0);
    return ok ? 0 : -2;
}

JNIEXPORT jint JNICALL Java_com_sbro_emucorer_core_NativeCoreBridge_flushAudioOutput(JNIEnv*, jobject, jlong handle) {
    Output* output = FromHandle(handle);
    if (output == nullptr) return -1;
    const aaudio_result_t result = AAudioStream_requestFlush(output->stream);
    s_queue.Clear();
    return (result == AAUDIO_OK || result == AAUDIO_ERROR_INVALID_STATE) ? 0 : -2;
}

// The queue outlives a game, and the next one must not start with its last sound.
JNIEXPORT void JNICALL Java_com_sbro_emucorer_core_NativeCoreBridge_resetAudioQueue(JNIEnv*, jobject) {
    s_queue.Clear();
}

// Frames waiting to be played, with those that are only just being mixed, or -1 if the stream was lost. Emulation thread
// only.
JNIEXPORT jint JNICALL Java_com_sbro_emucorer_core_NativeCoreBridge_audioOutputBufferedFrames(JNIEnv*, jobject,
                                                                                              jlong handle) {
    Output* output = FromHandle(handle);
    if (output == nullptr || output->failed.load()) return -1;
    uint32_t mixing = EmuCoreRGetFramesToUpload();
    uint32_t level = s_queue.Level();
    if (mixing != 0) {
        // They may have come into the queue in between.
        const uint32_t before = mixing;
        mixing = EmuCoreRGetFramesToUpload();
        if (mixing != before) level = s_queue.Level();
    }
    return static_cast<jint>(level + static_cast<uint64_t>(mixing) * s_output_rate.load() / kConsoleRate);
}

JNIEXPORT jint JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_audioOutputPacingHighWaterFrames(JNIEnv*, jobject, jlong handle) {
    Output* output = FromHandle(handle);
    return output != nullptr ? output->high_water_frames : 0;
}

JNIEXPORT jlongArray JNICALL Java_com_sbro_emucorer_core_NativeCoreBridge_audioOutputStats(JNIEnv* env, jobject,
                                                                                           jlong handle) {
    Output* output = FromHandle(handle);
    if (output == nullptr) return nullptr;
    const jlong values[8] = {
        output->state.load(),
        output->last_error.load(),
        output->sample_rate,
        0,
        static_cast<jlong>(s_queue.Level()),
        0,
        static_cast<jlong>(output->callback_frames.load()),
        static_cast<jlong>(output->silence_frames.load()),
    };
    jlongArray result = env->NewLongArray(8);
    if (result != nullptr) env->SetLongArrayRegion(result, 0, 8, values);
    return result;
}

}  // extern "C"
