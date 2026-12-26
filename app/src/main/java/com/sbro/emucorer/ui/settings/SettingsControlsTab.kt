// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.compose.foundation.background
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Gamepad
import androidx.compose.material.icons.rounded.PlayArrow
import androidx.compose.material.icons.rounded.ScreenRotation
import androidx.compose.material.icons.rounded.SettingsSuggest
import androidx.compose.material.icons.rounded.SwapHoriz
import androidx.compose.material.icons.rounded.SwapVert
import androidx.compose.material.icons.rounded.TouchApp
import androidx.compose.material.icons.rounded.Tune
import androidx.compose.material.icons.rounded.Vibration
import androidx.compose.material.icons.rounded.Visibility
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.lifecycle.viewmodel.compose.viewModel
import com.sbro.emucorer.R
import com.sbro.emucorer.core.AndroidGyroscopeInput
import com.sbro.emucorer.core.EcrCoreOptions
import com.sbro.emucorer.core.GamepadManager
import com.sbro.emucorer.core.NativeApp
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.ui.common.FadingLazyRow
import com.sbro.emucorer.ui.common.ProPromoCard
import com.sbro.emucorer.ui.common.ProPromoVariant
import com.sbro.emucorer.ui.common.gamepadActionLabel
import com.sbro.emucorer.ui.common.gamepadFocusableCard
import com.sbro.emucorer.ui.common.gamepadPlayerLabel
import com.sbro.emucorer.ui.common.gyroModeOptions
import com.sbro.emucorer.ui.common.premiumFilterChipColors
import com.sbro.emucorer.ui.common.touchHapticsPresetOptions
import com.sbro.emucorer.ui.common.tvFocusGroup
import com.sbro.emucorer.ui.common.tvGamepadFocusableCard
import com.sbro.emucorer.ui.theme.ScreenHorizontalPadding
import com.sbro.emucorer.ui.theme.neon.neonChipShape
import com.sbro.emucorer.ui.theme.neon.neonShape
import com.sbro.emucorer.ui.theme.style.FilterChip
import com.sbro.emucorer.ui.theme.style.Surface
import com.sbro.emucorer.ui.theme.style.TextButton
import kotlin.math.roundToInt

internal fun LazyListScope.controlsTab(state: SettingsUiState, viewModel: SettingsViewModel, actions: SettingsActions) {
    settingsPart("controls-pro") {
        ProPromoCard(
            variant = ProPromoVariant.CONTROLS,
            modifier = Modifier.padding(horizontal = ScreenHorizontalPadding),
            onLearnMore = actions.openPro
        )
    }
    settingsPart("controls-touch") { TouchControlsSection(state, viewModel, actions) }
    settingsPart("controls-gamepad") { GamepadSection(state, viewModel, actions) }
    settingsPart("controls-mapping") { GamepadMappingSection(state, viewModel, actions) }
    settingsPart("controls-remap") { ControlsRemapSettingsSection() }
    settingsPart("controls-keyboard") { GlobalKeyboardMouseSettingsSection() }
    settingsPart("controls-core") { CoreInputSection(state, viewModel) }
}

