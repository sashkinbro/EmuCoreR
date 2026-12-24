// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Implemented by the core (libecr_host_interface.cpp). Hardware frames are drawn and presented on a thread of the core.
// Between a pause and its resume that thread doesn't exist, and the graphics context is the caller's. Only for the
// thread that runs the core.
extern "C" void EmuCoreRPauseRenderer();
extern "C" void EmuCoreRResumeRenderer();
// Returns once the frames sent so far are drawn and presented.
extern "C" void EmuCoreRSyncRenderer();

namespace emucorer {

class RendererPause {
public:
    RendererPause() { EmuCoreRPauseRenderer(); }
    ~RendererPause() { EmuCoreRResumeRenderer(); }
    RendererPause(const RendererPause&) = delete;
    RendererPause& operator=(const RendererPause&) = delete;
};

}  // namespace emucorer
