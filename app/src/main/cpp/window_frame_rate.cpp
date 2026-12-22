// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
#include "window_frame_rate.h"

#include <dlfcn.h>

#include <cstdint>

namespace emucorer {

void SetWindowFrameRate(ANativeWindow* window, float frame_rate) {
    // API 30, and the app runs on 26. It never asks for a change that shows: that takes another function of API 31.
    using SetFrameRate = int32_t (*)(ANativeWindow*, float, int8_t);
    static const auto set_frame_rate =
        reinterpret_cast<SetFrameRate>(dlsym(RTLD_DEFAULT, "ANativeWindow_setFrameRate"));
    constexpr int8_t kDefault = 0;      // ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT
    constexpr int8_t kFixedSource = 1;  // ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_FIXED_SOURCE
    if (set_frame_rate != nullptr && window != nullptr)
        set_frame_rate(window, frame_rate, frame_rate > 0.0f ? kFixedSource : kDefault);
}

}  // namespace emucorer
