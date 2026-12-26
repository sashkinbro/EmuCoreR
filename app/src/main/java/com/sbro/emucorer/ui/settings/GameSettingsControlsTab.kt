// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Tune
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import com.sbro.emucorer.R
import com.sbro.emucorer.core.EcrCoreOptions
import com.sbro.emucorer.core.KeyboardMouseManager
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.PerGameInterfaceSettings
import com.sbro.emucorer.data.PerGameSettings
import com.sbro.emucorer.data.TouchControlPressEffect
import com.sbro.emucorer.data.TouchControlVisualStyle
import com.sbro.emucorer.ui.common.gyroModeOptions
import com.sbro.emucorer.ui.common.touchHapticsPresetOptions
import kotlin.math.roundToInt

internal fun LazyListScope.gameControlsTab(
    draft: PerGameSettings,
    defaultProfile: PerGameSettings,
    touch: Boolean,
    onOpenLayoutEditor: () -> Unit,
    onDraftChange: (PerGameSettings) -> Unit
) {
    if (touch) item(key = "layout-editor") {
        ManagerActionButton(
            modifier = Modifier.fillMaxWidth(),
            icon = Icons.Rounded.Tune,
            title = stringResource(R.string.game_settings_edit_controls),
            onClick = onOpenLayoutEditor
        )
    }
    if (touch) item(key = "layout-editor-note") {
        Text(
            text = stringResource(R.string.game_settings_edit_controls_desc),
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            modifier = Modifier.padding(horizontal = 4.dp)
        )
    }
    if (touch) item(key = "touch-looks") { TouchLooksSection(draft, onDraftChange) }
    item(key = "touch-overlay") { TouchOverlaySection(draft, defaultProfile, onDraftChange) }
    item(key = "sticks") { SticksSection(draft, defaultProfile, onDraftChange) }
    item(key = "remap") { PerGameInputRemapItem(gameKey = draft.gameKey) }
    if (touch) item(key = "feel") { PerGameControlFeelItem(gameKey = draft.gameKey) }
    item(key = "gamepad") {
        PerGameGamepadMappingSection(
            bindingsByPad = draft.gamepadBindingsByPad,
            onBindingsChange = { onDraftChange(draft.copy(gamepadBindingsByPad = it)) }
        )
    }
    item(key = "keyboard") {
        val globalSettings by KeyboardMouseManager.globalSettings.collectAsState()
        PerGameKeyboardMouseSettingsSection(
            override = draft.keyboardMouse,
            globalSettings = globalSettings,
            onOverrideChange = { onDraftChange(draft.copy(keyboardMouse = it)) }
        )
    }
    item(key = "core-input") { PortsSection(draft, defaultProfile, onDraftChange) }
}

@Composable
private fun TouchLooksSection(
    draft: PerGameSettings,
    onDraftChange: (PerGameSettings) -> Unit
) {
    if (touchSettingsShown()) EditorSection(title = stringResource(R.string.settings_customization_touch_controls_section)) {
        SelectionRow(
            title = stringResource(R.string.settings_customization_touch_controls_style),
            options = listOf(
                -1 to stringResource(R.string.settings_use_global),
                TouchControlVisualStyle.CLASSIC.preferenceValue to stringResource(R.string.settings_customization_touch_style_classic),
                TouchControlVisualStyle.LEGACY.preferenceValue to stringResource(R.string.settings_customization_touch_style_glass),
                TouchControlVisualStyle.MODERN.preferenceValue to stringResource(R.string.settings_customization_touch_style_neon),
                TouchControlVisualStyle.ARCADE.preferenceValue to stringResource(R.string.settings_customization_touch_style_arcade),
                TouchControlVisualStyle.MINIMAL.preferenceValue to stringResource(R.string.settings_customization_touch_style_minimal)
            ),
            selectedValue = draft.touchControlVisualStyle?.preferenceValue ?: -1,
            onSelected = { value ->
                onDraftChange(
                    draft.copy(
                        touchControlVisualStyle = value.takeIf { it >= 0 }
                            ?.let { TouchControlVisualStyle.fromPreference(it) }
                    )
                )
            },
            helpText = stringResource(R.string.settings_customization_touch_controls_help),
            onResetToDefault = { onDraftChange(draft.copy(touchControlVisualStyle = null)) }
        )
        SelectionRow(
            title = stringResource(R.string.settings_customization_touch_press_effect),
            options = listOf(
                -1 to stringResource(R.string.settings_use_global),
                TouchControlPressEffect.GROW.preferenceValue to stringResource(R.string.settings_customization_touch_press_effect_grow),
                TouchControlPressEffect.SHRINK.preferenceValue to stringResource(R.string.settings_customization_touch_press_effect_shrink),
                TouchControlPressEffect.SPRING.preferenceValue to stringResource(R.string.settings_customization_touch_press_effect_spring),
                TouchControlPressEffect.GLOW.preferenceValue to stringResource(R.string.settings_customization_touch_press_effect_glow)
            ),
            selectedValue = draft.touchControlPressEffect?.preferenceValue ?: -1,
            onSelected = { value ->
                onDraftChange(
                    draft.copy(
                        touchControlPressEffect = value.takeIf { it >= 0 }
                            ?.let { TouchControlPressEffect.fromPreference(it) }
                    )
                )
            },
            helpText = stringResource(R.string.settings_customization_touch_press_effect_help),
            onResetToDefault = { onDraftChange(draft.copy(touchControlPressEffect = null)) }
        )
    }
}

