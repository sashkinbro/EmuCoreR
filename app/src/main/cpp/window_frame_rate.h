// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

struct ANativeWindow;

namespace emucorer {

// Tells the system at which rate frames come, so that it can pick a refresh rate that is a multiple of it: 59.8 frames
// judder all the time on 90 or 144 Hz. Only a change without a black screen is asked for. 0 takes the request back.
void SetWindowFrameRate(ANativeWindow* window, float frame_rate);

}  // namespace emucorer
