// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import com.sbro.emucorer.ui.settings.touchSettingsShown
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Gamepad
import androidx.compose.material.icons.rounded.Keyboard
import androidx.compose.material.icons.rounded.TouchApp
import androidx.compose.material.icons.rounded.Visibility
import androidx.compose.material.icons.rounded.VisibilityOff
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.res.stringResource
import com.sbro.emucorer.R
import com.sbro.emucorer.core.EcrCoreOptions
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.GameMenuSectionId
import com.sbro.emucorer.data.GameMenuTabId
import com.sbro.emucorer.data.OverlayLayoutSnapshot
import com.sbro.emucorer.data.SettingsSnapshot

@Composable
internal fun ControlsTab(
    state: EmulationUiState,
    settings: EmulationSettings,
    defaults: SettingsSnapshot,
    layoutDefaults: OverlayLayoutSnapshot,
    gamepadConnected: Boolean,
    actions: GameMenuActions
) = GameMenuSections(GameMenuTabId.CONTROLS, state) { section ->
    when (section) {
        GameMenuSectionId.CONTROLS_GENERAL -> GeneralControls(state, settings, defaults, layoutDefaults, actions)
        GameMenuSectionId.CONTROLS_TOUCH -> TouchControls(state, settings, defaults, layoutDefaults)
        GameMenuSectionId.CONTROLS_GAMEPAD -> GamepadControls(state, settings, defaults, gamepadConnected, actions)
        else -> Unit
    }
}

@Composable
private fun GeneralControls(
    state: EmulationUiState,
    settings: EmulationSettings,
    defaults: SettingsSnapshot,
    layoutDefaults: OverlayLayoutSnapshot,
    actions: GameMenuActions
) {
    SidebarSectionTitle(stringResource(R.string.settings_controls_tab))

    val touchSettings = touchSettingsShown()
    if (touchSettings) {
    MenuButton(
        icon = Icons.Rounded.TouchApp,
        text = stringResource(R.string.settings_edit_controls),
        onClick = actions.editControls,
        containerColor = MaterialTheme.colorScheme.primaryContainer.copy(alpha = 0.28f)
    )

    MenuButton(
        icon = if (state.controlsVisible) Icons.Rounded.VisibilityOff else Icons.Rounded.Visibility,
        text = stringResource(if (state.controlsVisible) R.string.emulation_hide_controls else R.string.emulation_show_controls),
        onClick = actions.toggleControls,
        containerColor = MaterialTheme.colorScheme.primaryContainer.copy(alpha = 0.34f)
    )

    SettingsToggle(
        title = stringResource(R.string.settings_gamepad_hide_overlay),
        checked = state.hideOverlayOnGamepad,
        onCheckedChange = settings::setHideOverlayOnGamepad,
        helpText = stringResource(R.string.settings_help_hide_overlay_on_gamepad),
        onResetToDefault = { settings.setHideOverlayOnGamepad(layoutDefaults.hideOverlayOnGamepad) }
    )
    }

    SettingsToggle(
        title = stringResource(R.string.settings_keep_screen_on),
        checked = state.keepScreenOn,
        onCheckedChange = settings::setKeepScreenOn,
        helpText = stringResource(R.string.settings_help_keep_screen_on),
        onResetToDefault = { settings.setKeepScreenOn(defaults.keepScreenOn) }
    )

    CoreOptionRows(
        options = EcrCoreOptions.gameMenuControlsOptions(),
        gameValues = state.perGameCoreOptions,
        onValueChange = settings::setCoreOption
    )
}