@Composable
private fun TouchControlsSection(state: SettingsUiState, viewModel: SettingsViewModel, actions: SettingsActions) {
    val context = LocalContext.current
    val touch = touchSettingsShown()
    val gyroscope = gyroSettingsShown()
    SettingsSection(title = stringResource(if (touch) R.string.settings_touch_controls else R.string.settings_general_tab)) {
        if (touch) ActionItem(
            icon = Icons.Rounded.Tune,
            title = stringResource(R.string.settings_edit_global_controls),
            subtitle = stringResource(R.string.settings_edit_global_controls_desc),
            actionIcon = Icons.Rounded.Gamepad,
            actionLabel = stringResource(R.string.settings_edit_controls_action),
            onClick = { actions.editControls?.invoke() },
            enabled = actions.editControls != null
        )
        if (touch) SliderItem(
            icon = Icons.Rounded.TouchApp,
            title = stringResource(R.string.settings_overlay_scale),
            subtitle = "${state.overlayScale}%",
            value = state.overlayScale.toFloat(),
            range = 50f..150f,
            steps = 9,
            onValueChange = { viewModel.setOverlayScale(it.roundToInt()) },
            helpText = stringResource(R.string.settings_help_overlay_scale),
            onResetToDefault = { viewModel.setOverlayScale(OverlayDefaults.overlayScale) }
        )
        if (touch) SliderItem(
            icon = Icons.Rounded.Visibility,
            title = stringResource(R.string.settings_overlay_opacity),
            subtitle = "${state.overlayOpacity}%",
            value = state.overlayOpacity.toFloat(),
            range = AppPreferences.OVERLAY_OPACITY_MIN.toFloat()..
                AppPreferences.OVERLAY_OPACITY_MAX.toFloat(),
            steps = AppPreferences.OVERLAY_OPACITY_MAX -
                AppPreferences.OVERLAY_OPACITY_MIN - 1,
            onValueChange = { viewModel.setOverlayOpacity(it.roundToInt()) },
            helpText = stringResource(R.string.settings_help_overlay_opacity),
            onResetToDefault = { viewModel.setOverlayOpacity(OverlayDefaults.overlayOpacity) }
        )
        if (touch) ToggleItem(
            icon = Icons.Rounded.TouchApp,
            title = stringResource(R.string.settings_touchscreen_left_stick),
            subtitle = stringResource(R.string.settings_touchscreen_left_stick_desc),
            checked = state.touchscreenLeftStick,
            onCheckedChange = viewModel::setTouchscreenLeftStick,
            helpText = stringResource(R.string.settings_help_touchscreen_left_stick),
            onResetToDefault = {
                viewModel.setTouchscreenLeftStick(
                    AppPreferences.DEFAULT_TOUCHSCREEN_LEFT_STICK
                )
            }
        )
        if (touch && state.touchscreenLeftStick) {
            SliderItem(
                icon = Icons.Rounded.TouchApp,
                title = stringResource(R.string.settings_touchscreen_left_stick_sensitivity),
                subtitle = "${state.touchscreenLeftStickSensitivity}%",
                value = state.touchscreenLeftStickSensitivity.toFloat(),
                range = AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MIN.toFloat()..
                    AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MAX.toFloat(),
                steps = AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MAX -
                    AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MIN - 1,
                onValueChange = {
                    viewModel.setTouchscreenLeftStickSensitivity(it.roundToInt())
                },
                helpText = stringResource(
                    R.string.settings_help_touchscreen_left_stick_sensitivity
                ),
                onResetToDefault = {
                    viewModel.setTouchscreenLeftStickSensitivity(
                        AppPreferences.DEFAULT_TOUCHSCREEN_LEFT_STICK_SENSITIVITY
                    )
                }
            )
        }
        if (touch) ToggleItem(
            icon = Icons.Rounded.TouchApp,
            title = stringResource(R.string.settings_touchscreen_right_stick),
            subtitle = stringResource(R.string.settings_touchscreen_right_stick_desc),
            checked = state.touchscreenRightStick,
            onCheckedChange = viewModel::setTouchscreenRightStick,
            helpText = stringResource(R.string.settings_help_touchscreen_right_stick),
            onResetToDefault = {
                viewModel.setTouchscreenRightStick(
                    AppPreferences.DEFAULT_TOUCHSCREEN_RIGHT_STICK
                )
            }
        )
        if (touch && state.touchscreenRightStick) {
            SliderItem(
                icon = Icons.Rounded.TouchApp,
                title = stringResource(R.string.settings_touchscreen_right_stick_sensitivity),
                subtitle = "${state.touchscreenRightStickSensitivity}%",
                value = state.touchscreenRightStickSensitivity.toFloat(),
                range = AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MIN.toFloat()..
                    AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MAX.toFloat(),
                steps = AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MAX -
                    AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MIN - 1,
                onValueChange = {
                    viewModel.setTouchscreenRightStickSensitivity(it.roundToInt())
                },
                helpText = stringResource(
                    R.string.settings_help_touchscreen_right_stick_sensitivity
                ),
                onResetToDefault = {
                    viewModel.setTouchscreenRightStickSensitivity(
                        AppPreferences.DEFAULT_TOUCHSCREEN_RIGHT_STICK_SENSITIVITY
                    )
                }
            )
        }
        if (touch) ToggleItem(
            icon = Icons.Rounded.TouchApp,
            title = stringResource(R.string.settings_racing_mode),
            subtitle = stringResource(R.string.settings_racing_mode_desc),
            checked = state.racingMode,
            onCheckedChange = viewModel::setRacingMode,
            helpText = stringResource(R.string.settings_help_racing_mode),
            onResetToDefault = { viewModel.setRacingMode(SettingsDefaults.racingMode) }
        )
        if (touch) StickyButtonsSelector(
            selected = state.stickyButtons,
            onSelectionChange = viewModel::setStickyButtons,
            helpText = stringResource(R.string.settings_help_sticky_buttons),
            onResetToDefault = { viewModel.setStickyButtons(SettingsDefaults.stickyButtons) }
        )
        if (touch) ToggleItem(
            icon = Icons.Rounded.Vibration,
            title = stringResource(R.string.settings_touch_haptics),
            subtitle = stringResource(R.string.settings_touch_haptics_desc),
            checked = state.touchHaptics,
            onCheckedChange = viewModel::setTouchHaptics,
            helpText = stringResource(R.string.settings_help_touch_haptics),
            onResetToDefault = { viewModel.setTouchHaptics(SettingsDefaults.touchHaptics) }
        )
        // Preset, strength and test only matter while touch haptics are on, like the gyro options below.
        if (touch && state.touchHaptics) {
            ChoiceSection(
                title = stringResource(R.string.settings_touch_haptics_preset),
                options = touchHapticsPresetOptions(),
                selectedValue = state.touchHapticsPreset,
                onSelect = viewModel::setTouchHapticsPreset,
                helpText = stringResource(R.string.settings_help_touch_haptics_preset),
                onResetToDefault = { viewModel.setTouchHapticsPreset(SettingsDefaults.touchHapticsPreset) }
            )
            SettingsInlineNote(text = stringResource(R.string.settings_touch_haptics_preset_desc))
            SliderItem(
                icon = Icons.Rounded.Vibration,
                title = stringResource(R.string.settings_touch_haptics_strength),
                subtitle = "${state.touchHapticsStrength}%",
                valueLabel = { "${it.roundToInt()}%" },
                value = state.touchHapticsStrength.toFloat(),
                range = 10f..100f,
                steps = 8,
                onValueChange = { viewModel.setTouchHapticsStrength(it.roundToInt()) },
                helpText = stringResource(R.string.settings_help_touch_haptics_strength),
                onResetToDefault = { viewModel.setTouchHapticsStrength(SettingsDefaults.touchHapticsStrength) }
            )
            ActionItem(
                icon = Icons.Rounded.Vibration,
                title = stringResource(R.string.settings_touch_haptics_test),
                subtitle = stringResource(R.string.settings_touch_haptics_test_desc),
                actionIcon = Icons.Rounded.PlayArrow,
                actionLabel = stringResource(R.string.settings_pad_vibration_test_action),
                onClick = {
                    viewModel.testTouchHaptics(
                        strengthPercent = state.touchHapticsStrength,
                        preset = state.touchHapticsPreset
                    )
                },
                helpText = stringResource(R.string.settings_help_touch_haptics_test)
            )
        }
        if (gyroscope) ChoiceSection(
            title = stringResource(R.string.settings_gyro_mode),
            options = gyroModeOptions(),
            selectedValue = state.gyroMode,
            onSelect = viewModel::setGyroMode,
            helpText = stringResource(R.string.settings_help_gyro_mode),
            onResetToDefault = { viewModel.setGyroMode(SettingsDefaults.gyroMode) }
        )
        if (gyroscope && state.gyroMode != AppPreferences.GYRO_MODE_OFF &&
            !AndroidGyroscopeInput.isModeAvailable(context, state.gyroMode)
        ) {
            SettingsInlineNote(text = stringResource(R.string.settings_gyro_unavailable))
        }
        if (gyroscope && state.gyroMode != AppPreferences.GYRO_MODE_OFF) {
            SliderItem(
                icon = Icons.Rounded.ScreenRotation,
                title = stringResource(R.string.settings_gyro_sensitivity),
                subtitle = "${state.gyroSensitivity}%",
                valueLabel = { "${it.roundToInt()}%" },
                value = state.gyroSensitivity.toFloat(),
                range = 25f..300f,
                steps = 10,
                onValueChange = { viewModel.setGyroSensitivity(it.roundToInt()) },
                helpText = stringResource(R.string.settings_help_gyro_sensitivity),
                onResetToDefault = { viewModel.setGyroSensitivity(SettingsDefaults.gyroSensitivity) }
            )
            SliderItem(
                icon = Icons.Rounded.Tune,
                title = stringResource(R.string.settings_gyro_smoothing),
                subtitle = "${state.gyroSmoothing}%",
                valueLabel = { "${it.roundToInt()}%" },
                value = state.gyroSmoothing.toFloat(),
                range = 0f..90f,
                steps = 8,
                onValueChange = { viewModel.setGyroSmoothing(it.roundToInt()) },
                helpText = stringResource(R.string.settings_help_gyro_smoothing),
                onResetToDefault = { viewModel.setGyroSmoothing(SettingsDefaults.gyroSmoothing) }
            )
            ToggleItem(
                icon = Icons.Rounded.SwapHoriz,
                title = stringResource(R.string.settings_gyro_invert_x),
                helpText = stringResource(R.string.help_input_gyro_invert_x),
                subtitle = stringResource(R.string.settings_gyro_invert_x_desc),
                checked = state.gyroInvertX,
                onCheckedChange = viewModel::setGyroInvertX,
                onResetToDefault = { viewModel.setGyroInvertX(SettingsDefaults.gyroInvertX) }
            )
            if (state.gyroMode == AppPreferences.GYRO_MODE_AIM) {
                ToggleItem(
                    icon = Icons.Rounded.SwapVert,
                    title = stringResource(R.string.settings_gyro_invert_y),
                    helpText = stringResource(R.string.help_input_gyro_invert_y),
                    subtitle = stringResource(R.string.settings_gyro_invert_y_desc),
                    checked = state.gyroInvertY,
                    onCheckedChange = viewModel::setGyroInvertY,
                    onResetToDefault = { viewModel.setGyroInvertY(SettingsDefaults.gyroInvertY) }
                )
            }
        }
        if (touch) SliderItem(
            icon = Icons.Rounded.Gamepad,
            title = stringResource(R.string.settings_left_stick_sensitivity),
            subtitle = "${state.leftStickSensitivity}%",
            value = state.leftStickSensitivity.toFloat(),
            range = 50f..200f,
            steps = 14,
            onValueChange = { viewModel.setLeftStickSensitivity(it.roundToInt()) },
            helpText = stringResource(R.string.settings_help_left_stick_sensitivity),
            onResetToDefault = { viewModel.setLeftStickSensitivity(OverlayDefaults.leftStickSensitivity) }
        )
        if (touch) SliderItem(
            icon = Icons.Rounded.Gamepad,
            title = stringResource(R.string.settings_right_stick_sensitivity),
            subtitle = "${state.rightStickSensitivity}%",
            value = state.rightStickSensitivity.toFloat(),
            range = 50f..200f,
            steps = 14,
            onValueChange = { viewModel.setRightStickSensitivity(it.roundToInt()) },
            helpText = stringResource(R.string.settings_help_right_stick_sensitivity),
            onResetToDefault = { viewModel.setRightStickSensitivity(OverlayDefaults.rightStickSensitivity) }
        )
        ToggleItem(
            icon = Icons.Rounded.Gamepad,
            title = stringResource(R.string.settings_invert_left_stick),
            subtitle = stringResource(R.string.settings_invert_left_stick_desc),
            checked = state.invertLeftStick,
            onCheckedChange = viewModel::setInvertLeftStick,
            helpText = stringResource(R.string.settings_help_invert_left_stick),
            onResetToDefault = { viewModel.setInvertLeftStick(false) }
        )
        ToggleItem(
            icon = Icons.Rounded.Gamepad,
            title = stringResource(R.string.settings_invert_left_stick_horizontal),
            subtitle = stringResource(R.string.settings_invert_left_stick_horizontal_desc),
            checked = state.invertLeftStickHorizontal,
            onCheckedChange = viewModel::setInvertLeftStickHorizontal,
            helpText = stringResource(R.string.settings_help_invert_left_stick_horizontal),
            onResetToDefault = { viewModel.setInvertLeftStickHorizontal(false) }
        )
        ToggleItem(
            icon = Icons.Rounded.Gamepad,
            title = stringResource(R.string.settings_invert_right_stick),
            subtitle = stringResource(R.string.settings_invert_right_stick_desc),
            checked = state.invertRightStick,
            onCheckedChange = viewModel::setInvertRightStick,
            helpText = stringResource(R.string.settings_help_invert_right_stick),
            onResetToDefault = { viewModel.setInvertRightStick(false) }
        )
        ToggleItem(
            icon = Icons.Rounded.Gamepad,
            title = stringResource(R.string.settings_invert_right_stick_horizontal),
            subtitle = stringResource(R.string.settings_invert_right_stick_horizontal_desc),
            checked = state.invertRightStickHorizontal,
            onCheckedChange = viewModel::setInvertRightStickHorizontal,
            helpText = stringResource(R.string.settings_help_invert_right_stick_horizontal),
            onResetToDefault = { viewModel.setInvertRightStickHorizontal(false) }
        )
    }
}

