// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Fullscreen
import androidx.compose.runtime.Composable
import androidx.compose.ui.res.stringResource
import com.sbro.emucorer.R
import com.sbro.emucorer.core.EcrCoreOptions
import com.sbro.emucorer.core.EmulatorBridge
import com.sbro.emucorer.core.buildUpscaleOptions
import com.sbro.emucorer.core.upscaleKeyToMultiplier
import com.sbro.emucorer.core.upscaleMultiplierValue
import com.sbro.emucorer.data.DisplayCrop
import com.sbro.emucorer.data.GameMenuSectionId
import com.sbro.emucorer.data.GameMenuTabId
import com.sbro.emucorer.data.SettingsSnapshot

@Composable
internal fun GraphicsTab(
    state: EmulationUiState,
    settings: EmulationSettings,
    defaults: SettingsSnapshot,
    secondDisplaySession: SecondaryDisplaySession
) {
    rememberSecondaryDisplay()?.let { SecondaryDisplaySettingsRows(it, session = secondDisplaySession) }
    GameMenuSections(GameMenuTabId.GRAPHICS, state) { section ->
        if (section == GameMenuSectionId.GRAPHICS_DISPLAY) Display(state, settings, defaults)
    }
}

@Composable
private fun Display(state: EmulationUiState, settings: EmulationSettings, defaults: SettingsSnapshot) {
    SidebarSectionTitle(stringResource(R.string.settings_graphics_tab))

    LiveSelectionRow(
        title = stringResource(R.string.settings_renderer),
        options = listOf(
            LiveSelectionOption(12, stringResource(R.string.settings_renderer_opengl)),
            LiveSelectionOption(14, stringResource(R.string.settings_renderer_vulkan)),
            LiveSelectionOption(13, stringResource(R.string.settings_renderer_software))
        ),
        currentValue = state.renderer,
        onValueChange = settings::setRenderer,
        allowWrap = false,
        helpText = stringResource(R.string.settings_help_renderer),
        onResetToDefault = { settings.setRenderer(defaults.renderer) }
    )

    // Internal resolution belongs to the app-level per-game
    // upscale setting (state.upscale). Binding this row to
    // the raw core option (ecr_GPU_ResolutionScale)
    // persisted changes to the global core-option store, so
    // they leaked into every game and never appeared in the
    // game manager.
    val maxUpscale = EmulatorBridge.getMaxUpscaleMultiplier(state.renderer)
    LiveSelectionRow(
        title = stringResource(R.string.settings_upscale),
        helpText = stringResource(R.string.help_app_upscale),
        options = buildUpscaleOptions(
            stringResource(R.string.settings_upscale_native),
            maxUpscale
        ).map { (value, label) -> LiveSelectionOption(value, label) },
        // The software renderer has only one, whatever the others are set to.
        currentValue = upscaleMultiplierValue(state.upscale.coerceAtMost(maxUpscale.toFloat())),
        onValueChange = { settings.setUpscale(upscaleKeyToMultiplier(it)) },
        allowWrap = false,
        horizontalScrolling = true,
        onResetToDefault = { settings.setUpscale(defaults.upscaleMultiplier) }
    )

    LiveSelectionRow(
        title = stringResource(R.string.settings_aspect_ratio).replace(":", ""),
        options = listOf(
            LiveSelectionOption(1, stringResource(R.string.emulation_aspect_auto)),
            LiveSelectionOption(2, "4:3"),
            LiveSelectionOption(3, "16:9"),
            LiveSelectionOption(4, stringResource(R.string.settings_aspect_ratio_107)),
            LiveSelectionOption(
                value = 0,
                icon = Icons.Rounded.Fullscreen,
                contentDescription = stringResource(R.string.emulation_aspect_stretch)
            )
        ),
        currentValue = state.aspectRatio,
        onValueChange = settings::setAspectRatio,
        allowWrap = false,
        helpText = stringResource(R.string.settings_help_aspect_ratio),
        onResetToDefault = { settings.setAspectRatio(defaults.aspectRatio) }
    )

    LiveSelectionRow(
        title = stringResource(R.string.settings_display_crop),
        options = DisplayCrop.EdgePresets.map { pixels ->
            LiveSelectionOption(
                value = pixels,
                label = if (pixels == 0) {
                    stringResource(R.string.ecr_choice_off)
                } else {
                    pixels.toString()
                }
            )
        },
        currentValue = state.displayCrop.uniformPixels ?: -1,
        onValueChange = { settings.setDisplayCrop(DisplayCrop.uniform(it)) },
        allowWrap = false,
        horizontalScrolling = true,
        helpText = stringResource(R.string.settings_display_crop_desc),
        onResetToDefault = { settings.setDisplayCrop(defaults.displayCrop) }
    )

    CoreOptionRows(
        options = EcrCoreOptions.gameMenuGraphicsOptions(),
        gameValues = state.perGameCoreOptions,
        onValueChange = settings::setCoreOption
    )

    SettingsToggle(
        title = stringResource(R.string.settings_widescreen_patches),
        checked = state.widescreenPatches,
        onCheckedChange = settings::setWidescreenPatches,
        helpText = stringResource(R.string.settings_help_widescreen_patches),
        onResetToDefault = {
            settings.setWidescreenPatches(defaults.enableWidescreenPatches)
        }
    )
}