@Composable
private fun TouchControls(
    state: EmulationUiState,
    settings: EmulationSettings,
    defaults: SettingsSnapshot,
    layoutDefaults: OverlayLayoutSnapshot
) {
    val touchSettings = touchSettingsShown()
    if (touchSettings) {
    OverlaySubsectionLabel(stringResource(R.string.settings_touch_controls_section))

    LiveSliderRow(
        title = stringResource(R.string.settings_overlay_scale),
        valueLabelForValue = { "$it%" },
        value = state.overlayScale.toFloat(),
        range = 50f..150f,
        steps = 99,
        onValueChange = settings::setOverlayScale,
        helpText = stringResource(R.string.settings_help_overlay_scale),
        onResetToDefault = { settings.setOverlayScale(layoutDefaults.overlayScale) }
    )

    LiveSliderRow(
        title = stringResource(R.string.settings_overlay_opacity),
        valueLabelForValue = { "$it%" },
        value = state.overlayOpacity.toFloat(),
        range = AppPreferences.OVERLAY_OPACITY_MIN.toFloat()..
            AppPreferences.OVERLAY_OPACITY_MAX.toFloat(),
        steps = AppPreferences.OVERLAY_OPACITY_MAX -
            AppPreferences.OVERLAY_OPACITY_MIN - 1,
        onValueChange = settings::setOverlayOpacity,
        helpText = stringResource(R.string.settings_help_overlay_opacity),
        onResetToDefault = { settings.setOverlayOpacity(layoutDefaults.overlayOpacity) }
    )

    LiveSliderRow(
        title = stringResource(R.string.emulation_stick_scale),
        valueLabelForValue = { "$it%" },
        value = state.stickScale.toFloat(),
        range = AppPreferences.OVERLAY_CONTROL_SCALE_MIN.toFloat()..
            AppPreferences.OVERLAY_CONTROL_SCALE_MAX.toFloat(),
        steps = AppPreferences.OVERLAY_CONTROL_SCALE_MAX -
            AppPreferences.OVERLAY_CONTROL_SCALE_MIN - 1,
        onValueChange = settings::setStickScale,
        helpText = stringResource(R.string.settings_help_stick_scale),
        onResetToDefault = { settings.setStickScale(layoutDefaults.stickScale) }
    )

    LiveSliderRow(
        title = stringResource(R.string.settings_left_stick_sensitivity),
        valueLabelForValue = { "$it%" },
        value = state.leftStickSensitivity.toFloat(),
        range = 50f..200f,
        steps = 149,
        onValueChange = settings::setLeftStickSensitivity,
        helpText = stringResource(R.string.settings_help_left_stick_sensitivity),
        onResetToDefault = { settings.setLeftStickSensitivity(AppPreferences.DEFAULT_STICK_SENSITIVITY) }
    )

    LiveSliderRow(
        title = stringResource(R.string.settings_right_stick_sensitivity),
        valueLabelForValue = { "$it%" },
        value = state.rightStickSensitivity.toFloat(),
        range = 50f..200f,
        steps = 149,
        onValueChange = settings::setRightStickSensitivity,
        helpText = stringResource(R.string.settings_help_right_stick_sensitivity),
        onResetToDefault = { settings.setRightStickSensitivity(AppPreferences.DEFAULT_STICK_SENSITIVITY) }
    )
    }

    SettingsToggle(
        title = stringResource(R.string.settings_invert_left_stick),
        checked = state.invertLeftStick,
        onCheckedChange = settings::setInvertLeftStick,
        helpText = stringResource(R.string.settings_help_invert_left_stick),
        onResetToDefault = { settings.setInvertLeftStick(false) }
    )

    SettingsToggle(
        title = stringResource(R.string.settings_invert_left_stick_horizontal),
        checked = state.invertLeftStickHorizontal,
        onCheckedChange = settings::setInvertLeftStickHorizontal,
        helpText = stringResource(R.string.settings_help_invert_left_stick_horizontal),
        onResetToDefault = { settings.setInvertLeftStickHorizontal(false) }
    )

    SettingsToggle(
        title = stringResource(R.string.settings_invert_right_stick),
        checked = state.invertRightStick,
        onCheckedChange = settings::setInvertRightStick,
        helpText = stringResource(R.string.settings_help_invert_right_stick),
        onResetToDefault = { settings.setInvertRightStick(false) }
    )

    SettingsToggle(
        title = stringResource(R.string.settings_invert_right_stick_horizontal),
        checked = state.invertRightStickHorizontal,
        onCheckedChange = settings::setInvertRightStickHorizontal,
        helpText = stringResource(R.string.settings_help_invert_right_stick_horizontal),
        onResetToDefault = { settings.setInvertRightStickHorizontal(false) }
    )

    if (touchSettings) {
    SettingsToggle(
        title = stringResource(R.string.settings_touchscreen_left_stick),
        checked = state.touchscreenLeftStick,
        onCheckedChange = settings::setTouchscreenLeftStick,
        helpText = stringResource(R.string.settings_help_touchscreen_left_stick),
        onResetToDefault = { settings.setTouchscreenLeftStick(defaults.touchscreenLeftStick) }
    )

    if (state.touchscreenLeftStick) {
        LiveSliderRow(
            title = stringResource(R.string.settings_touchscreen_left_stick_sensitivity),
            valueLabelForValue = { "$it%" },
            value = state.touchscreenLeftStickSensitivity.toFloat(),
            range = AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MIN.toFloat()..
                AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MAX.toFloat(),
            steps = AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MAX -
                AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MIN - 1,
            onValueChange = settings::setTouchscreenLeftStickSensitivity,
            helpText = stringResource(R.string.settings_help_touchscreen_left_stick_sensitivity),
            onResetToDefault = {
                settings.setTouchscreenLeftStickSensitivity(
                    defaults.touchscreenLeftStickSensitivity
                )
            }
        )
    }

    SettingsToggle(
        title = stringResource(R.string.settings_touchscreen_right_stick),
        checked = state.touchscreenRightStick,
        onCheckedChange = settings::setTouchscreenRightStick,
        helpText = stringResource(R.string.settings_help_touchscreen_right_stick),
        onResetToDefault = { settings.setTouchscreenRightStick(defaults.touchscreenRightStick) }
    )

    if (state.touchscreenRightStick) {
        LiveSliderRow(
            title = stringResource(R.string.settings_touchscreen_right_stick_sensitivity),
            valueLabelForValue = { "$it%" },
            value = state.touchscreenRightStickSensitivity.toFloat(),
            range = AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MIN.toFloat()..
                AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MAX.toFloat(),
            steps = AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MAX -
                AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MIN - 1,
            onValueChange = settings::setTouchscreenRightStickSensitivity,
            helpText = stringResource(R.string.settings_help_touchscreen_right_stick_sensitivity),
            onResetToDefault = {
                settings.setTouchscreenRightStickSensitivity(
                    defaults.touchscreenRightStickSensitivity
                )
            }
        )
    }
    }
}

