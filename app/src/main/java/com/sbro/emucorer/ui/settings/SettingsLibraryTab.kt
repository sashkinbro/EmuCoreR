// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.CloudSync
import androidx.compose.material.icons.rounded.DeleteOutline
import androidx.compose.material.icons.rounded.FolderCopy
import androidx.compose.material.icons.rounded.FolderOpen
import androidx.compose.material.icons.rounded.Link
import androidx.compose.material.icons.rounded.Memory
import androidx.compose.material.icons.rounded.Restore
import androidx.compose.material.icons.rounded.Save
import androidx.compose.material.icons.rounded.SaveAs
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.lifecycle.viewmodel.compose.viewModel
import com.sbro.emucorer.R
import com.sbro.emucorer.ui.memorycards.MemoryCardIcon
import com.sbro.emucorer.core.DocumentPathResolver
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.MemoryCardRepository

internal fun LazyListScope.libraryTab(state: SettingsUiState, viewModel: SettingsViewModel, actions: SettingsActions) {
    settingsPart("library-paths") { PathsSection(state, viewModel, actions) }
    settingsPart("library-cards") { MemoryCardsSection(actions) }
    settingsPart("library-covers") { CoversSection(state, viewModel, actions) }
    settingsPart("library-backup") { BackupSection(actions) }
}

@Composable
private fun PathsSection(state: SettingsUiState, viewModel: SettingsViewModel, actions: SettingsActions) {
    val context = LocalContext.current
    val notSetLabel = stringResource(R.string.settings_not_set)
    val biosDisplayName = remember(state.biosPath, context, notSetLabel) {
        state.biosPath?.let { DocumentPathResolver.getFallbackDisplayName(it) }
            ?: notSetLabel
    }
    val gameDisplayName = if (state.gamePaths.isEmpty()) {
        notSetLabel
    } else {
        stringResource(R.string.settings_game_folders_count, state.gamePaths.size)
    }
    val emulatorDataDisplayName = when {
        state.emulatorDataPath.isNullOrBlank() -> stringResource(
            R.string.emulator_data_location_internal
        )
        state.sdCardDataPath != null && state.emulatorDataPath == state.sdCardDataPath -> {
            stringResource(R.string.emulator_data_location_sd_card)
        }
        else -> DocumentPathResolver.getFallbackDisplayName(state.emulatorDataPath)
    }
    SettingsSection(title = stringResource(R.string.settings_paths)) {
        SettingsItem(
            icon = Icons.Rounded.Memory,
            label = stringResource(R.string.settings_bios_path),
            value = biosDisplayName,
            onClick = actions.chooseBios,
            helpText = stringResource(R.string.settings_help_bios_path)
        )
        SettingsItem(
            icon = Icons.Rounded.FolderOpen,
            label = stringResource(R.string.settings_game_path),
            value = gameDisplayName,
            onClick = actions.addGameFolder,
            helpText = stringResource(R.string.settings_help_game_path)
        )
        state.gamePaths.forEach { path ->
            SettingsItem(
                icon = Icons.Rounded.DeleteOutline,
                label = DocumentPathResolver.getFallbackDisplayName(path),
                value = stringResource(R.string.game_folders_remove),
                onClick = { viewModel.removeGamePath(path) }
            )
        }
        SettingsItem(
            icon = Icons.Rounded.SaveAs,
            label = stringResource(R.string.emulator_data_location_title),
            value = emulatorDataDisplayName,
            onClick = actions.chooseDataLocation,
            helpText = stringResource(R.string.emulator_data_location_description)
        )
        SettingsItem(
            icon = Icons.Rounded.FolderCopy,
            label = stringResource(R.string.files_title),
            value = stringResource(R.string.files_desc),
            onClick = { actions.openFiles?.invoke() },
            helpText = stringResource(R.string.files_help)
        )
    }
}