@Composable
private fun TouchOverlaySection(
    draft: PerGameSettings,
    defaultProfile: PerGameSettings,
    onDraftChange: (PerGameSettings) -> Unit
) {
    EditorSection(title = stringResource(if (touchSettingsShown()) R.string.settings_touch_controls else R.string.settings_general_tab)) {
        TouchOverlayRows(draft, defaultProfile, onDraftChange)
    }
}

@Composable
private fun TouchOverlayRows(
    draft: PerGameSettings,
    defaultProfile: PerGameSettings,
    onDraftChange: (PerGameSettings) -> Unit
) {
    val base = defaultProfile.interfaceSettings ?: PerGameInterfaceSettings()
    val current = draft.interfaceSettings ?: base
    fun update(settings: PerGameInterfaceSettings) =
        onDraftChange(draft.copy(interfaceSettings = settings.sanitized()))
    val touch = touchSettingsShown()
    if (touch) ToggleRow(
        title = stringResource(R.string.emulation_show_controls),
        helpText = stringResource(R.string.help_app_show_controls),
        checked = current.overlayShow,
        onCheckedChange = { update(current.copy(overlayShow = it)) },
        onResetToDefault = { update(current.copy(overlayShow = base.overlayShow)) }
    )
    if (touch) ToggleRow(
        title = stringResource(R.string.settings_gamepad_hide_overlay),
        checked = current.hideOverlayOnGamepad,
        onCheckedChange = { update(current.copy(hideOverlayOnGamepad = it)) },
        helpText = stringResource(R.string.settings_help_hide_overlay_on_gamepad),
        onResetToDefault = { update(current.copy(hideOverlayOnGamepad = base.hideOverlayOnGamepad)) }
    )
    if (touch) SliderRow(
        title = stringResource(R.string.settings_overlay_scale),
        value = current.overlayScale.toFloat(),
        valueLabel = "${current.overlayScale}%",
        range = PerGameInterfaceSettings.OVERLAY_SCALE_MIN.toFloat()..PerGameInterfaceSettings.OVERLAY_SCALE_MAX.toFloat(),
        steps = PerGameInterfaceSettings.OVERLAY_SCALE_MAX - PerGameInterfaceSettings.OVERLAY_SCALE_MIN - 1,
        onValueChange = { update(current.copy(overlayScale = it.roundToInt())) },
        valueLabelForValue = { "${it.roundToInt()}%" },
        helpText = stringResource(R.string.settings_help_overlay_scale),
        onResetToDefault = { update(current.copy(overlayScale = base.overlayScale)) }
    )
    if (touch) SliderRow(
        title = stringResource(R.string.settings_overlay_opacity),
        value = current.overlayOpacity.toFloat(),
        valueLabel = "${current.overlayOpacity}%",
        range = AppPreferences.OVERLAY_OPACITY_MIN.toFloat()..AppPreferences.OVERLAY_OPACITY_MAX.toFloat(),
        steps = AppPreferences.OVERLAY_OPACITY_MAX - AppPreferences.OVERLAY_OPACITY_MIN - 1,
        onValueChange = { update(current.copy(overlayOpacity = it.roundToInt())) },
        valueLabelForValue = { "${it.roundToInt()}%" },
        helpText = stringResource(R.string.settings_help_overlay_opacity),
        onResetToDefault = { update(current.copy(overlayOpacity = base.overlayOpacity)) }
    )
    if (touch) SliderRow(
        title = stringResource(R.string.settings_left_stick_sensitivity),
        value = current.leftStickSensitivity.toFloat(),
        valueLabel = "${current.leftStickSensitivity}%",
        range = PerGameInterfaceSettings.STICK_SENSITIVITY_MIN.toFloat()..PerGameInterfaceSettings.STICK_SENSITIVITY_MAX.toFloat(),
        steps = PerGameInterfaceSettings.STICK_SENSITIVITY_MAX - PerGameInterfaceSettings.STICK_SENSITIVITY_MIN - 1,
        onValueChange = { update(current.copy(leftStickSensitivity = it.roundToInt())) },
        valueLabelForValue = { "${it.roundToInt()}%" },
        helpText = stringResource(R.string.settings_help_left_stick_sensitivity),
        onResetToDefault = { update(current.copy(leftStickSensitivity = base.leftStickSensitivity)) }
    )
    if (touch) SliderRow(
        title = stringResource(R.string.settings_right_stick_sensitivity),
        value = current.rightStickSensitivity.toFloat(),
        valueLabel = "${current.rightStickSensitivity}%",
        range = PerGameInterfaceSettings.STICK_SENSITIVITY_MIN.toFloat()..PerGameInterfaceSettings.STICK_SENSITIVITY_MAX.toFloat(),
        steps = PerGameInterfaceSettings.STICK_SENSITIVITY_MAX - PerGameInterfaceSettings.STICK_SENSITIVITY_MIN - 1,
        onValueChange = { update(current.copy(rightStickSensitivity = it.roundToInt())) },
        valueLabelForValue = { "${it.roundToInt()}%" },
        helpText = stringResource(R.string.settings_help_right_stick_sensitivity),
        onResetToDefault = { update(current.copy(rightStickSensitivity = base.rightStickSensitivity)) }
    )
    ToggleRow(
        title = stringResource(R.string.settings_invert_left_stick),
        checked = current.invertLeftStick,
        onCheckedChange = { update(current.copy(invertLeftStick = it)) },
        helpText = stringResource(R.string.settings_help_invert_left_stick),
        onResetToDefault = { update(current.copy(invertLeftStick = base.invertLeftStick)) }
    )
    ToggleRow(
        title = stringResource(R.string.settings_invert_left_stick_horizontal),
        checked = current.invertLeftStickHorizontal,
        onCheckedChange = { update(current.copy(invertLeftStickHorizontal = it)) },
        helpText = stringResource(R.string.settings_help_invert_left_stick_horizontal),
        onResetToDefault = { update(current.copy(invertLeftStickHorizontal = base.invertLeftStickHorizontal)) }
    )
    ToggleRow(
        title = stringResource(R.string.settings_invert_right_stick),
        checked = current.invertRightStick,
        onCheckedChange = { update(current.copy(invertRightStick = it)) },
        helpText = stringResource(R.string.settings_help_invert_right_stick),
        onResetToDefault = { update(current.copy(invertRightStick = base.invertRightStick)) }
    )
    ToggleRow(
        title = stringResource(R.string.settings_invert_right_stick_horizontal),
        checked = current.invertRightStickHorizontal,
        onCheckedChange = { update(current.copy(invertRightStickHorizontal = it)) },
        helpText = stringResource(R.string.settings_help_invert_right_stick_horizontal),
        onResetToDefault = { update(current.copy(invertRightStickHorizontal = base.invertRightStickHorizontal)) }
    )
}

