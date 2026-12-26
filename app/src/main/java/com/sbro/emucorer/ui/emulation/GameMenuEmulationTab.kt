// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import androidx.compose.runtime.Composable
import androidx.compose.ui.draw.scale
import androidx.compose.ui.res.stringResource
import com.sbro.emucorer.R
import com.sbro.emucorer.core.AudioDefaults
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.AppPreferences.Companion.FPS_OVERLAY_MODE_DETAILED
import com.sbro.emucorer.data.AppPreferences.Companion.FPS_OVERLAY_MODE_SIMPLE
import com.sbro.emucorer.data.GameMenuSectionId
import com.sbro.emucorer.data.GameMenuTabId
import com.sbro.emucorer.data.SettingsSnapshot
import com.sbro.emucorer.ui.common.fpsOverlayMetricOptions

@Composable
internal fun EmulationTab(state: EmulationUiState, settings: EmulationSettings, defaults: SettingsSnapshot) =
    GameMenuSections(GameMenuTabId.EMULATION, state) { section ->
        when (section) {
            GameMenuSectionId.EMULATION_PERFORMANCE -> Performance(state, settings, defaults)
            GameMenuSectionId.EMULATION_AUDIO -> Audio(state, settings, defaults)
            else -> Unit
        }
    }

@Composable
private fun Performance(state: EmulationUiState, settings: EmulationSettings, defaults: SettingsSnapshot) {
    SidebarSectionTitle(stringResource(R.string.settings_emulation_tab))

    SettingsToggle(
        title = stringResource(R.string.emulation_performance_stats),
        checked = state.showFps,
        onCheckedChange = { settings.toggleFps() },
        helpText = stringResource(R.string.settings_help_show_fps),
        onResetToDefault = {
            if (state.showFps != defaults.showFps) {
                settings.toggleFps()
            }
        }
    )

    SettingsToggle(
        title = stringResource(R.string.settings_frame_limit),
        helpText = stringResource(R.string.help_app_frame_limit),
        checked = state.frameLimitEnabled,
        onCheckedChange = { settings.toggleFrameLimit() },
        onResetToDefault = {
            if (state.frameLimitEnabled != defaults.frameLimitEnabled) {
                settings.toggleFrameLimit()
            }
        }
    )

    LiveSelectionRow(
        title = stringResource(R.string.settings_target_fps),
        options = listOf(
            LiveSelectionOption(0, stringResource(R.string.settings_aspect_ratio_auto)),
            LiveSelectionOption(25, "25 Hz"),
            LiveSelectionOption(30, "30 Hz"),
            LiveSelectionOption(50, "50 Hz"),
            LiveSelectionOption(60, "60 Hz")
        ),
        currentValue = state.targetFps,
        onValueChange = settings::setTargetFps,
        helpText = stringResource(R.string.settings_target_fps_desc),
        onResetToDefault = { settings.setTargetFps(defaults.targetFps) }
    )

    LiveSelectionRow(
        title = stringResource(R.string.settings_frame_skip),
        options = listOf(
            LiveSelectionOption(0, stringResource(R.string.settings_disabled_short)),
            LiveSelectionOption(1, "1"),
            LiveSelectionOption(2, "2"),
            LiveSelectionOption(3, "3"),
            LiveSelectionOption(4, "4")
        ),
        currentValue = state.frameSkip,
        onValueChange = settings::setFrameSkip,
        helpText = stringResource(R.string.settings_frame_skip_desc),
        onResetToDefault = { settings.setFrameSkip(defaults.frameSkip) }
    )

    LiveSelectionRow(
        title = stringResource(R.string.settings_fps_overlay_mode),
        options = listOf(
            LiveSelectionOption(FPS_OVERLAY_MODE_SIMPLE, stringResource(R.string.settings_fps_overlay_mode_simple)),
            LiveSelectionOption(FPS_OVERLAY_MODE_DETAILED, stringResource(R.string.settings_fps_overlay_mode_detailed))
        ),
        currentValue = state.fpsOverlayMode,
        onValueChange = settings::setFpsOverlayMode,
        helpText = stringResource(R.string.settings_help_fps_overlay_mode),
        onResetToDefault = { settings.setFpsOverlayMode(defaults.fpsOverlayMode) }
    )

    LiveSelectionRow(
        title = stringResource(R.string.settings_fps_overlay_position),
        options = fpsOverlayCornerLiveOptions(),
        currentValue = state.fpsOverlayCorner,
        onValueChange = settings::setFpsOverlayCorner,
        allowWrap = false,
        horizontalScrolling = true,
        helpText = stringResource(R.string.settings_help_fps_overlay_position),
        onResetToDefault = { settings.setFpsOverlayCorner(defaults.fpsOverlayCorner) }
    )

    LiveSliderRow(
        title = stringResource(R.string.settings_fps_overlay_scale),
        valueLabelResId = R.string.settings_fps_overlay_scale_value,
        valueLabelForValue = { scale -> "$scale%" },
        value = state.fpsOverlayScale.toFloat(),
        range = AppPreferences.MIN_FPS_OVERLAY_SCALE.toFloat()..AppPreferences.MAX_FPS_OVERLAY_SCALE.toFloat(),
        steps = 24,
        onValueChange = settings::setFpsOverlayScale,
        helpText = stringResource(R.string.settings_help_fps_overlay_scale),
        onResetToDefault = { settings.setFpsOverlayScale(defaults.fpsOverlayScale) }
    )

    if (state.fpsOverlayMode == FPS_OVERLAY_MODE_DETAILED) {
        LiveBitmaskChoiceRow(
            title = stringResource(R.string.settings_fps_overlay_metrics),
            options = fpsOverlayMetricOptions(),
            selectedMask = state.fpsOverlayMetrics,
            onToggle = { metric -> settings.setFpsOverlayMetrics(state.fpsOverlayMetrics xor metric) },
            helpText = stringResource(R.string.settings_help_fps_overlay_metrics),
            onResetToDefault = { settings.setFpsOverlayMetrics(defaults.fpsOverlayMetrics) }
        )
    }
}

