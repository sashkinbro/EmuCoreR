// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import com.sbro.emucorer.core.GamepadManager

// The gamepad doesn't read the settings itself: it gets these when they change, whoever changed them.

/** What only the settings of the session decide. */
internal data class GamepadFeel(
    val rightStickUpToR2: Boolean,
    val rightStickDownToL2: Boolean,
    val buttonHaptics: Boolean,
    val hapticsStrength: Int,
    val hapticsPreset: Int
) {
    fun apply() {
        GamepadManager.setRightStickTriggerMapping(upToR2 = rightStickUpToR2, downToL2 = rightStickDownToL2)
        GamepadManager.setButtonHapticsEnabled(
            enabled = buttonHaptics,
            strengthPercent = hapticsStrength,
            preset = hapticsPreset
        )
    }
}

internal fun EmulationUiState.gamepadFeel() = GamepadFeel(
    rightStickUpToR2 = gamepadRightStickUpToR2,
    rightStickDownToL2 = gamepadRightStickDownToL2,
    buttonHaptics = gamepadButtonHaptics,
    hapticsStrength = touchHapticsStrength,
    hapticsPreset = touchHapticsPreset
)

/** What a game with settings of its own overrides; without them the gamepad follows the app itself. */
internal data class GamepadTuning(
    val bindingsByPad: Map<Int, Map<String, Int>>,
    val deadzone: Int,
    val leftSensitivity: Int,
    val rightSensitivity: Int,
    val leftNegativeDeadzone: Int,
    val rightNegativeDeadzone: Int,
    val leftAntiDeadzone: Int,
    val rightAntiDeadzone: Int,
    val leftCurve: Int,
    val rightCurve: Int
) {
    fun apply() = GamepadManager.applyPerGameOverrides(
        bindingsByPad = bindingsByPad,
        deadzone = deadzone,
        leftSensitivity = leftSensitivity,
        rightSensitivity = rightSensitivity,
        leftNegativeDeadzone = leftNegativeDeadzone,
        rightNegativeDeadzone = rightNegativeDeadzone,
        leftAntiDeadzone = leftAntiDeadzone,
        rightAntiDeadzone = rightAntiDeadzone,
        leftStickCurve = leftCurve,
        rightStickCurve = rightCurve
    )
}

internal fun EmulationUiState.gamepadTuning(): GamepadTuning? =
    if (!isRunning || !gameSettingsProfileActive) null else GamepadTuning(
        bindingsByPad = gamepadBindingsByPad,
        deadzone = gamepadStickDeadzone,
        leftSensitivity = gamepadLeftStickSensitivity,
        rightSensitivity = gamepadRightStickSensitivity,
        leftNegativeDeadzone = gamepadLeftStickNegativeDeadzone,
        rightNegativeDeadzone = gamepadRightStickNegativeDeadzone,
        leftAntiDeadzone = gamepadLeftStickAntiDeadzone,
        rightAntiDeadzone = gamepadRightStickAntiDeadzone,
        leftCurve = gamepadLeftStickCurve,
        rightCurve = gamepadRightStickCurve
    )