@Composable
private fun MemoryCardsSection(actions: SettingsActions) {
    val context = LocalContext.current
    val repository = remember(context) {
        MemoryCardRepository(context, AppPreferences(context))
    }
    // Kept while the section is scrolled away, or its numbers would jump each time it comes back.
    var memoryCardCount by rememberSaveable { mutableIntStateOf(0) }
    var slot1Name by rememberSaveable { mutableStateOf<String?>(null) }
    var slot2Name by rememberSaveable { mutableStateOf<String?>(null) }
    LaunchedEffect(repository) {
        val assignments = repository.ensureDefaultCardsAssigned()
        val cards = repository.listCards()
        memoryCardCount = cards.size
        slot1Name = assignments.slot1
        slot2Name = assignments.slot2
    }
    SettingsSection(title = stringResource(R.string.settings_memory_cards_tab)) {
        SettingsItem(
            icon = MemoryCardIcon,
            label = stringResource(R.string.settings_memory_cards_open),
            value = stringResource(R.string.settings_memory_cards_open_desc),
            onClick = { actions.openMemoryCards?.invoke() }
        )
        SettingsInlineNote(
            text = stringResource(
                R.string.settings_memory_cards_summary,
                memoryCardCount,
                slot1Name ?: stringResource(R.string.memory_card_slot_empty),
                slot2Name ?: stringResource(R.string.memory_card_slot_empty)
            )
        )
    }
}

@Composable
private fun CoversSection(state: SettingsUiState, viewModel: SettingsViewModel, actions: SettingsActions) {
    val builtInCoverSourceLabel = stringResource(R.string.settings_cover_download_url_builtin)
    val coverDownloadDisabledLabel = stringResource(R.string.settings_cover_download_url_disabled)
    val customCoverSourceLabel = stringResource(R.string.settings_cover_download_url_custom)
    val coverUrlDisplay = if (!state.coverDownloadBaseUrl.isNullOrBlank()) {
        customCoverSourceLabel
    } else if (state.coverArtStyle == AppPreferences.COVER_ART_STYLE_DISABLED) {
        coverDownloadDisabledLabel
    } else {
        builtInCoverSourceLabel
    }
    SettingsSection(title = stringResource(R.string.settings_covers_tab)) {
        ChoiceSection(
            title = stringResource(R.string.settings_cover_art_style),
            options = listOf(
                AppPreferences.COVER_ART_STYLE_DISABLED to stringResource(R.string.settings_cover_art_style_off),
                AppPreferences.COVER_ART_STYLE_DEFAULT to stringResource(R.string.settings_cover_art_style_flat),
                AppPreferences.COVER_ART_STYLE_3D to stringResource(R.string.settings_cover_art_style_3d)
            ),
            selectedValue = state.coverArtStyle,
            onSelect = viewModel::setCoverArtStyle,
            helpText = stringResource(R.string.settings_help_cover_art_style),
              onResetToDefault = { viewModel.setCoverArtStyle(AppPreferences.COVER_ART_STYLE_DEFAULT) }
        )
        SettingsItem(
            icon = Icons.Rounded.Link,
            label = stringResource(R.string.settings_cover_download_url),
            value = coverUrlDisplay,
            onClick = actions.editCoverUrl,
            helpText = stringResource(R.string.settings_help_cover_download_url)
        )
        SettingsItem(
            icon = Icons.Rounded.DeleteOutline,
            label = stringResource(R.string.settings_clear_cover_cache),
            value = stringResource(R.string.settings_clear_cover_cache_desc),
            onClick = actions.clearCovers
        )
        SettingsItem(
            icon = Icons.Rounded.Restore,
            label = stringResource(R.string.settings_reset_custom_covers),
            value = stringResource(R.string.settings_reset_custom_covers_desc),
            onClick = actions.resetCovers
        )
    }
}

@Composable
private fun BackupSection(actions: SettingsActions) {
    SettingsSection(title = stringResource(R.string.settings_backup_section_title)) {
        SettingsItem(
            icon = Icons.Rounded.Save,
            label = stringResource(R.string.settings_backup_export_title),
            value = stringResource(R.string.settings_backup_export_desc),
            onClick = actions.exportBackup
        )
        SettingsItem(
            icon = Icons.Rounded.FolderOpen,
            label = stringResource(R.string.settings_backup_restore_title),
            value = stringResource(R.string.settings_backup_restore_desc),
            onClick = actions.importBackup
        )
        SettingsItem(
            icon = Icons.Rounded.CloudSync,
            label = stringResource(R.string.drive_title),
            value = stringResource(R.string.drive_private),
            onClick = actions.openCloudBackup
        )
    }
}
