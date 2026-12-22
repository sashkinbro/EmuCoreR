// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Checks how the app scales the frames of the software renderer (app/src/main/cpp/software_frame.h) against a plain
// version that computes every pixel on its own. Needs no core and no game.
#include <chrono>
#include <cstdio>
#include <random>

#include "../../../app/src/main/cpp/software_frame.h"

using namespace emucorer::software_frame;

namespace {

int s_failures = 0;

uint32_t ReferencePixel(const Source& source, const Target& target, int effect, int x, int y) {
    const int frame_x = x - target.frame_x;
    const int frame_y = y - target.frame_y;
    if (frame_x < 0 || frame_y < 0 || frame_x >= target.frame_width || frame_y >= target.frame_height)
        return 0xFF000000u;
    const auto source_x = static_cast<size_t>(static_cast<int64_t>(frame_x) * source.width / target.frame_width);
    const auto source_y = static_cast<size_t>(static_cast<int64_t>(frame_y) * source.height / target.frame_height);
    const uint8_t* row = source.pixels + source_y * source.pitch;
    uint32_t r, g, b;
    if (source.format == PixelFormat::kXrgb8888) {
        b = row[source_x * 4 + 0];
        g = row[source_x * 4 + 1];
        r = row[source_x * 4 + 2];
    } else {
        const uint32_t pixel = row[source_x * 2] | (row[source_x * 2 + 1] << 8);
        const bool is_565 = source.format == PixelFormat::kRgb565;
        r = ((pixel >> (is_565 ? 11 : 10)) & 31u) * 8u;
        g = is_565 ? ((pixel >> 5) & 63u) * 4u : ((pixel >> 5) & 31u) * 8u;
        b = (pixel & 31u) * 8u;
    }
    if (effect == 1 || effect == 2) {
        float channels[3] = {static_cast<float>(r), static_cast<float>(g), static_cast<float>(b)};
        const float line = effect == 1 ? ((y & 1) == 0 ? 1.0f : 0.80f) : (y % 3 == 0 ? 1.0f : 0.62f);
        for (int i = 0; i < 3; ++i) {
            const float tint = x % 3 == i ? 1.15f : (effect == 1 ? 0.88f : 0.45f);
            if (effect == 1) {
                channels[i] *= line;
                channels[i] *= tint;
            } else {
                channels[i] *= line * tint;
            }
            channels[i] = channels[i] >= 255.0f ? 255.0f : channels[i] + 0.5f;
        }
        r = static_cast<uint32_t>(channels[0]);
        g = static_cast<uint32_t>(channels[1]);
        b = static_cast<uint32_t>(channels[2]);
    }
    return 0xFF000000u | (b << 16) | (g << 8) | r;
}

struct Case {
    const char* name;
    unsigned width, height;
    size_t extra_pitch;
    int target_width, target_height, extra_stride;
    int frame_x, frame_y, frame_width, frame_height;
};

constexpr Case kCases[] = {
    {"phone_landscape", 320, 240, 1408, 2772, 1272, 28, 538, 0, 1696, 1272},
    {"phone_shifted", 320, 240, 0, 2772, 1272, 28, 539, 0, 1696, 1272},
    {"phone_portrait", 368, 240, 0, 1272, 2772, 8, 0, 909, 1272, 954},
    {"handheld", 256, 224, 0, 960, 720, 0, 0, 0, 960, 720},
    {"interlaced_hi_res", 640, 480, 768, 1920, 1080, 0, 240, 0, 1440, 1080},
    {"smaller_than_frame", 640, 480, 0, 301, 207, 3, 12, 3, 277, 201},
    {"one_pixel", 1, 1, 4, 7, 5, 1, 2, 1, 3, 3},
    {"odd_offset", 319, 239, 2, 1003, 751, 5, 1, 2, 1000, 747},
};

constexpr const char* kFormats[] = {"xrgb1555", "rgb565", "xrgb8888"};

void Check(bool ok, const char* name, const char* format, int effect) {
    std::printf("%s %-20s %-9s effect=%d\n", ok ? "PASS" : "FAIL", name, format, effect);
    if (!ok) s_failures++;
}

// One scaler for all cases, in an order that changes one thing at a time, so that nothing old may be reused.
void TestAgainstReference() {
    std::mt19937 random(20261222);
    Scaler scaler;
    for (const int effect : {0, 1, 2, 3, 1, 0}) {
        for (const Case& c : kCases) {
            for (int format = 0; format < 3; ++format) {
                const size_t pitch = c.width * (format == 2 ? 4u : 2u) + c.extra_pitch;
                std::vector<uint8_t> pixels(pitch * c.height);
                for (uint8_t& value : pixels) value = static_cast<uint8_t>(random());
                const Source source{pixels.data(), pitch, c.width, c.height, static_cast<PixelFormat>(format)};
                const int stride = c.target_width + c.extra_stride;
                constexpr uint32_t kUntouched = 0x12345678u;
                std::vector<uint32_t> out(static_cast<size_t>(stride) * c.target_height, kUntouched);
                const Target target{out.data(), stride, c.target_width, c.target_height,
                                    c.frame_x, c.frame_y, c.frame_width, c.frame_height};
                scaler.Draw(source, target, effect);
                bool ok = true;
                for (int y = 0; ok && y < c.target_height; ++y) {
                    for (int x = 0; x < stride; ++x) {
                        const uint32_t expected =
                            x < c.target_width ? ReferencePixel(source, target, effect, x, y) : kUntouched;
                        const uint32_t actual = out[static_cast<size_t>(y) * stride + x];
                        if (actual == expected) continue;
                        std::printf("     first difference at %d,%d: %08X, expected %08X\n", x, y, actual, expected);
                        ok = false;
                        break;
                    }
                }
                Check(ok, c.name, kFormats[format], effect);
            }
        }
    }
}

void MeasureSpeed() {
    const Case& c = kCases[0];
    std::vector<uint8_t> pixels((c.width * 2 + c.extra_pitch) * c.height, 0x35);
    const Source source{pixels.data(), c.width * 2 + c.extra_pitch, c.width, c.height, PixelFormat::kRgb565};
    std::vector<uint32_t> out(static_cast<size_t>(c.target_width + c.extra_stride) * c.target_height);
    const Target target{out.data(), c.target_width + c.extra_stride, c.target_width, c.target_height,
                        c.frame_x, c.frame_y, c.frame_width, c.frame_height};
    Scaler scaler;
    for (int effect = 0; effect <= 2; ++effect) {
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < 100; ++i) scaler.Draw(source, target, effect);
        const std::chrono::duration<double, std::milli> time = std::chrono::steady_clock::now() - start;
        std::printf("     %dx%d effect=%d: %.3f ms per frame\n", c.target_width, c.target_height, effect,
                    time.count() / 100);
    }
}

}  // namespace

int main() {
    TestAgainstReference();
    MeasureSpeed();
    std::printf("software_frame_oracle: %d failures\n", s_failures);
    return s_failures == 0 ? 0 : 1;
}
