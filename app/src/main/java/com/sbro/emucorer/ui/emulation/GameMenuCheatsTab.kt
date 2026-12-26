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
import com.sbro.emucorer.data.SettingsSnapshot

@Composable
internal fun CheatsTab(
    state: EmulationUiState,
    cheats: EmulationCheats,
    settings: EmulationSettings,
    defaults: SettingsSnapshot
) {
    val installed by cheats.installed.collectAsState()
    val packs by cheats.packs.collectAsState()
    LaunchedEffect(cheats) {
        cheats.refresh()
        cheats.loadPacks()
    }
    GameMenuSections(GameMenuTabId.CHEATS, state) { section ->
        if (section == GameMenuSectionId.EMULATION_CHEATS) {
            SidebarSectionTitle(stringResource(R.string.emulation_cheats_title))
            SettingsToggle(
                title = stringResource(R.string.settings_enable_cheats),
                checked = state.enableCheats,
                onCheckedChange = settings::setCheatsEnabled,
                helpText = stringResource(R.string.settings_help_cheats),
                onResetToDefault = { settings.setCheatsEnabled(defaults.enableCheats) }
            )
            EmulationCheatPacksSection(
                state = packs,
                hasInstalledCheats = installed.blocks.isNotEmpty(),
                onLoad = cheats::loadPacks,
                onInstallPack = cheats::installPack,
                onImportText = cheats::importFile
            )
            EmulationCheatsSection(
                blocks = installed.blocks,
                onCheatToggle = { id, enabled -> cheats.setEnabled(listOf(id), enabled) },
                onGroupToggle = cheats::setEnabled,
                onSetAllEnabled = cheats::setAllEnabled
            )
        }
    }
}