@Composable
private fun GamepadControls(
    state: EmulationUiState,
    settings: EmulationSettings,
    defaults: SettingsSnapshot,
    connected: Boolean,
    actions: GameMenuActions
) {
    OverlaySubsectionLabel(stringResource(R.string.settings_gamepad_controls_section))

    if (!connected) {
        Text(
            text = stringResource(R.string.settings_gamepad_controls_disconnected_hint),
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant
        )
    }

    LiveSliderRow(
        title = stringResource(R.string.settings_gamepad_stick_deadzone),
        valueLabelForValue = { "$it%" },
        value = state.gamepadStickDeadzone.toFloat(),
        range = 0f..35f,
        steps = 34,
        enabled = connected,
        onValueChange = settings::setGamepadStickDeadzone,
        helpText = stringResource(R.string.settings_help_gamepad_stick_deadzone),
        onResetToDefault = { settings.setGamepadStickDeadzone(AppPreferences.DEFAULT_GAMEPAD_STICK_DEADZONE) }
    )

    LiveSliderRow(
        title = stringResource(R.string.settings_gamepad_left_stick_sensitivity),
        valueLabelForValue = { "$it%" },
        value = state.gamepadLeftStickSensitivity.toFloat(),
        range = 50f..200f,
        steps = 149,
        enabled = connected,
        onValueChange = settings::setGamepadLeftStickSensitivity,
        helpText = stringResource(R.string.settings_help_gamepad_left_stick_sensitivity),
        onResetToDefault = { settings.setGamepadLeftStickSensitivity(AppPreferences.DEFAULT_GAMEPAD_STICK_SENSITIVITY) }
    )

    LiveSliderRow(
        title = stringResource(R.string.settings_gamepad_right_stick_sensitivity),
        valueLabelForValue = { "$it%" },
        value = state.gamepadRightStickSensitivity.toFloat(),
        range = 50f..200f,
        steps = 149,
        enabled = connected,
        onValueChange = settings::setGamepadRightStickSensitivity,
        helpText = stringResource(R.string.settings_help_gamepad_right_stick_sensitivity),
        onResetToDefault = { settings.setGamepadRightStickSensitivity(AppPreferences.DEFAULT_GAMEPAD_STICK_SENSITIVITY) }
    )

    LiveSliderRow(
        title = stringResource(R.string.settings_gamepad_left_stick_negative_deadzone),
        valueLabelForValue = { "$it%" },
        value = state.gamepadLeftStickNegativeDeadzone.toFloat(),
        range = 0f..AppPreferences.GAMEPAD_STICK_NEGATIVE_DEADZONE_MAX.toFloat(),
        steps = AppPreferences.GAMEPAD_STICK_NEGATIVE_DEADZONE_MAX - 1,
        enabled = connected,
        onValueChange = settings::setGamepadLeftStickNegativeDeadzone,
        helpText = stringResource(R.string.settings_help_gamepad_stick_negative_deadzone),
        onResetToDefault = { settings.setGamepadLeftStickNegativeDeadzone(AppPreferences.DEFAULT_GAMEPAD_STICK_NEGATIVE_DEADZONE) }
    )

    LiveSliderRow(
        title = stringResource(R.string.settings_gamepad_right_stick_negative_deadzone),
        valueLabelForValue = { "$it%" },
        value = state.gamepadRightStickNegativeDeadzone.toFloat(),
        range = 0f..AppPreferences.GAMEPAD_STICK_NEGATIVE_DEADZONE_MAX.toFloat(),
        steps = AppPreferences.GAMEPAD_STICK_NEGATIVE_DEADZONE_MAX - 1,
        enabled = connected,
        onValueChange = settings::setGamepadRightStickNegativeDeadzone,
        helpText = stringResource(R.string.settings_help_gamepad_stick_negative_deadzone),
        onResetToDefault = { settings.setGamepadRightStickNegativeDeadzone(AppPreferences.DEFAULT_GAMEPAD_STICK_NEGATIVE_DEADZONE) }
    )

    LiveSliderRow(
        title = stringResource(R.string.settings_gamepad_left_stick_anti_deadzone),
        valueLabelForValue = { "$it%" },
        value = state.gamepadLeftStickAntiDeadzone.toFloat(),
        range = 0f..AppPreferences.GAMEPAD_STICK_ANTI_DEADZONE_MAX.toFloat(),
        steps = AppPreferences.GAMEPAD_STICK_ANTI_DEADZONE_MAX - 1,
        enabled = connected,
        onValueChange = settings::setGamepadLeftStickAntiDeadzone,
        helpText = stringResource(R.string.settings_help_gamepad_stick_anti_deadzone),
        onResetToDefault = { settings.setGamepadLeftStickAntiDeadzone(AppPreferences.DEFAULT_GAMEPAD_STICK_ANTI_DEADZONE) }
    )

    LiveSliderRow(
        title = stringResource(R.string.settings_gamepad_right_stick_anti_deadzone),
        valueLabelForValue = { "$it%" },
        value = state.gamepadRightStickAntiDeadzone.toFloat(),
        range = 0f..AppPreferences.GAMEPAD_STICK_ANTI_DEADZONE_MAX.toFloat(),
        steps = AppPreferences.GAMEPAD_STICK_ANTI_DEADZONE_MAX - 1,
        enabled = connected,
        onValueChange = settings::setGamepadRightStickAntiDeadzone,
        helpText = stringResource(R.string.settings_help_gamepad_stick_anti_deadzone),
        onResetToDefault = { settings.setGamepadRightStickAntiDeadzone(AppPreferences.DEFAULT_GAMEPAD_STICK_ANTI_DEADZONE) }
    )

    LiveSliderRow(
        title = stringResource(R.string.settings_gamepad_left_stick_curve),
        valueLabelForValue = { "$it%" },
        value = state.gamepadLeftStickCurve.toFloat(),
        range = AppPreferences.GAMEPAD_STICK_CURVE_MIN.toFloat()..AppPreferences.GAMEPAD_STICK_CURVE_MAX.toFloat(),
        steps = AppPreferences.GAMEPAD_STICK_CURVE_MAX - AppPreferences.GAMEPAD_STICK_CURVE_MIN - 1,
        enabled = connected,
        onValueChange = settings::setGamepadLeftStickCurve,
        helpText = stringResource(R.string.settings_help_gamepad_stick_curve),
        onResetToDefault = { settings.setGamepadLeftStickCurve(AppPreferences.DEFAULT_GAMEPAD_STICK_CURVE) }
    )

    LiveSliderRow(
        title = stringResource(R.string.settings_gamepad_right_stick_curve),
        valueLabelForValue = { "$it%" },
        value = state.gamepadRightStickCurve.toFloat(),
        range = AppPreferences.GAMEPAD_STICK_CURVE_MIN.toFloat()..AppPreferences.GAMEPAD_STICK_CURVE_MAX.toFloat(),
        steps = AppPreferences.GAMEPAD_STICK_CURVE_MAX - AppPreferences.GAMEPAD_STICK_CURVE_MIN - 1,
        enabled = connected,
        onValueChange = settings::setGamepadRightStickCurve,
        helpText = stringResource(R.string.settings_help_gamepad_stick_curve),
        onResetToDefault = { settings.setGamepadRightStickCurve(AppPreferences.DEFAULT_GAMEPAD_STICK_CURVE) }
    )

    SettingsToggle(
        title = stringResource(R.string.settings_gamepad_right_stick_up_to_r2),
        checked = state.gamepadRightStickUpToR2,
        enabled = connected,
        onCheckedChange = settings::setGamepadRightStickUpToR2,
        helpText = stringResource(R.string.settings_help_gamepad_right_stick_up_to_r2),
        onResetToDefault = { settings.setGamepadRightStickUpToR2(defaults.gamepadRightStickUpToR2) }
    )

    SettingsToggle(
        title = stringResource(R.string.settings_gamepad_right_stick_down_to_l2),
        checked = state.gamepadRightStickDownToL2,
        enabled = connected,
        onCheckedChange = settings::setGamepadRightStickDownToL2,
        helpText = stringResource(R.string.settings_help_gamepad_right_stick_down_to_l2),
        onResetToDefault = { settings.setGamepadRightStickDownToL2(defaults.gamepadRightStickDownToL2) }
    )

    MenuButton(
        icon = Icons.Rounded.Gamepad,
        text = stringResource(R.string.settings_gamepad_mapping_title),
        onClick = actions.mapGamepad,
        enabled = connected,
        unavailable = !connected,
        containerColor = MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.40f)
    )

    MenuButton(
        icon = Icons.Rounded.Keyboard,
        text = stringResource(R.string.settings_keyboard_mouse_section),
        onClick = actions.setUpKeyboardMouse,
        containerColor = MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.40f)
    )
}