@Composable
private fun GamepadSection(state: SettingsUiState, viewModel: SettingsViewModel, actions: SettingsActions) {
    val touch = touchSettingsShown()
    val gamepadDeviceAssignments by GamepadManager.gamepadDeviceAssignmentsState.collectAsState()
    val ignoredGamepadDevices by GamepadManager.ignoredGamepadDevicesState.collectAsState()
    SettingsSection(title = stringResource(R.string.settings_gamepad_section)) {
        if (touch) ChoiceSection(
            title = stringResource(R.string.settings_gamepad_mode),
            options = listOf(
                1 to stringResource(R.string.settings_gamepad_mode_replace_touch),
                0 to stringResource(R.string.settings_gamepad_mode_touch_plus_gamepad)
            ),
            selectedValue = if (state.enableAutoGamepad) 1 else 0,
            onSelect = { viewModel.setEnableAutoGamepad(it == 1) },
            helpText = stringResource(R.string.settings_help_gamepad_mode),
            onResetToDefault = { viewModel.setEnableAutoGamepad(SettingsDefaults.enableAutoGamepad) }
        )
        if (touch) SettingsInlineNote(text = stringResource(R.string.settings_gamepad_mode_desc))
        ToggleItem(
            icon = Icons.Rounded.SwapHoriz,
            title = stringResource(R.string.settings_gamepad_external_player_one),
            subtitle = stringResource(R.string.settings_gamepad_external_player_one_desc),
            checked = state.preferExternalGamepadPlayerOne,
            onCheckedChange = viewModel::setPreferExternalGamepadPlayerOne,
            helpText = stringResource(R.string.settings_help_gamepad_external_player_one),
            onResetToDefault = {
                viewModel.setPreferExternalGamepadPlayerOne(
                    SettingsDefaults.preferExternalGamepadPlayerOne
                )
            }
        )
        SettingsItem(
            icon = Icons.Rounded.Gamepad,
            label = stringResource(R.string.settings_gamepad_assignment_title),
            value = if (
                gamepadDeviceAssignments.isEmpty() &&
                ignoredGamepadDevices.isEmpty()
            ) {
                stringResource(R.string.settings_gamepad_assignment_auto)
            } else {
                stringResource(R.string.settings_gamepad_assignment_custom)
            },
            onClick = actions.assignGamepads,
            helpText = stringResource(R.string.settings_help_gamepad_assignment)
        )
        if (touch) ToggleItem(
            icon = Icons.Rounded.Visibility,
            title = stringResource(R.string.settings_gamepad_hide_overlay),
            subtitle = stringResource(R.string.settings_gamepad_hide_overlay_desc),
            checked = state.hideOverlayOnGamepad,
            onCheckedChange = viewModel::setHideOverlayOnGamepad,
            helpText = stringResource(R.string.settings_help_hide_overlay_on_gamepad),
            onResetToDefault = { viewModel.setHideOverlayOnGamepad(OverlayDefaults.hideOverlayOnGamepad) }
        )
        ToggleItem(
            icon = Icons.Rounded.Vibration,
            title = stringResource(R.string.settings_pad_vibration),
            subtitle = stringResource(R.string.settings_pad_vibration_desc),
            checked = state.padVibration,
            onCheckedChange = viewModel::setPadVibration,
            helpText = stringResource(R.string.settings_help_pad_vibration),
            onResetToDefault = { viewModel.setPadVibration(SettingsDefaults.padVibration) }
        )
        ToggleItem(
            icon = Icons.Rounded.Vibration,
            title = stringResource(R.string.settings_gamepad_button_haptics),
            subtitle = stringResource(R.string.settings_gamepad_button_haptics_desc),
            checked = state.gamepadButtonHaptics,
            onCheckedChange = viewModel::setGamepadButtonHaptics,
            helpText = stringResource(R.string.settings_help_gamepad_button_haptics),
            onResetToDefault = { viewModel.setGamepadButtonHaptics(SettingsDefaults.gamepadButtonHaptics) }
        )
        SliderItem(
            icon = Icons.Rounded.Vibration,
            title = stringResource(R.string.settings_pad_vibration_strength),
            subtitle = "${state.padVibrationStrength}%",
            valueLabel = { "${it.roundToInt()}%" },
            value = state.padVibrationStrength.toFloat(),
            range = 0f..150f,
            steps = 0,
            onValueChange = { viewModel.setPadVibrationStrength(it.roundToInt()) },
            helpText = stringResource(R.string.settings_help_pad_vibration_strength),
            onResetToDefault = { viewModel.setPadVibrationStrength(SettingsDefaults.padVibrationStrength) }
        )
        ActionItem(
            icon = Icons.Rounded.Vibration,
            title = stringResource(R.string.settings_pad_vibration_test),
            subtitle = stringResource(R.string.settings_pad_vibration_test_desc),
            actionIcon = Icons.Rounded.PlayArrow,
            actionLabel = stringResource(R.string.settings_pad_vibration_test_action),
            onClick = { viewModel.testPadVibration(state.padVibrationStrength, 320L) },
            helpText = stringResource(R.string.settings_help_pad_vibration_test)
        )
        ToggleItem(
            icon = Icons.Rounded.Vibration,
            title = stringResource(R.string.settings_pad_vibration_fallback),
            subtitle = stringResource(R.string.settings_pad_vibration_fallback_desc),
            checked = state.padVibrationFallback,
            onCheckedChange = viewModel::setPadVibrationFallback,
            helpText = stringResource(R.string.settings_help_pad_vibration_fallback),
            onResetToDefault = { viewModel.setPadVibrationFallback(SettingsDefaults.padVibrationFallback) }
        )
        SliderItem(
            icon = Icons.Rounded.Tune,
            title = stringResource(R.string.settings_gamepad_stick_deadzone),
            subtitle = "${state.gamepadStickDeadzone}%",
            value = state.gamepadStickDeadzone.toFloat(),
            range = 0f..35f,
            steps = 6,
            onValueChange = { viewModel.setGamepadStickDeadzone(it.roundToInt()) },
            helpText = stringResource(R.string.settings_help_gamepad_stick_deadzone),
            onResetToDefault = { viewModel.setGamepadStickDeadzone(SettingsDefaults.gamepadStickDeadzone) }
        )
        SliderItem(
            icon = Icons.Rounded.Gamepad,
            title = stringResource(R.string.settings_gamepad_left_stick_sensitivity),
            subtitle = "${state.gamepadLeftStickSensitivity}%",
            value = state.gamepadLeftStickSensitivity.toFloat(),
            range = 50f..200f,
            steps = 14,
            onValueChange = { viewModel.setGamepadLeftStickSensitivity(it.roundToInt()) },
            helpText = stringResource(R.string.settings_help_gamepad_left_stick_sensitivity),
            onResetToDefault = { viewModel.setGamepadLeftStickSensitivity(SettingsDefaults.gamepadLeftStickSensitivity) }
        )
        SliderItem(
            icon = Icons.Rounded.Gamepad,
            title = stringResource(R.string.settings_gamepad_right_stick_sensitivity),
            subtitle = "${state.gamepadRightStickSensitivity}%",
            value = state.gamepadRightStickSensitivity.toFloat(),
            range = 50f..200f,
            steps = 14,
            onValueChange = { viewModel.setGamepadRightStickSensitivity(it.roundToInt()) },
            helpText = stringResource(R.string.settings_help_gamepad_right_stick_sensitivity),
            onResetToDefault = { viewModel.setGamepadRightStickSensitivity(SettingsDefaults.gamepadRightStickSensitivity) }
        )
        SliderItem(
            icon = Icons.Rounded.Tune,
            title = stringResource(R.string.settings_gamepad_left_stick_negative_deadzone),
            subtitle = "${state.gamepadLeftStickNegativeDeadzone}%",
            value = state.gamepadLeftStickNegativeDeadzone.toFloat(),
            range = 0f..AppPreferences.GAMEPAD_STICK_NEGATIVE_DEADZONE_MAX.toFloat(),
            steps = AppPreferences.GAMEPAD_STICK_NEGATIVE_DEADZONE_MAX - 1,
            onValueChange = { viewModel.setGamepadLeftStickNegativeDeadzone(it.roundToInt()) },
            helpText = stringResource(R.string.settings_help_gamepad_stick_negative_deadzone),
            onResetToDefault = { viewModel.setGamepadLeftStickNegativeDeadzone(SettingsDefaults.gamepadLeftStickNegativeDeadzone) }
        )
        SliderItem(
            icon = Icons.Rounded.Tune,
            title = stringResource(R.string.settings_gamepad_right_stick_negative_deadzone),
            subtitle = "${state.gamepadRightStickNegativeDeadzone}%",
            value = state.gamepadRightStickNegativeDeadzone.toFloat(),
            range = 0f..AppPreferences.GAMEPAD_STICK_NEGATIVE_DEADZONE_MAX.toFloat(),
            steps = AppPreferences.GAMEPAD_STICK_NEGATIVE_DEADZONE_MAX - 1,
            onValueChange = { viewModel.setGamepadRightStickNegativeDeadzone(it.roundToInt()) },
            helpText = stringResource(R.string.settings_help_gamepad_stick_negative_deadzone),
            onResetToDefault = { viewModel.setGamepadRightStickNegativeDeadzone(SettingsDefaults.gamepadRightStickNegativeDeadzone) }
        )
        SliderItem(
            icon = Icons.Rounded.Tune,
            title = stringResource(R.string.settings_gamepad_left_stick_anti_deadzone),
            subtitle = "${state.gamepadLeftStickAntiDeadzone}%",
            value = state.gamepadLeftStickAntiDeadzone.toFloat(),
            range = 0f..AppPreferences.GAMEPAD_STICK_ANTI_DEADZONE_MAX.toFloat(),
            steps = AppPreferences.GAMEPAD_STICK_ANTI_DEADZONE_MAX - 1,
            onValueChange = { viewModel.setGamepadLeftStickAntiDeadzone(it.roundToInt()) },
            helpText = stringResource(R.string.settings_help_gamepad_stick_anti_deadzone),
            onResetToDefault = { viewModel.setGamepadLeftStickAntiDeadzone(SettingsDefaults.gamepadLeftStickAntiDeadzone) }
        )
        SliderItem(
            icon = Icons.Rounded.Tune,
            title = stringResource(R.string.settings_gamepad_right_stick_anti_deadzone),
            subtitle = "${state.gamepadRightStickAntiDeadzone}%",
            value = state.gamepadRightStickAntiDeadzone.toFloat(),
            range = 0f..AppPreferences.GAMEPAD_STICK_ANTI_DEADZONE_MAX.toFloat(),
            steps = AppPreferences.GAMEPAD_STICK_ANTI_DEADZONE_MAX - 1,
            onValueChange = { viewModel.setGamepadRightStickAntiDeadzone(it.roundToInt()) },
            helpText = stringResource(R.string.settings_help_gamepad_stick_anti_deadzone),
            onResetToDefault = { viewModel.setGamepadRightStickAntiDeadzone(SettingsDefaults.gamepadRightStickAntiDeadzone) }
        )
        SliderItem(
            icon = Icons.Rounded.Gamepad,
            title = stringResource(R.string.settings_gamepad_left_stick_curve),
            subtitle = "${state.gamepadLeftStickCurve}%",
            value = state.gamepadLeftStickCurve.toFloat(),
            range = AppPreferences.GAMEPAD_STICK_CURVE_MIN.toFloat()..AppPreferences.GAMEPAD_STICK_CURVE_MAX.toFloat(),
            steps = AppPreferences.GAMEPAD_STICK_CURVE_MAX - AppPreferences.GAMEPAD_STICK_CURVE_MIN - 1,
            onValueChange = { viewModel.setGamepadLeftStickCurve(it.roundToInt()) },
            helpText = stringResource(R.string.settings_help_gamepad_stick_curve),
            onResetToDefault = { viewModel.setGamepadLeftStickCurve(SettingsDefaults.gamepadLeftStickCurve) }
        )
        SliderItem(
            icon = Icons.Rounded.Gamepad,
            title = stringResource(R.string.settings_gamepad_right_stick_curve),
            subtitle = "${state.gamepadRightStickCurve}%",
            value = state.gamepadRightStickCurve.toFloat(),
            range = AppPreferences.GAMEPAD_STICK_CURVE_MIN.toFloat()..AppPreferences.GAMEPAD_STICK_CURVE_MAX.toFloat(),
            steps = AppPreferences.GAMEPAD_STICK_CURVE_MAX - AppPreferences.GAMEPAD_STICK_CURVE_MIN - 1,
            onValueChange = { viewModel.setGamepadRightStickCurve(it.roundToInt()) },
            helpText = stringResource(R.string.settings_help_gamepad_stick_curve),
            onResetToDefault = { viewModel.setGamepadRightStickCurve(SettingsDefaults.gamepadRightStickCurve) }
        )
        ToggleItem(
            icon = Icons.Rounded.Gamepad,
            title = stringResource(R.string.settings_gamepad_right_stick_up_to_r2),
            subtitle = stringResource(R.string.settings_gamepad_right_stick_up_to_r2_desc),
            checked = state.gamepadRightStickUpToR2,
            onCheckedChange = viewModel::setGamepadRightStickUpToR2,
            helpText = stringResource(R.string.settings_help_gamepad_right_stick_up_to_r2),
            onResetToDefault = { viewModel.setGamepadRightStickUpToR2(SettingsDefaults.gamepadRightStickUpToR2) }
        )
        ToggleItem(
            icon = Icons.Rounded.Gamepad,
            title = stringResource(R.string.settings_gamepad_right_stick_down_to_l2),
            subtitle = stringResource(R.string.settings_gamepad_right_stick_down_to_l2_desc),
            checked = state.gamepadRightStickDownToL2,
            onCheckedChange = viewModel::setGamepadRightStickDownToL2,
            helpText = stringResource(R.string.settings_help_gamepad_right_stick_down_to_l2),
            onResetToDefault = { viewModel.setGamepadRightStickDownToL2(SettingsDefaults.gamepadRightStickDownToL2) }
        )
    }
}

