// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.FastForward
import androidx.compose.material.icons.rounded.FlashOn
import androidx.compose.material.icons.rounded.FormatSize
import androidx.compose.material.icons.rounded.Memory
import androidx.compose.material.icons.rounded.Speed
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.res.stringResource
import androidx.lifecycle.viewmodel.compose.viewModel
import com.sbro.emucorer.R
import com.sbro.emucorer.core.EcrCoreOptions
import com.sbro.emucorer.core.NativeApp
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.AppPreferences.Companion.FPS_OVERLAY_MODE_DETAILED
import com.sbro.emucorer.data.AppPreferences.Companion.FPS_OVERLAY_MODE_SIMPLE
import com.sbro.emucorer.ui.common.fpsOverlayMetricOptions
import kotlin.math.roundToInt

internal fun LazyListScope.emulationTab(state: SettingsUiState, viewModel: SettingsViewModel) {
    settingsPart("emulation-performance") { PerformanceSection(state, viewModel) }
    settingsPart("emulation-cpu") { CoreCpuSection(state, viewModel) }
}

@Composable
private fun PerformanceSection(state: SettingsUiState, viewModel: SettingsViewModel) {
    SettingsSection(title = stringResource(R.string.emulation_performance_stats)) {
        ToggleItem(
            icon = Icons.Rounded.Speed,
            title = stringResource(R.string.settings_show_fps),
            subtitle = stringResource(R.string.settings_show_fps_desc),
            checked = state.showFps,
            onCheckedChange = viewModel::setShowFps,
            helpText = stringResource(R.string.settings_help_show_fps),
            onResetToDefault = { viewModel.setShowFps(SettingsDefaults.showFps) }
        )
        ToggleItem(
            icon = Icons.Rounded.FastForward,
            title = stringResource(R.string.settings_frame_limit),
            helpText = stringResource(R.string.help_app_frame_limit),
            subtitle = stringResource(R.string.settings_frame_limit_desc),
            checked = state.frameLimitEnabled,
            onCheckedChange = viewModel::setFrameLimitEnabled,
            onResetToDefault = { viewModel.setFrameLimitEnabled(SettingsDefaults.frameLimitEnabled) }
        )
        ChoiceSection(
            title = stringResource(R.string.settings_target_fps),
            options = listOf(
                0 to stringResource(R.string.settings_aspect_ratio_auto),
                25 to "25 Hz",
                30 to "30 Hz",
                50 to "50 Hz",
                60 to "60 Hz"
            ),
            selectedValue = state.targetFps,
            onSelect = viewModel::setTargetFps,
            helpText = stringResource(R.string.settings_target_fps_desc),
            onResetToDefault = { viewModel.setTargetFps(SettingsDefaults.targetFps) }
        )
        ChoiceSection(
            title = stringResource(R.string.settings_frame_skip),
            options = listOf(
                0 to stringResource(R.string.settings_disabled_short),
                1 to "1",
                2 to "2",
                3 to "3",
                4 to "4"
            ),
            selectedValue = state.frameSkip,
            onSelect = viewModel::setFrameSkip,
            helpText = stringResource(R.string.settings_frame_skip_desc),
            onResetToDefault = { viewModel.setFrameSkip(SettingsDefaults.frameSkip) }
        )
        ChoiceSection(
            title = stringResource(R.string.settings_fps_overlay_mode),
            options = listOf(
                FPS_OVERLAY_MODE_SIMPLE to stringResource(R.string.settings_fps_overlay_mode_simple),
                FPS_OVERLAY_MODE_DETAILED to stringResource(R.string.settings_fps_overlay_mode_detailed)
            ),
            selectedValue = state.fpsOverlayMode,
            onSelect = viewModel::setFpsOverlayMode,
            helpText = stringResource(R.string.settings_help_fps_overlay_mode),
            onResetToDefault = { viewModel.setFpsOverlayMode(SettingsDefaults.fpsOverlayMode) }
        )
        ChoiceSection(
            title = stringResource(R.string.settings_fps_overlay_position),
            options = fpsOverlayCornerOptions(),
            selectedValue = state.fpsOverlayCorner,
            onSelect = viewModel::setFpsOverlayCorner,
            helpText = stringResource(R.string.settings_help_fps_overlay_position),
            onResetToDefault = { viewModel.setFpsOverlayCorner(SettingsDefaults.fpsOverlayCorner) }
        )
        SliderItem(
            icon = Icons.Rounded.FormatSize,
            title = stringResource(R.string.settings_fps_overlay_scale),
            subtitle = stringResource(R.string.settings_fps_overlay_scale_value, state.fpsOverlayScale),
            value = state.fpsOverlayScale.toFloat(),
            range = AppPreferences.MIN_FPS_OVERLAY_SCALE.toFloat()..AppPreferences.MAX_FPS_OVERLAY_SCALE.toFloat(),
            steps = 24,
            onValueChange = { viewModel.setFpsOverlayScale(it.roundToInt()) },
            valueLabel = { "${it.roundToInt()}%" },
            helpText = stringResource(R.string.settings_help_fps_overlay_scale),
            onResetToDefault = { viewModel.setFpsOverlayScale(SettingsDefaults.fpsOverlayScale) }
        )
        if (state.fpsOverlayMode == FPS_OVERLAY_MODE_DETAILED) {
            BitmaskChoiceSection(
                title = stringResource(R.string.settings_fps_overlay_metrics),
                options = fpsOverlayMetricOptions(),
                selectedMask = state.fpsOverlayMetrics,
                onToggle = { metric ->
                    viewModel.setFpsOverlayMetrics(state.fpsOverlayMetrics xor metric)
                },
                helpText = stringResource(R.string.settings_help_fps_overlay_metrics),
                onResetToDefault = { viewModel.setFpsOverlayMetrics(SettingsDefaults.fpsOverlayMetrics) }
            )
        }
    }
}

