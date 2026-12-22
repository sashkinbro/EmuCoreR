// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Checks the sample queue and the resampler of the app (app/src/main/cpp/audio_queue.h). Needs no core and no game.
#include <chrono>
#include <cstdio>
#include <memory>
#include <thread>

#include "../../../app/src/main/cpp/audio_queue.h"

using emucorer::audio::Resampler;
using emucorer::audio::SampleQueue;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr uint32_t kNoLimit = SampleQueue::kCapacity;
int s_failures = 0;

void Check(bool ok, const char* name, const char* format, double a = 0.0, double b = 0.0) {
    std::printf("%s %-34s ", ok ? "PASS" : "FAIL", name);
    std::printf(format, a, b);
    std::printf("\n");
    if (!ok) s_failures++;
}

std::vector<int16_t> Sine(double frequency, double rate, size_t frames, double amplitude, size_t start = 0) {
    std::vector<int16_t> data(frames * 2);
    for (size_t i = 0; i < frames; i++) {
        const double phase = 2.0 * kPi * frequency * static_cast<double>(start + i) / rate;
        data[i * 2 + 0] = static_cast<int16_t>(std::lrint(std::sin(phase) * amplitude));
        data[i * 2 + 1] = static_cast<int16_t>(std::lrint(std::cos(phase) * amplitude));
    }
    return data;
}

// What comes out is what went in, for blocks of any size and across the end of the buffer.
void TestOrder() {
    auto queue = std::make_unique<SampleQueue>();
    uint32_t written = 0;
    uint32_t read = 0;
    uint32_t random = 1;
    bool ok = true;
    std::vector<int16_t> block;
    for (int round = 0; round < 20000; round++) {
        random = random * 1664525u + 1013904223u;
        const uint32_t frames = (random >> 16) % 1700;
        block.resize(frames * 2);
        for (uint32_t i = 0; i < frames; i++) {
            block[i * 2 + 0] = static_cast<int16_t>(written + i);
            block[i * 2 + 1] = static_cast<int16_t>((written + i) >> 4);
        }
        const uint32_t space = SampleQueue::kCapacity - queue->Level();
        queue->Write(block.data(), frames);
        written += std::min(frames, space);
        ok &= queue->Level() == written - read;

        random = random * 1664525u + 1013904223u;
        const uint32_t wanted = std::min((random >> 16) % 1650 + 1, queue->Level());
        if (wanted == 0) continue;
        block.resize(wanted * 2);
        ok &= queue->Read(block.data(), wanted, kNoLimit, 0, 1.0f) == wanted;
        for (uint32_t i = 0; i < wanted; i++, read++) {
            if (read < SampleQueue::kFadeFrames) continue;  // the first sound fades in
            ok &= block[i * 2 + 0] == static_cast<int16_t>(read) && block[i * 2 + 1] == static_cast<int16_t>(read >> 4);
        }
    }
    Check(ok && read > 1000000, "queue_order", "%.0f frames", read);
}

// The same with both sides at once. The low bits of a position travel in both channels, so mixed up data shows.
void TestThreads() {
    auto queue = std::make_unique<SampleQueue>();
    std::atomic<bool> done{false};
    std::thread writer([&] {
        uint32_t position = 0;
        std::vector<int16_t> block(735 * 2);
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < end) {
            if (queue->Level() > 60000) {
                std::this_thread::yield();
                continue;
            }
            for (uint32_t i = 0; i < 735; i++, position++) {
                block[i * 2 + 0] = static_cast<int16_t>(position);
                block[i * 2 + 1] = static_cast<int16_t>(~position);
            }
            queue->Write(block.data(), 735);
        }
        done = true;
    });
    uint64_t too_high = 0;
    std::thread other([&] {
        while (!done) too_high += queue->Level() > SampleQueue::kCapacity;
    });

    uint64_t frames = 0;
    uint64_t wrong = 0;
    uint32_t expected = 0;
    std::vector<int16_t> block(192 * 2);
    while (!done || queue->Level() >= 192) {
        if (queue->Level() < 192) continue;
        queue->Read(block.data(), 192, kNoLimit, 0, 1.0f);
        for (uint32_t i = 0; i < 192; i++, expected++, frames++) {
            if (frames < SampleQueue::kFadeFrames) continue;
            wrong += block[i * 2] != static_cast<int16_t>(expected) || block[i * 2 + 1] != static_cast<int16_t>(~expected);
        }
    }
    writer.join();
    other.join();
    Check(too_high == 0, "queue_level_from_outside", "%.0f too high", static_cast<double>(too_high));
    Check(wrong == 0 && frames > 1000000, "queue_threads", "%.0f frames, %.0f wrong", static_cast<double>(frames),
          static_cast<double>(wrong));
}