@Composable
private fun SticksSection(
    draft: PerGameSettings,
    defaultProfile: PerGameSettings,
    onDraftChange: (PerGameSettings) -> Unit
) {
    // Neither the on-screen controls nor the gyroscope exist on most TVs.
    val touch = touchSettingsShown()
    val gyroscope = gyroSettingsShown()
    EditorSection(title = stringResource(R.string.settings_controls_tab)) {
        if (touch) ToggleRow(
            title = stringResource(R.string.settings_racing_mode),
            checked = draft.racingMode,
            onCheckedChange = { onDraftChange(draft.copy(racingMode = it)) },
            helpText = stringResource(R.string.settings_help_racing_mode),
            onResetToDefault = { onDraftChange(draft.copy(racingMode = defaultProfile.racingMode)) }
        )
        if (touch) StickyButtonsSelector(
            selected = draft.stickyButtons,
            onSelectionChange = { onDraftChange(draft.copy(stickyButtons = it)) },
            modifier = Modifier.sectionContentFullBleed(),
            helpText = stringResource(R.string.settings_help_sticky_buttons),
            onResetToDefault = {
                onDraftChange(draft.copy(stickyButtons = defaultProfile.stickyButtons))
            }
        )
        if (touch) ToggleRow(
            title = stringResource(R.string.settings_touchscreen_left_stick),
            checked = draft.touchscreenLeftStick,
            onCheckedChange = { onDraftChange(draft.copy(touchscreenLeftStick = it)) },
            helpText = stringResource(R.string.settings_help_touchscreen_left_stick),
            onResetToDefault = { onDraftChange(draft.copy(touchscreenLeftStick = defaultProfile.touchscreenLeftStick)) }
        )
        if (touch && draft.touchscreenLeftStick) {
            SliderRow(
                title = stringResource(R.string.settings_touchscreen_left_stick_sensitivity),
                value = draft.touchscreenLeftStickSensitivity.toFloat(),
                valueLabel = "${draft.touchscreenLeftStickSensitivity}%",
                range = AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MIN.toFloat()..
                    AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MAX.toFloat(),
                steps = AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MAX -
                    AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MIN - 1,
                onValueChange = {
                    onDraftChange(draft.copy(touchscreenLeftStickSensitivity = it.roundToInt()))
                },
                helpText = stringResource(R.string.settings_help_touchscreen_left_stick_sensitivity),
                onResetToDefault = {
                    onDraftChange(
                        draft.copy(
                            touchscreenLeftStickSensitivity = defaultProfile.touchscreenLeftStickSensitivity
                        )
                    )
                }
            )
        }
        if (touch) ToggleRow(
            title = stringResource(R.string.settings_touchscreen_right_stick),
            checked = draft.touchscreenRightStick,
            onCheckedChange = { onDraftChange(draft.copy(touchscreenRightStick = it)) },
            helpText = stringResource(R.string.settings_help_touchscreen_right_stick),
            onResetToDefault = { onDraftChange(draft.copy(touchscreenRightStick = defaultProfile.touchscreenRightStick)) }
        )
        if (touch && draft.touchscreenRightStick) {
            SliderRow(
                title = stringResource(R.string.settings_touchscreen_right_stick_sensitivity),
                value = draft.touchscreenRightStickSensitivity.toFloat(),
                valueLabel = "${draft.touchscreenRightStickSensitivity}%",
                range = AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MIN.toFloat()..
                    AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MAX.toFloat(),
                steps = AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MAX -
                    AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MIN - 1,
                onValueChange = {
                    onDraftChange(draft.copy(touchscreenRightStickSensitivity = it.roundToInt()))
                },
                helpText = stringResource(R.string.settings_help_touchscreen_right_stick_sensitivity),
                onResetToDefault = {
                    onDraftChange(
                        draft.copy(
                            touchscreenRightStickSensitivity = defaultProfile.touchscreenRightStickSensitivity
                        )
                    )
                }
            )
        }
        if (touch) ToggleRow(
            title = stringResource(R.string.settings_touch_haptics),
            checked = draft.touchHaptics,
            onCheckedChange = { onDraftChange(draft.copy(touchHaptics = it)) },
            helpText = stringResource(R.string.settings_help_touch_haptics),
            onResetToDefault = { onDraftChange(draft.copy(touchHaptics = defaultProfile.touchHaptics)) }
        )
        if (touch) SelectionRow(
            title = stringResource(R.string.settings_touch_haptics_preset),
            options = touchHapticsPresetOptions(),
            selectedValue = draft.touchHapticsPreset,
            onSelected = { onDraftChange(draft.copy(touchHapticsPreset = it)) },
            helpText = stringResource(R.string.settings_help_touch_haptics_preset),
            onResetToDefault = { onDraftChange(draft.copy(touchHapticsPreset = defaultProfile.touchHapticsPreset)) }
        )
        if (gyroscope) SelectionRow(
            title = stringResource(R.string.settings_gyro_mode),
            options = gyroModeOptions(),
            selectedValue = draft.gyroMode,
            onSelected = { onDraftChange(draft.copy(gyroMode = it)) },
            helpText = stringResource(R.string.settings_help_gyro_mode),
            onResetToDefault = { onDraftChange(draft.copy(gyroMode = defaultProfile.gyroMode)) },
            alwaysScroll = true
        )
        if (gyroscope && draft.gyroMode != AppPreferences.GYRO_MODE_OFF) {
            SliderRow(
                title = stringResource(R.string.settings_gyro_sensitivity),
                value = draft.gyroSensitivity.toFloat(),
                valueLabel = "${draft.gyroSensitivity}%",
                range = 25f..300f,
                steps = 10,
                onValueChange = { onDraftChange(draft.copy(gyroSensitivity = it.roundToInt())) },
                helpText = stringResource(R.string.settings_help_gyro_sensitivity),
                onResetToDefault = { onDraftChange(draft.copy(gyroSensitivity = defaultProfile.gyroSensitivity)) }
            )
            SliderRow(
                title = stringResource(R.string.settings_gyro_smoothing),
                value = draft.gyroSmoothing.toFloat(),
                valueLabel = "${draft.gyroSmoothing}%",
                range = 0f..90f,
                steps = 8,
                onValueChange = { onDraftChange(draft.copy(gyroSmoothing = it.roundToInt())) },
                helpText = stringResource(R.string.settings_help_gyro_smoothing),
                onResetToDefault = { onDraftChange(draft.copy(gyroSmoothing = defaultProfile.gyroSmoothing)) }
            )
            ToggleRow(
                title = stringResource(R.string.settings_gyro_invert_x),
                checked = draft.gyroInvertX,
                onCheckedChange = { onDraftChange(draft.copy(gyroInvertX = it)) },
                helpText = stringResource(R.string.help_input_gyro_invert_x),
                onResetToDefault = { onDraftChange(draft.copy(gyroInvertX = defaultProfile.gyroInvertX)) }
            )
            if (draft.gyroMode == AppPreferences.GYRO_MODE_AIM) {
                ToggleRow(
                    title = stringResource(R.string.settings_gyro_invert_y),
                    checked = draft.gyroInvertY,
                    onCheckedChange = { onDraftChange(draft.copy(gyroInvertY = it)) },
                    helpText = stringResource(R.string.help_input_gyro_invert_y),
                    onResetToDefault = { onDraftChange(draft.copy(gyroInvertY = defaultProfile.gyroInvertY)) }
                )
            }
        }
        ToggleRow(
            title = stringResource(R.string.settings_gamepad_right_stick_up_to_r2),
            checked = draft.gamepadRightStickUpToR2,
            onCheckedChange = { onDraftChange(draft.copy(gamepadRightStickUpToR2 = it)) },
            helpText = stringResource(R.string.settings_help_gamepad_right_stick_up_to_r2),
            onResetToDefault = { onDraftChange(draft.copy(gamepadRightStickUpToR2 = defaultProfile.gamepadRightStickUpToR2)) }
        )
        ToggleRow(
            title = stringResource(R.string.settings_gamepad_right_stick_down_to_l2),
            checked = draft.gamepadRightStickDownToL2,
            onCheckedChange = { onDraftChange(draft.copy(gamepadRightStickDownToL2 = it)) },
            helpText = stringResource(R.string.settings_help_gamepad_right_stick_down_to_l2),
            onResetToDefault = { onDraftChange(draft.copy(gamepadRightStickDownToL2 = defaultProfile.gamepadRightStickDownToL2)) }
        )
        ToggleRow(
            title = stringResource(R.string.settings_gamepad_button_haptics),
            checked = draft.gamepadButtonHaptics,
            onCheckedChange = { onDraftChange(draft.copy(gamepadButtonHaptics = it)) },
            helpText = stringResource(R.string.settings_help_gamepad_button_haptics),
            onResetToDefault = { onDraftChange(draft.copy(gamepadButtonHaptics = defaultProfile.gamepadButtonHaptics)) }
        )
        SliderRow(
            title = stringResource(R.string.settings_gamepad_stick_deadzone),
            value = draft.gamepadStickDeadzone.toFloat(),
            valueLabel = "${draft.gamepadStickDeadzone}%",
            range = 0f..35f,
            steps = 34,
            onValueChange = { onDraftChange(draft.copy(gamepadStickDeadzone = it.roundToInt())) },
            helpText = stringResource(R.string.settings_help_gamepad_stick_deadzone),
            onResetToDefault = { onDraftChange(draft.copy(gamepadStickDeadzone = defaultProfile.gamepadStickDeadzone)) }
        )
        SliderRow(
            title = stringResource(R.string.settings_gamepad_left_stick_sensitivity),
            value = draft.gamepadLeftStickSensitivity.toFloat(),
            valueLabel = "${draft.gamepadLeftStickSensitivity}%",
            range = 50f..200f,
            steps = 149,
            onValueChange = { onDraftChange(draft.copy(gamepadLeftStickSensitivity = it.roundToInt())) },
            helpText = stringResource(R.string.settings_help_gamepad_left_stick_sensitivity),
            onResetToDefault = { onDraftChange(draft.copy(gamepadLeftStickSensitivity = defaultProfile.gamepadLeftStickSensitivity)) }
        )
        SliderRow(
            title = stringResource(R.string.settings_gamepad_right_stick_sensitivity),
            value = draft.gamepadRightStickSensitivity.toFloat(),
            valueLabel = "${draft.gamepadRightStickSensitivity}%",
            range = 50f..200f,
            steps = 149,
            onValueChange = { onDraftChange(draft.copy(gamepadRightStickSensitivity = it.roundToInt())) },
            helpText = stringResource(R.string.settings_help_gamepad_right_stick_sensitivity),
            onResetToDefault = { onDraftChange(draft.copy(gamepadRightStickSensitivity = defaultProfile.gamepadRightStickSensitivity)) }
        )
        SliderRow(
            title = stringResource(R.string.settings_gamepad_left_stick_negative_deadzone),
            value = draft.gamepadLeftStickNegativeDeadzone.toFloat(),
            valueLabel = "${draft.gamepadLeftStickNegativeDeadzone}%",
            range = 0f..AppPreferences.GAMEPAD_STICK_NEGATIVE_DEADZONE_MAX.toFloat(),
            steps = AppPreferences.GAMEPAD_STICK_NEGATIVE_DEADZONE_MAX - 1,
            onValueChange = { onDraftChange(draft.copy(gamepadLeftStickNegativeDeadzone = it.roundToInt())) },
            helpText = stringResource(R.string.settings_help_gamepad_stick_negative_deadzone),
            onResetToDefault = { onDraftChange(draft.copy(gamepadLeftStickNegativeDeadzone = defaultProfile.gamepadLeftStickNegativeDeadzone)) }
        )
        SliderRow(
            title = stringResource(R.string.settings_gamepad_right_stick_negative_deadzone),
            value = draft.gamepadRightStickNegativeDeadzone.toFloat(),
            valueLabel = "${draft.gamepadRightStickNegativeDeadzone}%",
            range = 0f..AppPreferences.GAMEPAD_STICK_NEGATIVE_DEADZONE_MAX.toFloat(),
            steps = AppPreferences.GAMEPAD_STICK_NEGATIVE_DEADZONE_MAX - 1,
            onValueChange = { onDraftChange(draft.copy(gamepadRightStickNegativeDeadzone = it.roundToInt())) },
            helpText = stringResource(R.string.settings_help_gamepad_stick_negative_deadzone),
            onResetToDefault = { onDraftChange(draft.copy(gamepadRightStickNegativeDeadzone = defaultProfile.gamepadRightStickNegativeDeadzone)) }
        )
        SliderRow(
            title = stringResource(R.string.settings_gamepad_left_stick_anti_deadzone),
            value = draft.gamepadLeftStickAntiDeadzone.toFloat(),
            valueLabel = "${draft.gamepadLeftStickAntiDeadzone}%",
            range = 0f..AppPreferences.GAMEPAD_STICK_ANTI_DEADZONE_MAX.toFloat(),
            steps = AppPreferences.GAMEPAD_STICK_ANTI_DEADZONE_MAX - 1,
            onValueChange = { onDraftChange(draft.copy(gamepadLeftStickAntiDeadzone = it.roundToInt())) },
            helpText = stringResource(R.string.settings_help_gamepad_stick_anti_deadzone),
            onResetToDefault = { onDraftChange(draft.copy(gamepadLeftStickAntiDeadzone = defaultProfile.gamepadLeftStickAntiDeadzone)) }
        )
        SliderRow(
            title = stringResource(R.string.settings_gamepad_right_stick_anti_deadzone),
            value = draft.gamepadRightStickAntiDeadzone.toFloat(),
            valueLabel = "${draft.gamepadRightStickAntiDeadzone}%",
            range = 0f..AppPreferences.GAMEPAD_STICK_ANTI_DEADZONE_MAX.toFloat(),
            steps = AppPreferences.GAMEPAD_STICK_ANTI_DEADZONE_MAX - 1,
            onValueChange = { onDraftChange(draft.copy(gamepadRightStickAntiDeadzone = it.roundToInt())) },
            helpText = stringResource(R.string.settings_help_gamepad_stick_anti_deadzone),
            onResetToDefault = { onDraftChange(draft.copy(gamepadRightStickAntiDeadzone = defaultProfile.gamepadRightStickAntiDeadzone)) }
        )
        SliderRow(
            title = stringResource(R.string.settings_gamepad_left_stick_curve),
            value = draft.gamepadLeftStickCurve.toFloat(),
            valueLabel = "${draft.gamepadLeftStickCurve}%",
            range = AppPreferences.GAMEPAD_STICK_CURVE_MIN.toFloat()..AppPreferences.GAMEPAD_STICK_CURVE_MAX.toFloat(),
            steps = AppPreferences.GAMEPAD_STICK_CURVE_MAX - AppPreferences.GAMEPAD_STICK_CURVE_MIN - 1,
            onValueChange = { onDraftChange(draft.copy(gamepadLeftStickCurve = it.roundToInt())) },
            helpText = stringResource(R.string.settings_help_gamepad_stick_curve),
            onResetToDefault = { onDraftChange(draft.copy(gamepadLeftStickCurve = defaultProfile.gamepadLeftStickCurve)) }
        )
        SliderRow(
            title = stringResource(R.string.settings_gamepad_right_stick_curve),
            value = draft.gamepadRightStickCurve.toFloat(),
            valueLabel = "${draft.gamepadRightStickCurve}%",
            range = AppPreferences.GAMEPAD_STICK_CURVE_MIN.toFloat()..AppPreferences.GAMEPAD_STICK_CURVE_MAX.toFloat(),
            steps = AppPreferences.GAMEPAD_STICK_CURVE_MAX - AppPreferences.GAMEPAD_STICK_CURVE_MIN - 1,
            onValueChange = { onDraftChange(draft.copy(gamepadRightStickCurve = it.roundToInt())) },
            helpText = stringResource(R.string.settings_help_gamepad_stick_curve),
            onResetToDefault = { onDraftChange(draft.copy(gamepadRightStickCurve = defaultProfile.gamepadRightStickCurve)) }
        )
    }
}

@Composable
private fun PortsSection(
    draft: PerGameSettings,
    defaultProfile: PerGameSettings,
    onDraftChange: (PerGameSettings) -> Unit
) {
    EditorSection(title = stringResource(R.string.settings_core_input)) {
        SelectionRow(
            title = stringResource(R.string.settings_multitap_mode),
            helpText = stringResource(R.string.help_app_multitap),
            options = listOf(
                0 to stringResource(R.string.settings_multitap_off),
                1 to stringResource(R.string.settings_multitap_port1),
                2 to stringResource(R.string.settings_multitap_port2),
                3 to stringResource(R.string.settings_multitap_both)
            ),
            selectedValue = draft.multitapMode,
            onSelected = { onDraftChange(draft.copy(multitapMode = it)) },
            onResetToDefault = { onDraftChange(draft.copy(multitapMode = defaultProfile.multitapMode)) }
        )
        CoreOptionManagerRows(
            options = EcrCoreOptions.controlsOptions(),
            draft = draft,
            onDraftChange = onDraftChange
        )
    }
}