@Composable
private fun Audio(state: EmulationUiState, settings: EmulationSettings, defaults: SettingsSnapshot) {
    SidebarSectionTitle(stringResource(R.string.settings_core_audio))

    SettingsToggle(
        title = stringResource(R.string.settings_audio_mute),
        helpText = stringResource(R.string.settings_help_audio_mute),
        checked = state.audioMuted,
        onCheckedChange = settings::setAudioMuted,
        onResetToDefault = { settings.setAudioMuted(defaults.audioMuted) }
    )

    LiveSliderRow(
        title = stringResource(R.string.settings_audio_volume),
        helpText = stringResource(R.string.settings_help_audio_volume),
        valueLabelForValue = { "$it%" },
        value = state.audioVolume.toFloat(),
        range = AudioDefaults.VOLUME_MIN.toFloat()..AudioDefaults.VOLUME_MAX.toFloat(),
        steps = 0,
        onValueChange = settings::setAudioVolume,
        onResetToDefault = { settings.setAudioVolume(defaults.audioVolume) }
    )
}

@Composable
private fun fpsOverlayCornerLiveOptions(): List<LiveSelectionOption> = listOf(
    LiveSelectionOption(AppPreferences.FPS_OVERLAY_CORNER_TOP_LEFT, stringResource(R.string.settings_fps_overlay_corner_top_left)),
    LiveSelectionOption(AppPreferences.FPS_OVERLAY_CORNER_TOP_RIGHT, stringResource(R.string.settings_fps_overlay_corner_top_right)),
    LiveSelectionOption(AppPreferences.FPS_OVERLAY_CORNER_BOTTOM_LEFT, stringResource(R.string.settings_fps_overlay_corner_bottom_left)),
    LiveSelectionOption(AppPreferences.FPS_OVERLAY_CORNER_BOTTOM_RIGHT, stringResource(R.string.settings_fps_overlay_corner_bottom_right))
)
