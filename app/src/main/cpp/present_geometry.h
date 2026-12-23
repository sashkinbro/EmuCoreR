// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later

// Which part of an image goes where on the screen. Needs no Vulkan, so that present_geometry_oracle.cpp can check it.

#pragma once

#include <algorithm>
#include <cstdint>

#include "libretro.h"

namespace emucorer::vulkan {

struct PresentRect {
    int x;
    int y;
    int width;
    int height;
};

// Source pixels that the user takes off each side.
struct CropRect {
    int left;
    int top;
    int right;
    int bottom;
};

inline bool IsCropActive(const CropRect& crop) {
    return crop.left > 0 || crop.top > 0 || crop.right > 0 || crop.bottom > 0;
}

// Keeps at least one pixel in each direction so blits never get an empty rect.
inline CropRect ClampCrop(CropRect crop, uint32_t width, uint32_t height) {
    if (crop.left < 0) crop.left = 0;
    if (crop.top < 0) crop.top = 0;
    if (crop.right < 0) crop.right = 0;
    if (crop.bottom < 0) crop.bottom = 0;
    if (width > 0) {
        if (crop.left >= static_cast<int>(width)) crop.left = static_cast<int>(width) - 1;
        if (crop.right > static_cast<int>(width) - 1 - crop.left) {
            crop.right = static_cast<int>(width) - 1 - crop.left;
        }
    }
    if (height > 0) {
        if (crop.top >= static_cast<int>(height)) crop.top = static_cast<int>(height) - 1;
        if (crop.bottom > static_cast<int>(height) - 1 - crop.top) {
            crop.bottom = static_cast<int>(height) - 1 - crop.top;
        }
    }
    return crop;
}

struct RectF {
    float x;
    float y;
    float width;
    float height;
};

// What a pass of the presenter draws: a part of the image, in texture coordinates, to a place in the window.
struct PresentPart {
    RectF source;
    RectF target;
};

// The part of the frame that is left of the crop, drawn to dst.
inline PresentPart FramePart(uint32_t frame_width, uint32_t frame_height, const PresentRect& dst, const CropRect& crop) {
    const float width = static_cast<float>(frame_width);
    const float height = static_cast<float>(frame_height);
    const float shown_width = static_cast<float>(static_cast<int>(frame_width) - crop.left - crop.right);
    const float shown_height = static_cast<float>(static_cast<int>(frame_height) - crop.top - crop.bottom);
    return {{static_cast<float>(crop.left) / width, static_cast<float>(crop.top) / height, shown_width / width,
             shown_height / height},
            {static_cast<float>(dst.x), static_cast<float>(dst.y), static_cast<float>(dst.width),
             static_cast<float>(dst.height)}};
}

// The same picture from the texture that the frame would have been made from.
inline PresentPart DisplayTexturePart(const emucorer_display_texture& texture, const PresentRect& dst, const CropRect& crop) {
    const int left = std::max(texture.left, crop.left);
    const int top = std::max(texture.top, crop.top);
    const int right = std::min(texture.left + texture.width, static_cast<int>(texture.frame_width) - crop.right);
    const int bottom = std::min(texture.top + texture.height, static_cast<int>(texture.frame_height) - crop.bottom);
    if (left >= right || top >= bottom) return {};  // only the black around the picture is left

    const float x_scale = static_cast<float>(dst.width) /
                          static_cast<float>(static_cast<int>(texture.frame_width) - crop.left - crop.right);
    const float y_scale = static_cast<float>(dst.height) /
                          static_cast<float>(static_cast<int>(texture.frame_height) - crop.top - crop.bottom);
    const float texels_x = static_cast<float>(texture.view_width) / static_cast<float>(texture.width);
    const float texels_y = static_cast<float>(texture.view_height) / static_cast<float>(texture.height);
    const float texture_width = static_cast<float>(texture.texture_width);
    const float texture_height = static_cast<float>(texture.texture_height);
    return {{(static_cast<float>(texture.view_x) + static_cast<float>(left - texture.left) * texels_x) / texture_width,
             (static_cast<float>(texture.view_y) + static_cast<float>(top - texture.top) * texels_y) / texture_height,
             static_cast<float>(right - left) * texels_x / texture_width,
             static_cast<float>(bottom - top) * texels_y / texture_height},
            {static_cast<float>(dst.x) + static_cast<float>(left - crop.left) * x_scale,
             static_cast<float>(dst.y) + static_cast<float>(top - crop.top) * y_scale,
             static_cast<float>(right - left) * x_scale, static_cast<float>(bottom - top) * y_scale}};
}

}  // namespace emucorer::vulkan