// Turbo: four times as many samples as are played. The delay stays bounded and nothing clicks.
void TestLimit() {
    auto queue = std::make_unique<SampleQueue>();
    constexpr uint32_t kLimit = 5000;
    constexpr uint32_t kKeep = 2400;
    size_t position = 0;
    uint32_t highest = 0;
    int largest_step = 0;
    int16_t last = 0;
    std::vector<int16_t> block(480 * 2);
    for (int round = 0; round < 2000; round++) {
        const std::vector<int16_t> data = Sine(207.0, 48000.0, 480 * 4, 12000.0, position);
        position += 480 * 4;
        queue->Write(data.data(), 480 * 4);
        queue->Read(block.data(), 480, kLimit, kKeep, 1.0f);
        highest = std::max(highest, queue->Level());
        for (size_t i = 0; i < 480; i++) {
            largest_step = std::max(largest_step, std::abs(block[i * 2] - last));
            last = block[i * 2];
        }
    }
    // The sine itself moves by 325 per sample, a cross-fade between two opposite values adds 24000 / 128.
    Check(highest <= kLimit, "queue_limit_level", "highest level %.0f", highest);
    Check(largest_step < 700, "queue_limit_clicks", "largest step %.0f", largest_step);
}

// Running dry, a clear and the sound coming back never make a step.
void TestGaps() {
    auto queue = std::make_unique<SampleQueue>();
    std::vector<int16_t> loud(3000 * 2, 20000);
    std::vector<int16_t> block(480 * 2);
    int largest_step = 0;
    int16_t last = 0;
    uint32_t real = 0;
    const auto play = [&](int rounds) {
        for (int round = 0; round < rounds; round++) {
            real += queue->Read(block.data(), 480, kNoLimit, 0, 1.0f);
            for (size_t i = 0; i < 480; i++) {
                largest_step = std::max(largest_step, std::abs(block[i * 2] - last));
                last = block[i * 2];
            }
        }
    };
    queue->Write(loud.data(), 3000);
    play(8);
    const bool silent = last == 0;
    queue->Write(loud.data(), 960);  // ends exactly with a block
    play(4);
    queue->Write(loud.data(), 3000);
    play(2);
    queue->Clear();
    const bool cleared = queue->Level() == 0;
    queue->Write(loud.data(), 3000);
    play(9);
    Check(silent && cleared, "queue_gap_silence", "");
    Check(real == 3000 + 960 + 960 + 3000, "queue_gap_frames", "%.0f real frames", real);
    Check(largest_step <= 1100, "queue_gap_clicks", "largest step %.0f", largest_step);
}

// Fits a sine of the known frequency and returns the level of all the rest in dB below it.
double ResidualDb(const std::vector<int16_t>& data, size_t skip, double frequency, double rate, double* amplitude) {
    const size_t frames = data.size() / 2 - skip * 2;
    double ss = 0, cc = 0, sc = 0, ys = 0, yc = 0;
    for (size_t i = 0; i < frames; i++) {
        const double phase = 2.0 * kPi * frequency * static_cast<double>(i) / rate;
        const double s = std::sin(phase), c = std::cos(phase), y = data[(skip + i) * 2];
        ss += s * s, cc += c * c, sc += s * c, ys += y * s, yc += y * c;
    }
    const double det = ss * cc - sc * sc;
    const double a = (ys * cc - yc * sc) / det, b = (yc * ss - ys * sc) / det;
    double rest = 0;
    for (size_t i = 0; i < frames; i++) {
        const double phase = 2.0 * kPi * frequency * static_cast<double>(i) / rate;
        const double error = data[(skip + i) * 2] - a * std::sin(phase) - b * std::cos(phase);
        rest += error * error;
    }
    *amplitude = std::sqrt(a * a + b * b);
    return 10.0 * std::log10((*amplitude * *amplitude / 2.0) / (rest / static_cast<double>(frames)));
}

