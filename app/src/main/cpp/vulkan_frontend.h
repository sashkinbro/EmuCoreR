// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <android/native_window.h>
#include <cstdint>

#ifndef VK_USE_PLATFORM_ANDROID_KHR
#define VK_USE_PLATFORM_ANDROID_KHR
#endif

#include "ecr_api.h"
#include "ecr_vulkan.h"

namespace emucorer::vulkan {

// The largest width and height of an image, 0 if Vulkan doesn't work. Any thread may ask, whether a game runs or not.
uint32_t GetMaxImageSize();

bool Prepare(ANativeWindow* window, uint32_t window_generation);

bool AcceptHardwareRender(ecr_hw_render_callback* callback);
bool AcceptNegotiationInterface(const ecr_hw_render_context_negotiation_interface* negotiation);
bool FillHardwareRenderInterface(ecr_hw_render_interface** out_interface);

bool IsRequested();
bool IsActive();

void NotifyContextDestroy();

// The driver gave up the device. The next EnsureContext() makes a new one, and the core goes on with it.
void MarkDeviceLost();
// Whether the device was lost so often in a short time that another one won't help. Holds until Destroy().
bool IsGivenUp();
void SetShaderEffect(int effect);
void SetDisplayCrop(int left, int top, int right, int bottom);

// Takes the texture that the core displays for the next Present(), if it can be shown without a frame made from it.
bool TakeDisplayTexture(const emucorer_display_texture& texture);

bool EnsureContext(ANativeWindow* window, uint32_t window_generation);
bool Present(uint32_t source_width, uint32_t source_height, double display_aspect, bool stretch,
             double frames_per_second);

void Destroy();

}  // namespace emucorer::vulkan
