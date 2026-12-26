// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.compose.runtime.Composable
import androidx.compose.ui.res.stringResource
import com.sbro.emucorer.R

internal const val ControlGroupDpad = "group_dpad"
internal const val ControlGroupActions = "group_actions"
internal const val CustomControlIdPrefix = "custom:"
internal const val CustomControlSizeStepDp = 4
internal const val GroupScaleStepPercent = 10
internal const val GroupScaleMinPercent = 50
internal const val GroupScaleMaxPercent = 300
internal const val StickPanelWidthMin = 100
internal const val StickPanelWidthMax = 240
internal val ControlGroupIds = setOf(ControlGroupDpad, ControlGroupActions)
internal val DpadControlIds = setOf("dpad_up", "dpad_down", "dpad_left", "dpad_right")
internal val ActionControlIds = setOf("triangle", "circle", "cross", "square")

internal fun customControlSelectionId(controlId: String): String =
    "$CustomControlIdPrefix$controlId"

internal fun String.toCustomControlIdOrNull(): String? =
    takeIf { it.startsWith(CustomControlIdPrefix) }?.removePrefix(CustomControlIdPrefix)

internal data class ControlVisibilityToggle(
    val controlVisible: Boolean,
    val pairedControlId: String? = null,
    val pairedControlVisible: Boolean = false
)

/**
 * Resolves what a visibility click in the controls editor should update.
 *
 * The stick and its toggle D-pad share one slot: turning either on hides the other,
 * but turning one off never forces the counterpart back on, so both may stay hidden.
 * This mirrors the in-game stick/toggle behaviour without changing it.
 */
internal fun resolveControlVisibilityToggle(
    controlId: String,
    nextVisible: Boolean,
    toggleStickId: String
): ControlVisibilityToggle = when (controlId) {
    toggleStickId -> ControlVisibilityToggle(
        controlVisible = nextVisible,
        pairedControlId = "dpad_toggle",
        pairedControlVisible = false
    )
    "dpad_toggle" -> ControlVisibilityToggle(
        controlVisible = nextVisible,
        pairedControlId = if (nextVisible) toggleStickId else null,
        pairedControlVisible = false
    )
    else -> ControlVisibilityToggle(controlVisible = nextVisible)
}

@Composable
internal fun controlTitle(controlId: String): String = when (controlId) {
    "l2" -> "L2"
    "l1" -> "L1"
    "r2" -> "R2"
    "r1" -> "R1"
    ControlGroupDpad -> "D-pad"
    ControlGroupActions -> "Face Buttons"
    "dpad_up" -> stringResource(R.string.settings_gamepad_action_dpad_up)
    "dpad_down" -> stringResource(R.string.settings_gamepad_action_dpad_down)
    "dpad_left" -> stringResource(R.string.settings_gamepad_action_dpad_left)
    "dpad_right" -> stringResource(R.string.settings_gamepad_action_dpad_right)
    "dpad_cluster" -> "Extra D-pad"
    "dpad_toggle" -> stringResource(R.string.settings_stick_toggle_button)
    "left_stick" -> "Left Stick"
    "triangle" -> stringResource(R.string.settings_gamepad_action_triangle)
    "square" -> stringResource(R.string.settings_gamepad_action_square)
    "circle" -> stringResource(R.string.settings_gamepad_action_circle)
    "cross" -> stringResource(R.string.settings_gamepad_action_cross)
    "right_stick" -> "Right Stick"
    "select" -> stringResource(R.string.settings_gamepad_action_select)
    "left_input_toggle" -> stringResource(R.string.settings_gamepad_action_left_input_toggle)
    "pressure" -> stringResource(R.string.settings_gamepad_action_pressure)
    "start" -> stringResource(R.string.settings_gamepad_action_start)
    "l3" -> stringResource(R.string.settings_gamepad_action_l3)
    "r3" -> stringResource(R.string.settings_gamepad_action_r3)
    else -> controlId
}
