// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.ui.res.stringResource
import com.sbro.emucorer.R
import com.sbro.emucorer.data.GameMenuSectionId
import com.sbro.emucorer.data.GameMenuTabId

@Composable
internal fun ShadersTab(state: EmulationUiState, shaders: EmulationShaders) {
    val browser by shaders.state.collectAsState()
    // The app-wide shader may have been changed since the tab was last open.
    LaunchedEffect(shaders) { shaders.refresh() }
    GameMenuSections(GameMenuTabId.SHADERS, state) { section ->
        if (section == GameMenuSectionId.SHADERS_LIBRARY) {
            SidebarSectionTitle(stringResource(R.string.emulation_shaders_tab))
            EmulationShadersSection(
                state = browser,
                onDownloadPack = shaders::downloadOfficialPack,
                onImportPack = shaders::importPack,
                onSelectPreset = shaders::select,
                onUseGlobal = shaders::useGlobal,
                onSetEnabled = shaders::setEnabled
            )
        }
    }
}
