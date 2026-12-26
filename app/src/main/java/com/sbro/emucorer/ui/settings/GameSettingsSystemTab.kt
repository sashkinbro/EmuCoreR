// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.runtime.Composable
import androidx.compose.ui.res.stringResource
import com.sbro.emucorer.R
import com.sbro.emucorer.core.EcrCoreOptions
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.PerGameInterfaceSettings
import com.sbro.emucorer.data.PerGameSettings
import com.sbro.emucorer.ui.common.fpsOverlayMetricOptions
import kotlin.math.roundToInt

internal fun LazyListScope.gameSystemTab(
    draft: PerGameSettings,
    defaultProfile: PerGameSettings,
    onDraftChange: (PerGameSettings) -> Unit
) {
    item(key = "runtime") { RuntimeSection(draft, defaultProfile, onDraftChange) }
    item(key = "performance") { StatisticsSection(draft, defaultProfile, onDraftChange) }
    item(key = "cpu") { CpuSection(draft, defaultProfile, onDraftChange) }
}

@Composable
private fun RuntimeSection(
    draft: PerGameSettings,
    defaultProfile: PerGameSettings,
    onDraftChange: (PerGameSettings) -> Unit
) {
    EditorSection(title = stringResource(R.string.game_settings_manager_section_runtime)) {
        ToggleRow(
            title = stringResource(R.string.settings_show_fps),
            checked = draft.showFps,
            onCheckedChange = { onDraftChange(draft.copy(showFps = it)) },
            helpText = stringResource(R.string.settings_help_show_fps),
            onResetToDefault = { onDraftChange(draft.copy(showFps = defaultProfile.showFps)) }
        )
        SelectionRow(
            title = stringResource(R.string.settings_target_fps),
            options = listOf(
                0 to stringResource(R.string.settings_aspect_ratio_auto),
                25 to "25 Hz",
                30 to "30 Hz",
                50 to "50 Hz",
                60 to "60 Hz"
            ),
            selectedValue = draft.targetFps,
            onSelected = { onDraftChange(draft.copy(targetFps = it)) },
            helpText = stringResource(R.string.settings_target_fps_desc),
            onResetToDefault = {
                onDraftChange(draft.copy(targetFps = defaultProfile.targetFps))
            }
        )
        ToggleRow(
            title = stringResource(R.string.settings_fast_boot),
            checked = draft.enableFastBoot,
            onCheckedChange = { onDraftChange(draft.copy(enableFastBoot = it)) },
            helpText = stringResource(R.string.settings_help_fast_boot),
            onResetToDefault = {
                onDraftChange(draft.copy(enableFastBoot = defaultProfile.enableFastBoot))
            }
        )
        ToggleRow(
            title = stringResource(R.string.emulation_auto_save_on_exit),
            checked = draft.autoSaveOnExit,
            onCheckedChange = { onDraftChange(draft.copy(autoSaveOnExit = it)) },
            helpText = stringResource(R.string.emulation_auto_save_on_exit_desc),
            onResetToDefault = {
                onDraftChange(draft.copy(autoSaveOnExit = defaultProfile.autoSaveOnExit))
            }
        )
        ToggleRow(
            title = stringResource(R.string.emulation_auto_load_on_start),
            checked = draft.autoLoadOnStart,
            onCheckedChange = { onDraftChange(draft.copy(autoLoadOnStart = it)) },
            helpText = stringResource(R.string.emulation_auto_load_on_start_desc),
            onResetToDefault = {
                onDraftChange(draft.copy(autoLoadOnStart = defaultProfile.autoLoadOnStart))
            }
        )
        ToggleRow(
            title = stringResource(R.string.settings_widescreen_patches),
            checked = draft.enableWidescreenPatches,
            onCheckedChange = { onDraftChange(draft.copy(enableWidescreenPatches = it)) },
            helpText = stringResource(R.string.settings_help_widescreen_patches),
            onResetToDefault = {
                onDraftChange(
                    draft.copy(enableWidescreenPatches = defaultProfile.enableWidescreenPatches)
                )
            }
        )
        SessionRows(draft, defaultProfile, onDraftChange)
    }
}

@Composable
private fun StatisticsSection(
    draft: PerGameSettings,
    defaultProfile: PerGameSettings,
    onDraftChange: (PerGameSettings) -> Unit
) {
    EditorSection(title = stringResource(R.string.emulation_performance_stats)) {
        StatusOverlayRows(draft, defaultProfile, onDraftChange)
    }
}

@Composable
private fun CpuSection(
    draft: PerGameSettings,
    defaultProfile: PerGameSettings,
    onDraftChange: (PerGameSettings) -> Unit
) {
    EditorSection(title = stringResource(R.string.settings_core_cpu)) {
        ToggleRow(
            title = stringResource(R.string.settings_enable_icache_emulation),
            helpText = stringResource(R.string.help_app_icache),
            checked = draft.enableIcacheEmulation,
            onCheckedChange = { onDraftChange(draft.copy(enableIcacheEmulation = it)) },
            onResetToDefault = { onDraftChange(draft.copy(enableIcacheEmulation = defaultProfile.enableIcacheEmulation)) }
        )
        CoreOptionManagerRows(
            options = EcrCoreOptions.emulationOptions(),
            draft = draft,
            onDraftChange = onDraftChange
        )
    }
}

