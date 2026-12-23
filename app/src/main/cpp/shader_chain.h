// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstdint>
#include <string>

namespace emucorer::shader_chain {

// Stores the preset requested by the Kotlin layer. Backends compare the
// generation to know when to rebuild their librashader filter chain.
void SetPreset(std::string path, bool enabled);
// The next frame doesn't follow from the ones before it, as after a loaded state. A chain drops what it kept of them.
void ResetHistory();
bool IsEnabled();
std::string PresetPath();
uint64_t Generation();
uint64_t HistoryGeneration();

}  // namespace emucorer::shader_chain