@Composable
private fun GamepadMappingSection(state: SettingsUiState, viewModel: SettingsViewModel, actions: SettingsActions) {
    val gamepadActions = remember { GamepadManager.mappableButtonActions() }
    var selectedGamepadPadIndex by rememberSaveable { mutableIntStateOf(0) }
    SettingsSection(title = stringResource(R.string.settings_gamepad_mapping_title)) {
        val selectedBindings = state.gamepadBindingsByPad[selectedGamepadPadIndex].orEmpty()
        val connectedControllerName = GamepadManager.connectedControllerName(selectedGamepadPadIndex)
        FadingLazyRow(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 16.dp)
                .tvFocusGroup(),
            horizontalArrangement = Arrangement.spacedBy(8.dp),
            contentPadding = PaddingValues(end = 4.dp)
        ) {
            items(listOf(0, 1)) { padIndex ->
                val interactionSource = remember { MutableInteractionSource() }
                FilterChip(
                    shape = neonChipShape(),
                    selected = selectedGamepadPadIndex == padIndex,
                    onClick = { selectedGamepadPadIndex = padIndex },
                    interactionSource = interactionSource,
                    colors = premiumFilterChipColors(),
                    label = { Text(gamepadPlayerLabel(padIndex)) }
                )
            }
        }
        SettingsInlineNote(
            text = connectedControllerName?.let {
                stringResource(
                    R.string.settings_gamepad_mapping_player_connected,
                    gamepadPlayerLabel(selectedGamepadPadIndex),
                    it
                )
            } ?: stringResource(
                R.string.settings_gamepad_mapping_player_disconnected,
                gamepadPlayerLabel(selectedGamepadPadIndex)
            )
        )
        for (action in gamepadActions) {
            val isCustomBinding = selectedBindings.containsKey(action.id)
            GamepadBindingRow(
                title = gamepadActionLabel(action.id),
                value = GamepadManager.bindingLabel(selectedGamepadPadIndex, action.id, selectedBindings)
                    ?: stringResource(R.string.settings_not_set),
                autoLabel = if (isCustomBinding || action.defaultKeyCodes.isEmpty()) null else {
                    stringResource(R.string.settings_gamepad_mapping_auto_format)
                },
                onBindClick = { actions.bindGamepad(selectedGamepadPadIndex, action.id) },
                onClearClick = if (isCustomBinding) {
                    { viewModel.clearGamepadBinding(selectedGamepadPadIndex, action.id) }
                } else {
                    null
                }
            )
        }
        SettingsItem(
            icon = Icons.Rounded.SettingsSuggest,
            label = stringResource(R.string.settings_gamepad_mapping_reset_title),
            value = stringResource(R.string.settings_gamepad_mapping_reset_desc),
            onClick = { viewModel.resetGamepadBindingsForPad(selectedGamepadPadIndex) }
        )
    }
}

