// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.CheckCircle
import androidx.compose.material.icons.rounded.Language
import androidx.compose.material.icons.rounded.Link
import androidx.compose.material.icons.rounded.SystemUpdateAlt
import androidx.compose.material.icons.rounded.Tune
import androidx.compose.runtime.Composable
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.lifecycle.viewmodel.compose.viewModel
import com.sbro.emucorer.R
import com.sbro.emucorer.data.PatchDatabaseDownloader
import com.sbro.emucorer.data.PatchDatabaseInstallStage

internal fun LazyListScope.patchesTab(state: SettingsUiState, viewModel: SettingsViewModel, actions: SettingsActions) {
    settingsPart("patches") { PatchesSection(state, viewModel, actions) }
}

@Composable
private fun PatchesSection(state: SettingsUiState, viewModel: SettingsViewModel, actions: SettingsActions) {
    SettingsSection(title = stringResource(R.string.settings_widescreen_patches)) {
        ToggleItem(
            icon = Icons.Rounded.Tune,
            title = stringResource(R.string.settings_widescreen_patches),
            subtitle = stringResource(R.string.settings_widescreen_patches_desc),
            checked = state.enableWidescreenPatches,
            onCheckedChange = viewModel::setEnableWidescreenPatches,
            helpText = stringResource(R.string.settings_help_widescreen_patches),
            onResetToDefault = {
                viewModel.setEnableWidescreenPatches(SettingsDefaults.enableWidescreenPatches)
            }
        )
        SettingsItem(
            icon = if (state.installedPatchCount > 0) {
                Icons.Rounded.CheckCircle
            } else {
                Icons.Rounded.SystemUpdateAlt
            },
            label = stringResource(R.string.settings_patches_download),
            value = when {
                state.isPatchDatabaseBusy &&
                    state.patchDatabaseProgress?.stage == PatchDatabaseInstallStage.DOWNLOADING ->
                    stringResource(R.string.texture_download_status_downloading)
                state.isPatchDatabaseBusy ->
                    stringResource(R.string.settings_shader_pack_working)
                state.installedPatchCount > 0 ->
                    stringResource(
                        R.string.settings_patches_installed_value,
                        state.installedPatchCount
                    )
                !state.patchDatabaseUseOfficial &&
                    state.patchDatabaseCustomUrl.isNullOrBlank() ->
                    stringResource(R.string.settings_patches_source_missing)
                else -> stringResource(R.string.settings_patches_download_desc)
            },
            onClick = viewModel::downloadPatchDatabase,
            enabled = !state.isPatchDatabaseBusy &&
                (state.patchDatabaseUseOfficial ||
                    !state.patchDatabaseCustomUrl.isNullOrBlank()),
            progressVisible = state.isPatchDatabaseBusy,
            progress = state.patchDatabaseProgress?.fraction
        )
        ToggleItem(
            icon = Icons.Rounded.Language,
            title = stringResource(R.string.settings_patches_source_official),
            subtitle = stringResource(R.string.settings_patches_source_official_desc),
            checked = state.patchDatabaseUseOfficial,
            onCheckedChange = viewModel::setPatchDatabaseUseOfficial,
            helpText = stringResource(R.string.settings_help_patches_source_official),
            onResetToDefault = { viewModel.setPatchDatabaseUseOfficial(true) }
        )
        SettingsItem(
            icon = Icons.Rounded.Link,
            label = stringResource(R.string.settings_patches_custom_url),
            value = state.patchDatabaseCustomUrl?.takeIf { it.isNotBlank() }
                ?: stringResource(R.string.settings_not_set),
            onClick = actions.editPatchUrl
        )
        AboutNote(
            title = stringResource(R.string.settings_patches_attribution_title),
            body = stringResource(R.string.settings_patches_attribution),
            linkLabel = stringResource(R.string.settings_patches_source_link),
            linkUrl = PatchDatabaseDownloader.OFFICIAL_SOURCE_PAGE_URL,
            // Inside the option card: line up with the 16dp option rows around it.
            horizontalPadding = 16.dp
        )
    }
}