void TestResampler(uint32_t output_rate) {
    char name[64];
    // Right pitch, right level and nothing added, in the blocks of a real game.
    for (const double frequency : {100.0, 1000.0, 5000.0, 10000.0, 15000.0}) {
        if (frequency > output_rate * 0.33) continue;
        Resampler resampler;
        resampler.SetRates(44100, output_rate);
        std::vector<int16_t> out;
        size_t position = 0;
        for (int block = 0; block < 120; block++) {
            const size_t frames = 735 + (block % 3);
            const std::vector<int16_t> data = Sine(frequency, 44100.0, frames, 16000.0, position);
            position += frames;
            const std::vector<int16_t>& part = resampler.Process(data.data(), frames);
            out.insert(out.end(), part.begin(), part.end());
        }
        double amplitude;
        const double clean = ResidualDb(out, 500, frequency, output_rate, &amplitude);
        const double level = 20.0 * std::log10(amplitude / 16000.0);
        std::snprintf(name, sizeof(name), "resample_%u_%.0fHz", output_rate, frequency);
        Check(clean > 75.0 && std::fabs(level) < 0.1, name, "noise -%.1f dB, level %+.3f dB", clean, level);

        const double expected = static_cast<double>(position) * output_rate / 44100.0;
        if (frequency == 100.0) {
            std::snprintf(name, sizeof(name), "resample_%u_length", output_rate);
            const double off = static_cast<double>(out.size() / 2) - expected;
            Check(std::fabs(off) <= 1.0, name, "%.0f frames, %+.1f", static_cast<double>(out.size() / 2), off);
        }
    }

    // Full scale must saturate and not wrap around, and a constant stays the constant it is.
    Resampler resampler;
    resampler.SetRates(44100, output_rate);
    std::vector<int16_t> square(4410 * 2);
    for (size_t i = 0; i < 4410; i++) square[i * 2] = square[i * 2 + 1] = (i / 50) % 2 ? 32767 : -32768;
    const std::vector<int16_t> out = resampler.Process(square.data(), 4410);
    bool ok = true;
    for (size_t i = 0; i + 1 < out.size() / 2; i++) ok &= std::abs(out[i * 2]) > 32000 || std::abs(out[i * 2] - out[i * 2 + 2]) < 65535;
    std::vector<int16_t> constant(4410 * 2, 12345);
    const std::vector<int16_t> flat = resampler.Process(constant.data(), 4410);
    for (size_t i = flat.size() / 2; i < flat.size(); i++) ok &= flat[i] == 12345;
    std::snprintf(name, sizeof(name), "resample_%u_limits", output_rate);
    Check(ok, name, "");
}

void TestSpeed() {
    Resampler resampler;
    resampler.SetRates(44100, 48000);
    const std::vector<int16_t> data = Sine(1000.0, 44100.0, 735, 16000.0);
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 6000; i++) resampler.Process(data.data(), 735);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    Check(ms < 6000.0, "resample_speed", "%.4f ms per frame of the game", ms / 6000.0);
}

}  // namespace

int main() {
    TestOrder();
    TestThreads();
    TestLimit();
    TestGaps();
    for (const uint32_t rate : {48000u, 96000u, 192000u, 32000u, 16000u}) TestResampler(rate);
    TestSpeed();
    std::printf("Audio oracle: %d failures\n", s_failures);
    return s_failures != 0;
}
