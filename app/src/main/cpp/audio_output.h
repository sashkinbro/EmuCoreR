// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>

namespace emucorer::audio {

// Queues samples of the core for the output stream. The core never calls it on two threads at once.
void Submit(const int16_t* data, size_t frames);

}  // namespace emucorer::audio