@Composable
private fun SessionRows(
    draft: PerGameSettings,
    defaultProfile: PerGameSettings,
    onDraftChange: (PerGameSettings) -> Unit
) {
    val base = defaultProfile.interfaceSettings ?: PerGameInterfaceSettings()
    val current = draft.interfaceSettings ?: base
    fun update(settings: PerGameInterfaceSettings) =
        onDraftChange(draft.copy(interfaceSettings = settings.sanitized()))
    ToggleRow(
        title = stringResource(R.string.settings_keep_screen_on),
        checked = current.keepScreenOn,
        onCheckedChange = { update(current.copy(keepScreenOn = it)) },
        helpText = stringResource(R.string.settings_help_keep_screen_on),
        onResetToDefault = { update(current.copy(keepScreenOn = base.keepScreenOn)) }
    )
    ToggleRow(
        title = stringResource(R.string.emulation_auto_save_title),
        checked = current.autoSaveEnabled,
        onCheckedChange = { update(current.copy(autoSaveEnabled = it)) },
        helpText = stringResource(R.string.emulation_help_auto_save),
        onResetToDefault = { update(current.copy(autoSaveEnabled = base.autoSaveEnabled)) }
    )
    if (current.autoSaveEnabled) {
        val minutesSuffix = stringResource(R.string.emulation_auto_save_interval_suffix)
        SliderRow(
            title = stringResource(R.string.emulation_auto_save_interval_label),
            value = current.autoSaveIntervalMinutes.toFloat(),
            valueLabel = "${current.autoSaveIntervalMinutes} $minutesSuffix",
            range = PerGameInterfaceSettings.AUTO_SAVE_INTERVAL_MIN.toFloat()..PerGameInterfaceSettings.AUTO_SAVE_INTERVAL_MAX.toFloat(),
            steps = PerGameInterfaceSettings.AUTO_SAVE_INTERVAL_MAX - PerGameInterfaceSettings.AUTO_SAVE_INTERVAL_MIN - 1,
            onValueChange = { update(current.copy(autoSaveIntervalMinutes = it.roundToInt())) },
            valueLabelForValue = { "${it.roundToInt()} $minutesSuffix" },
            helpText = stringResource(R.string.emulation_help_auto_save_interval),
            onResetToDefault = { update(current.copy(autoSaveIntervalMinutes = base.autoSaveIntervalMinutes)) }
        )
    }
}

@Composable
private fun StatusOverlayRows(
    draft: PerGameSettings,
    defaultProfile: PerGameSettings,
    onDraftChange: (PerGameSettings) -> Unit
) {
    val base = defaultProfile.interfaceSettings ?: PerGameInterfaceSettings()
    val current = draft.interfaceSettings ?: base
    fun update(settings: PerGameInterfaceSettings) =
        onDraftChange(draft.copy(interfaceSettings = settings.sanitized()))
    SelectionRow(
        title = stringResource(R.string.settings_fps_overlay_position),
        helpText = stringResource(R.string.settings_help_fps_overlay_position),
        options = listOf(
            AppPreferences.FPS_OVERLAY_CORNER_TOP_LEFT to stringResource(R.string.settings_fps_overlay_corner_top_left),
            AppPreferences.FPS_OVERLAY_CORNER_TOP_RIGHT to stringResource(R.string.settings_fps_overlay_corner_top_right),
            AppPreferences.FPS_OVERLAY_CORNER_BOTTOM_LEFT to stringResource(R.string.settings_fps_overlay_corner_bottom_left),
            AppPreferences.FPS_OVERLAY_CORNER_BOTTOM_RIGHT to stringResource(R.string.settings_fps_overlay_corner_bottom_right)
        ),
        selectedValue = current.fpsOverlayCorner,
        onSelected = { update(current.copy(fpsOverlayCorner = it)) },
        onResetToDefault = { update(current.copy(fpsOverlayCorner = base.fpsOverlayCorner)) }
    )
    SliderRow(
        title = stringResource(R.string.settings_fps_overlay_scale),
        value = current.fpsOverlayScale.toFloat(),
        valueLabel = "${current.fpsOverlayScale}%",
        range = AppPreferences.MIN_FPS_OVERLAY_SCALE.toFloat()..AppPreferences.MAX_FPS_OVERLAY_SCALE.toFloat(),
        steps = AppPreferences.MAX_FPS_OVERLAY_SCALE - AppPreferences.MIN_FPS_OVERLAY_SCALE - 1,
        onValueChange = { update(current.copy(fpsOverlayScale = it.roundToInt())) },
        valueLabelForValue = { "${it.roundToInt()}%" },
        helpText = stringResource(R.string.settings_help_fps_overlay_scale),
        onResetToDefault = { update(current.copy(fpsOverlayScale = base.fpsOverlayScale)) }
    )
    BitmaskSelectionRow(
        title = stringResource(R.string.settings_fps_overlay_metrics),
        options = fpsOverlayMetricOptions(),
        selectedMask = current.fpsOverlayMetrics,
        onToggle = { metric -> update(current.copy(fpsOverlayMetrics = current.fpsOverlayMetrics xor metric)) },
        helpText = stringResource(R.string.settings_help_fps_overlay_metrics),
        onResetToDefault = { update(current.copy(fpsOverlayMetrics = base.fpsOverlayMetrics)) }
    )
}
