// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.common.helppreview

import com.sbro.emucorer.R

private val OFF_ON = R.string.help_preview_off to R.string.help_preview_on

/**
 * Help previews for app-level boot options. The PS1 core options (CPU, CD-ROM, timing) are registered in
 * Ps1Previews.kt; the shared drawers live in the EmulationPreviews*.kt files next to this one.
 */
internal val emulationPreviews: List<Pair<Int, CustomPreview>> = listOf(

    // Boot and loading.
    R.string.settings_help_fast_boot to fastBootPreview.labeled(OFF_ON)
)