@Composable
private fun CoreInputSection(state: SettingsUiState, viewModel: SettingsViewModel) {
    SettingsSection(title = stringResource(R.string.settings_core_input)) {
        ChoiceSection(
            title = stringResource(R.string.settings_multitap_mode),
            helpText = stringResource(R.string.help_app_multitap),
            options = listOf(
                0 to stringResource(R.string.settings_multitap_off),
                1 to stringResource(R.string.settings_multitap_port1),
                2 to stringResource(R.string.settings_multitap_port2),
                3 to stringResource(R.string.settings_multitap_both)
            ),
            selectedValue = state.multitapMode,
            onSelect = viewModel::setMultitapMode,
            onResetToDefault = { viewModel.setMultitapMode(SettingsDefaults.multitapMode) }
        )
        var coreControlsVersion by remember { mutableIntStateOf(0) }
        CoreOptionSettingsRows(
            options = remember { EcrCoreOptions.controlsOptions() },
            version = coreControlsVersion,
            onValueChange = { key, value ->
                NativeApp.setCoreOption(key, value)
                coreControlsVersion++
            }
        )
    }
}

@Composable
private fun GamepadBindingRow(
    title: String,
    value: String,
    autoLabel: String?,
    onBindClick: () -> Unit,
    onClearClick: (() -> Unit)?
) {
    val interactionSource = remember { MutableInteractionSource() }
    val shape = neonShape(18.dp)
    Surface(
        modifier = Modifier
            .fillMaxWidth()
            .padding(horizontal = com.sbro.emucorer.ui.common.LocalSettingItemInset.current)
            .gamepadFocusableCard(
                shape = shape,
                interactionSource = interactionSource,
                addFocusTarget = false
            ),
        shape = shape,
        color = MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.22f),
        interactionSource = interactionSource,
        onClick = onBindClick
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 14.dp, vertical = 12.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(12.dp)
        ) {
            Box(
                modifier = Modifier
                    .size(38.dp)
                    .clip(neonShape(12.dp))
                    .background(MaterialTheme.colorScheme.primary.copy(alpha = 0.1f)),
                contentAlignment = Alignment.Center
            ) {
                Icon(
                    imageVector = Icons.Rounded.Gamepad,
                    contentDescription = null,
                    tint = MaterialTheme.colorScheme.primary,
                    modifier = Modifier.size(20.dp)
                )
            }
            Column(modifier = Modifier.weight(1f)) {
                Text(
                    text = title,
                    style = MaterialTheme.typography.bodyLarge,
                    color = MaterialTheme.colorScheme.onSurface
                )
                Row(
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(8.dp)
                ) {
                    Text(
                        text = value,
                        style = MaterialTheme.typography.bodySmall.copy(fontWeight = FontWeight.SemiBold),
                        color = MaterialTheme.colorScheme.primary
                    )
                    autoLabel?.let {
                        Text(
                            text = it,
                            style = MaterialTheme.typography.labelSmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant
                        )
                    }
                }
            }
            onClearClick?.let {
                TextButton(onClick = it) {
                    Text(stringResource(R.string.settings_gamepad_mapping_clear))
                }
            }
        }
    }
}
