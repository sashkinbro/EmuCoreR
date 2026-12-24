// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Stereo sample queue between the emulation thread and the audio callback, and the resampler in front of it.
// No Android code here, so that core/ecr/oracles/audio_oracle.cpp can check it.
#pragma once

#include <arm_neon.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <numeric>
#include <vector>

namespace emucorer::audio {

// One thread writes, one reads, any may ask for the level or clear. Nobody waits: the reader is a real-time callback.
class SampleQueue {
public:
    static constexpr uint32_t kCapacity = 65536;  // frames, a power of two
    static constexpr uint32_t kFadeFrames = 128;  // long enough to remove a click

    // Frames that don't fit are dropped, which only happens while nothing is read.
    void Write(const int16_t* data, size_t frames) {
        const uint64_t write = m_write.load(std::memory_order_relaxed);
        const uint32_t space = kCapacity - static_cast<uint32_t>(write - m_read.load(std::memory_order_acquire));
        const uint32_t count = static_cast<uint32_t>(std::min<size_t>(frames, space));
        const uint32_t start = static_cast<uint32_t>(write & kMask);
        const uint32_t first = std::min(count, kCapacity - start);
        std::memcpy(&m_samples[start * 2], data, first * 2 * sizeof(int16_t));
        std::memcpy(&m_samples[0], data + first * 2, (count - first) * 2 * sizeof(int16_t));
        m_write.store(write + count, std::memory_order_release);
    }

    // Fills out and returns how many frames of it are real. If more than limit frames are waiting, as when the game
    // runs without a frame limit, all but the newest `keep` are skipped, so that the sound is never late.
    uint32_t Read(int16_t* out, uint32_t frames, uint32_t limit, uint32_t keep, float gain) {
        uint64_t read = m_read.load(std::memory_order_relaxed);
        const uint64_t cleared = m_cleared.load(std::memory_order_acquire);
        if (cleared > read) {
            read = cleared;
            StartFade();
        }
        const uint64_t write = m_write.load(std::memory_order_acquire);

        uint64_t skipped_from = 0;
        uint32_t cross_fade = 0;
        keep = std::max({keep, frames, kFadeFrames});
        if (write - read > std::max(limit, keep + kFadeFrames)) {
            skipped_from = read;
            read = write - keep;
            cross_fade = kFadeFrames;
        }

        const uint32_t count = static_cast<uint32_t>(std::min<uint64_t>(frames, write - read));
        for (uint32_t i = 0; i < count; i++) {
            float sample[2];
            Load(read + i, sample);
            if (i < cross_fade) {
                float old_sample[2];
                Load(skipped_from + i, old_sample);
                const float t = static_cast<float>(i + 1) / static_cast<float>(cross_fade + 1);
                for (int c = 0; c < 2; c++) sample[c] = old_sample[c] + (sample[c] - old_sample[c]) * t;
            }
            float volume = gain;
            if (m_fade_in < kFadeFrames) volume *= static_cast<float>(++m_fade_in) / static_cast<float>(kFadeFrames);
            Store(out + i * 2, sample[0] * volume, sample[1] * volume);
        }
        m_read.store(read + count, std::memory_order_release);

        if (count < frames) {
            StartFade();
            for (uint32_t i = count; i < frames; i++) Store(out + i * 2, 0.0f, 0.0f);
        }
        return count;
    }

    // Frames that were written and will still be played. Exact on the writing thread; on another one the queue can move
    // meanwhile, and the result is then a little too low.
    uint32_t Level() const {
        const uint64_t write = m_write.load(std::memory_order_acquire);
        const uint64_t from =
            std::max(m_read.load(std::memory_order_acquire), m_cleared.load(std::memory_order_acquire));
        return static_cast<uint32_t>(write - std::min(write, from));
    }

    void Clear() { m_cleared.store(m_write.load(std::memory_order_acquire), std::memory_order_release); }

private:
    static constexpr uint32_t kMask = kCapacity - 1;

    void Load(uint64_t position, float* sample) const {
        sample[0] = m_samples[(position & kMask) * 2 + 0];
        sample[1] = m_samples[(position & kMask) * 2 + 1];
    }

    // What was played last dies away instead of being cut to zero, and what comes next fades in.
    void StartFade() {
        m_fade_in = 0;
        for (int c = 0; c < 2; c++) m_tail[c] = m_last[c];
    }

    void Store(int16_t* out, float left, float right) {
        const float value[2] = {left, right};
        for (int c = 0; c < 2; c++) {
            m_tail[c] = std::fabs(m_tail[c]) < 1.0f ? 0.0f : m_tail[c] * 0.95f;
            m_last[c] = std::clamp(value[c] + m_tail[c], -32768.0f, 32767.0f);
            out[c] = static_cast<int16_t>(std::lrintf(m_last[c]));
        }
    }

