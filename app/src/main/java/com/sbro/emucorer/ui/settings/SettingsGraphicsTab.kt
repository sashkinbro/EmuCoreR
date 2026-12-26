// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.AutoFixHigh
import androidx.compose.material.icons.rounded.FolderOpen
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.res.stringResource
import androidx.lifecycle.viewmodel.compose.viewModel
import com.sbro.emucorer.R
import com.sbro.emucorer.core.EcrCoreOptions
import com.sbro.emucorer.core.EmulatorBridge
import com.sbro.emucorer.core.NativeApp
import com.sbro.emucorer.core.RendererDefaults
import com.sbro.emucorer.core.buildUpscaleOptions
import com.sbro.emucorer.core.upscaleKeyToMultiplier
import com.sbro.emucorer.core.upscaleMultiplierKey
import com.sbro.emucorer.data.DisplayCrop

internal fun LazyListScope.graphicsTab(state: SettingsUiState, viewModel: SettingsViewModel, actions: SettingsActions) {
    settingsPart("graphics") { GraphicsSection(state, viewModel, actions) }
}

@Composable
private fun GraphicsSection(state: SettingsUiState, viewModel: SettingsViewModel, actions: SettingsActions) {
    SettingsSection(title = stringResource(R.string.settings_graphics_tab)) {
        ChoiceSection(
            title = stringResource(R.string.settings_renderer),
            options = listOf(
                12 to stringResource(R.string.settings_renderer_opengl),
                14 to stringResource(R.string.settings_renderer_vulkan),
                13 to stringResource(R.string.settings_renderer_software)
            ),
            selectedValue = RendererDefaults.normalizeAndroidRenderer(state.renderer),
            onSelect = viewModel::setRenderer,
            helpText = stringResource(R.string.settings_help_renderer),
            onResetToDefault = { viewModel.setRenderer(SettingsDefaults.renderer) }
        )
        ChoiceSection(
            title = stringResource(R.string.settings_aspect_ratio),
            options = listOf(
                1 to stringResource(R.string.settings_aspect_ratio_auto),
                2 to stringResource(R.string.settings_aspect_ratio_43),
                3 to stringResource(R.string.settings_aspect_ratio_169),
                4 to stringResource(R.string.settings_aspect_ratio_107),
                0 to stringResource(R.string.emulation_aspect_stretch)
            ),
            selectedValue = state.aspectRatio,
            onSelect = viewModel::setAspectRatio,
            helpText = stringResource(R.string.settings_help_aspect_ratio),
            onResetToDefault = { viewModel.setAspectRatio(SettingsDefaults.aspectRatio) }
        )
        // Internal resolution is the app-level "Image Quality"
        // setting. Exposing the raw core option here (1x, 2x, ...)
        // duplicated the setting under a different name than the
        // in-game menu / game manager, and persisted a global
        // core-option override that shadowed per-game values.
        val maxUpscale = EmulatorBridge.getMaxUpscaleMultiplier(state.renderer)
        ChoiceSection(
            title = stringResource(R.string.settings_upscale),
            helpText = stringResource(R.string.help_app_upscale),
            options = buildUpscaleOptions(
                stringResource(R.string.settings_upscale_native),
                maxUpscale
            ),
            selectedValue = upscaleMultiplierKey(state.upscaleMultiplier.coerceAtMost(maxUpscale.toFloat())),
            onSelect = { key ->
                viewModel.setUpscaleMultiplier(upscaleKeyToMultiplier(key))
            },
            onResetToDefault = {
                viewModel.setUpscaleMultiplier(SettingsDefaults.upscaleMultiplier)
            }
        )
        // Edge trims for the emulated picture, applied by the
        // presenter before aspect-ratio scaling. A preset sets
        // all four edges at once.
        ChoiceSection(
            title = stringResource(R.string.settings_display_crop),
            options = DisplayCrop.EdgePresets.map { pixels ->
                pixels to if (pixels == 0) {
                    stringResource(R.string.ecr_choice_off)
                } else {
                    pixels.toString()
                }
            },
            selectedValue = state.displayCrop.uniformPixels ?: -1,
            onSelect = { viewModel.setDisplayCrop(DisplayCrop.uniform(it)) },
            helpText = stringResource(R.string.settings_display_crop_desc),
            onResetToDefault = { viewModel.setDisplayCrop(SettingsDefaults.displayCrop) }
        )
        var coreGraphicsVersion by remember { mutableIntStateOf(0) }
        CoreOptionSettingsRows(
            options = remember {
                listOfNotNull(
                    EcrCoreOptions.option("ecr_Display_CropMode")
                )
            },
            version = coreGraphicsVersion,
            onValueChange = { key, value ->
                NativeApp.setCoreOption(key, value)
                coreGraphicsVersion++
            }
        )
        ToggleItem(
            icon = Icons.Rounded.AutoFixHigh,
            title = stringResource(R.string.settings_retroarch_shaders),
            subtitle = stringResource(R.string.settings_retroarch_shaders_desc),
            checked = state.shaderChainEnabled,
            onCheckedChange = viewModel::setShaderChainEnabled,
            helpText = stringResource(R.string.settings_help_retroarch_shaders),
            onResetToDefault = { viewModel.setShaderChainEnabled(false) }
        )
        ShaderPresetSelector(
            title = stringResource(R.string.settings_shader_preset),
            presets = state.shaderPresets,
            selectedPath = state.shaderChainPreset,
            onSelect = viewModel::setShaderChainPreset,
            onRemove = viewModel::removeShaderPresets,
            helpText = stringResource(R.string.settings_help_shader_preset)
        )
        ShaderPackDownloadItem(
            installed = state.isShaderPackInstalled,
            busy = state.isShaderPackBusy,
            progress = state.shaderPackProgress,
            onClick = viewModel::downloadOfficialShaderPack
        )
        SettingsItem(
            icon = Icons.Rounded.FolderOpen,
            label = stringResource(R.string.settings_shader_pack_import),
            value = stringResource(R.string.settings_shader_pack_import_desc),
            onClick = actions.pickShaderPack
        )
        CoreOptionSettingsRows(
            options = remember { EcrCoreOptions.graphicsOptions() },
            version = coreGraphicsVersion,
            onValueChange = { key, value ->
                NativeApp.setCoreOption(key, value)
                coreGraphicsVersion++
            }
        )
    }
}
