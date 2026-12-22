// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Scales a frame of the software renderer into the buffer of a window. Knows nothing of Android, so that the oracle
// can check it (core/ecr/oracles/software_frame_oracle.cpp).
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace emucorer::software_frame {

enum class PixelFormat { kXrgb1555, kRgb565, kXrgb8888 };

struct Source {
    const uint8_t* pixels;
    size_t pitch;  // bytes
    unsigned width;
    unsigned height;
    PixelFormat format;
};

struct Target {
    uint32_t* pixels;  // bytes R, G, B, A
    int stride;        // pixels
    int width;
    int height;
    // Where the frame goes. The rest becomes black.
    int frame_x;
    int frame_y;
    int frame_width;
    int frame_height;
};

/// The nearest pixel, as the frame has few and large ones. Many rows of the target show the same row of the frame, so
/// a row is only scaled once and then copied.
class Scaler {
public:
    /// [effect]: 1 is a CRT, 2 an aperture grille, and anything else nothing.
    void Draw(const Source& source, const Target& target, int effect) {
        if (effect != 1 && effect != 2) effect = 0;
        const int phases = effect == 0 ? 1 : 3;
        UpdateColumns(source.width, target, phases);
        if (effect != 0) UpdateTints(effect);
        m_colors.resize(static_cast<size_t>(source.width) * phases);
        for (auto& row : m_rows) {
            row.pixels.resize(static_cast<size_t>(target.frame_width));
            row.source_y = -1;
        }

        const int frame_right = target.frame_x + target.frame_width;
        for (int y = 0; y < target.height; ++y) {
            uint32_t* out = target.pixels + static_cast<size_t>(y) * target.stride;
            const int frame_y = y - target.frame_y;
            if (frame_y < 0 || frame_y >= target.frame_height) {
                std::fill_n(out, target.width, kBlack);
                continue;
            }
            const bool bright = effect == 1 ? (y & 1) == 0 : (effect == 0 || y % 3 == 0);
            const int64_t source_y = static_cast<int64_t>(frame_y) * source.height / target.frame_height;
            Row& row = m_rows[bright ? 1 : 0];
            if (row.source_y != source_y) {
                row.source_y = source_y;
                ReadRow(source, source_y);
                if (effect != 0) ApplyEffect(source.width, bright);
                for (int x = 0; x < target.frame_width; ++x) row.pixels[x] = m_colors[m_columns[x]];
            }
            std::fill_n(out, target.frame_x, kBlack);
            std::memcpy(out + target.frame_x, row.pixels.data(), row.pixels.size() * sizeof(uint32_t));
            std::fill_n(out + frame_right, target.width - frame_right, kBlack);
        }
    }

private:
    static constexpr uint32_t kBlack = 0xFF000000u;

    struct Row {
        int64_t source_y = -1;
        std::vector<uint32_t> pixels;
    };

    /// For each column of the target, the index into [m_colors].
    void UpdateColumns(unsigned source_width, const Target& target, int phases) {
        if (m_source_width == source_width && m_frame_width == target.frame_width && m_frame_x == target.frame_x &&
            m_phases == phases) {
            return;
        }
        m_source_width = source_width;
        m_frame_width = target.frame_width;
        m_frame_x = target.frame_x;
        m_phases = phases;
        m_columns.resize(static_cast<size_t>(target.frame_width));
        for (int x = 0; x < target.frame_width; ++x) {
            const auto source_x = static_cast<uint32_t>(static_cast<int64_t>(x) * source_width / target.frame_width);
            const auto phase = static_cast<uint32_t>((target.frame_x + x) % phases);
            m_columns[x] = phase * source_width + source_x;
        }
    }

    void ReadRow(const Source& source, int64_t y) {
        const uint8_t* row = source.pixels + static_cast<size_t>(y) * source.pitch;
        uint32_t* out = m_colors.data();
        switch (source.format) {
            case PixelFormat::kXrgb8888:
                for (unsigned x = 0; x < source.width; ++x) {
                    uint32_t pixel;
                    std::memcpy(&pixel, row + x * sizeof(pixel), sizeof(pixel));
                    out[x] = kBlack | ((pixel & 0xFFu) << 16) | (pixel & 0xFF00u) | ((pixel >> 16) & 0xFFu);
                }
                break;
            case PixelFormat::kRgb565:
                for (unsigned x = 0; x < source.width; ++x) {
                    uint16_t half;
                    std::memcpy(&half, row + x * sizeof(half), sizeof(half));
                    const uint32_t pixel = half;
                    out[x] = kBlack | ((pixel & 0x1Fu) << 19) | ((pixel & 0x7E0u) << 5) | ((pixel >> 8) & 0xF8u);
                }
                break;
            case PixelFormat::kXrgb1555:
                for (unsigned x = 0; x < source.width; ++x) {
                    uint16_t half;
                    std::memcpy(&half, row + x * sizeof(half), sizeof(half));
                    const uint32_t pixel = half;
                    out[x] = kBlack | ((pixel & 0x1Fu) << 19) | ((pixel & 0x3E0u) << 6) | ((pixel >> 7) & 0xF8u);
                }
                break;
        }
    }

    /// What the effect makes of each value of a channel, in the color of the phosphor and in another.
    void UpdateTints(int effect) {
        if (m_effect == effect) return;
        m_effect = effect;
        for (int bright = 0; bright < 2; ++bright) {
            const float level = bright != 0 ? 1.0f : (effect == 1 ? 0.80f : 0.62f);
            for (int same = 0; same < 2; ++same) {
                const float tint = same != 0 ? 1.15f : (effect == 1 ? 0.88f : 0.45f);
                for (int value = 0; value < 256; ++value) {
                    const auto input = static_cast<float>(value);
                    const float scaled = effect == 1 ? input * level * tint : input * (level * tint);
                    m_tints[bright][same][value] =
                        scaled >= 255.0f ? uint8_t{255} : static_cast<uint8_t>(scaled + 0.5f);
                }
            }
        }
    }

    /// The effects tint a column by its position modulo 3, so [m_colors] gets the row three times.
    void ApplyEffect(unsigned width, bool bright) {
        const auto& [other, same] = m_tints[bright ? 1 : 0];
        uint32_t* first = m_colors.data();
        for (unsigned x = 0; x < width; ++x) {
            const uint32_t color = first[x];
            const uint32_t r = color & 0xFFu, g = (color >> 8) & 0xFFu, b = (color >> 16) & 0xFFu;
            const uint32_t plain = kBlack | (uint32_t{other[b]} << 16) | (uint32_t{other[g]} << 8) | other[r];
            first[x] = (plain & 0xFFFFFF00u) | same[r];
            first[width + x] = (plain & 0xFFFF00FFu) | (uint32_t{same[g]} << 8);
            first[width * 2 + x] = (plain & 0xFF00FFFFu) | (uint32_t{same[b]} << 16);
        }
    }

    unsigned m_source_width = 0;
    int m_frame_width = 0;
    int m_frame_x = 0;
    int m_phases = 0;
    int m_effect = 0;
    uint8_t m_tints[2][2][256];  // by row, by whether the phosphor has this color
    std::vector<uint32_t> m_columns;
    std::vector<uint32_t> m_colors;
    Row m_rows[2];
};

}  // namespace emucorer::software_frame