    // Positions only grow. 32 bits would wrap around within a day.
    alignas(64) std::atomic<uint64_t> m_write{0};
    alignas(64) std::atomic<uint64_t> m_read{0};
    std::atomic<uint64_t> m_cleared{0};
    // Of the reader only.
    uint32_t m_fade_in = 0;
    float m_last[2] = {};
    float m_tail[2] = {};
    alignas(64) std::array<int16_t, kCapacity * 2> m_samples{};
};

// Windowed-sinc resampler for a fixed ratio of two rates. The position is a whole number of 1/m_phases steps, so it
// never drifts.
class Resampler {
public:
    void SetRates(uint32_t input, uint32_t output) {
        m_input_rate = input;
        m_output_rate = output;
        const uint32_t divisor = std::gcd(input, output);
        m_phases = output / divisor;
        m_step = input / divisor;
        m_phase = 0;

        // The lower rate decides what can be kept, and how long the filter has to be.
        const double cutoff = std::min(1.0, static_cast<double>(output) / input);
        m_taps = (static_cast<uint32_t>(std::ceil(kBaseTaps / cutoff)) + 3u) & ~3u;
        m_filter.assign(static_cast<size_t>(m_phases) * m_taps, 0.0f);
        for (uint32_t phase = 0; phase < m_phases; phase++) {
            float* filter = &m_filter[static_cast<size_t>(phase) * m_taps];
            double sum = 0.0;
            for (uint32_t tap = 0; tap < m_taps; tap++) {
                const double x = static_cast<double>(tap) - (m_taps / 2 - 1) - static_cast<double>(phase) / m_phases;
                const double value = cutoff * Sinc(cutoff * x) * Window(x / (m_taps / 2));
                filter[tap] = static_cast<float>(value);
                sum += value;
            }
            // Every phase must pass a constant unchanged, or a quiet tone is added.
            for (uint32_t tap = 0; tap < m_taps; tap++) filter[tap] = static_cast<float>(filter[tap] / sum);
        }
        m_history.assign(static_cast<size_t>(m_taps - 1) * 2, 0.0f);
    }

    uint32_t InputRate() const { return m_input_rate; }
    uint32_t OutputRate() const { return m_output_rate; }

    // Returns the resampled frames; they stay valid until the next call.
    const std::vector<int16_t>& Process(const int16_t* data, size_t frames) {
        const size_t kept = m_history.size();
        m_history.resize(kept + frames * 2);
        for (size_t i = 0; i < frames * 2; i++) m_history[kept + i] = static_cast<float>(data[i]);

        const size_t available = m_history.size() / 2;
        // As many as fit before the last whole filter, one more for the rest of a step.
        m_output.resize(available < m_taps ? 0 : ((available - m_taps + 1) * m_phases / m_step + 2) * 2);
        int16_t* output = m_output.data();
        size_t position = 0;
        while (position + m_taps <= available) {
            const float* filter = &m_filter[static_cast<size_t>(m_phase) * m_taps];
            const float* source = &m_history[position * 2];
            // m_taps is a multiple of four. The compiler may not reorder float additions by itself.
            float32x4_t sum_left = vdupq_n_f32(0.0f);
            float32x4_t sum_right = vdupq_n_f32(0.0f);
            for (uint32_t tap = 0; tap < m_taps; tap += 4) {
                const float32x4x2_t samples = vld2q_f32(source + tap * 2);
                const float32x4_t factors = vld1q_f32(filter + tap);
                sum_left = vfmaq_f32(sum_left, samples.val[0], factors);
                sum_right = vfmaq_f32(sum_right, samples.val[1], factors);
            }
            // Adds up each side, rounds to the nearest number and keeps it within 16 bits.
            const float32x4_t pairs = vpaddq_f32(sum_left, sum_right);
            const int16x4_t samples = vqmovn_s32(vcvtnq_s32_f32(vpaddq_f32(pairs, pairs)));
            vst1_lane_s32(reinterpret_cast<int32_t*>(output), vreinterpret_s32_s16(samples), 0);
            output += 2;
            for (m_phase += m_step; m_phase >= m_phases; m_phase -= m_phases) position++;
        }
        m_output.resize(static_cast<size_t>(output - m_output.data()));
        // A step is always shorter than the filter, so this is not more than there is.
        m_history.erase(m_history.begin(), m_history.begin() + static_cast<ptrdiff_t>(position * 2));
        return m_output;
    }

private:
    static constexpr double kPi = 3.14159265358979323846;
    static constexpr double kBaseTaps = 48.0;
    static constexpr double kWindowBeta = 8.0;  // stop band at about -80 dB

    static double Sinc(double x) { return x == 0.0 ? 1.0 : std::sin(kPi * x) / (kPi * x); }
    static double Bessel(double x) {
        double sum = 1.0;
        double term = 1.0;
        for (int k = 1; k < 40; k++) {
            term *= (x / (2.0 * k)) * (x / (2.0 * k));
            sum += term;
        }
        return sum;
    }
    static double Window(double x) {
        return std::fabs(x) >= 1.0 ? 0.0 : Bessel(kWindowBeta * std::sqrt(1.0 - x * x)) / Bessel(kWindowBeta);
    }

    uint32_t m_input_rate = 0;
    uint32_t m_output_rate = 0;
    uint32_t m_phases = 1;
    uint32_t m_step = 1;
    uint32_t m_phase = 0;
    uint32_t m_taps = 0;
    std::vector<float> m_filter;
    std::vector<float> m_history;
    std::vector<int16_t> m_output;
};

}  // namespace emucorer::audio