@Composable
private fun CoreCpuSection(state: SettingsUiState, viewModel: SettingsViewModel) {
    SettingsSection(title = stringResource(R.string.settings_core_cpu)) {
        ToggleItem(
            icon = Icons.Rounded.Memory,
            title = stringResource(R.string.settings_enable_icache_emulation),
            helpText = stringResource(R.string.help_app_icache),
            subtitle = stringResource(R.string.settings_enable_icache_emulation_desc),
            checked = state.enableIcacheEmulation,
            onCheckedChange = viewModel::setEnableIcacheEmulation,
            onResetToDefault = { viewModel.setEnableIcacheEmulation(SettingsDefaults.enableIcacheEmulation) }
        )
        ToggleItem(
            icon = Icons.Rounded.FlashOn,
            title = stringResource(R.string.settings_fast_boot),
            subtitle = stringResource(R.string.settings_fast_boot_desc),
            checked = state.enableFastBoot,
            onCheckedChange = viewModel::setEnableFastBoot,
            helpText = stringResource(R.string.settings_help_fast_boot),
            onResetToDefault = { viewModel.setEnableFastBoot(SettingsDefaults.enableFastBoot) }
        )
        var coreEmulationVersion by remember { mutableIntStateOf(0) }
        CoreOptionSettingsRows(
            options = remember { EcrCoreOptions.emulationOptions() },
            version = coreEmulationVersion,
            onValueChange = { key, value ->
                NativeApp.setCoreOption(key, value)
                coreEmulationVersion++
            }
        )
    }
}

@Composable
private fun fpsOverlayCornerOptions(): List<Pair<Int, String>> = listOf(
    AppPreferences.FPS_OVERLAY_CORNER_TOP_LEFT to stringResource(R.string.settings_fps_overlay_corner_top_left),
    AppPreferences.FPS_OVERLAY_CORNER_TOP_RIGHT to stringResource(R.string.settings_fps_overlay_corner_top_right),
    AppPreferences.FPS_OVERLAY_CORNER_BOTTOM_LEFT to stringResource(R.string.settings_fps_overlay_corner_bottom_left),
    AppPreferences.FPS_OVERLAY_CORNER_BOTTOM_RIGHT to stringResource(R.string.settings_fps_overlay_corner_bottom_right)
)
