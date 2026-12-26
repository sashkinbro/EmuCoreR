// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import kotlin.math.roundToInt

/** The keys of a PlayStation pad as [EmulationViewModel.onPadInput] takes them. */
internal object PadKey {
    const val UP = 19
    const val RIGHT = 22
    const val DOWN = 20
    const val LEFT = 21
    const val TRIANGLE = 100
    const val CIRCLE = 97
    const val CROSS = 96
    const val SQUARE = 99
    const val SELECT = 109
    const val START = 108
    const val L1 = 102
    const val L2 = 104
    const val R1 = 103
    const val R2 = 105
    const val L3 = 106
    const val R3 = 107
    const val LEFT_STICK_UP = 110
    const val LEFT_STICK_RIGHT = 111
    const val LEFT_STICK_DOWN = 112
    const val LEFT_STICK_LEFT = 113
    const val RIGHT_STICK_UP = 120
    const val RIGHT_STICK_RIGHT = 121
    const val RIGHT_STICK_DOWN = 122
    const val RIGHT_STICK_LEFT = 123
    const val PRESSURE = 124
    const val WALK = com.sbro.emucorer.data.PadKeys.WALK
}

internal fun updateAnalogStick(
    x: Float, y: Float,
    sensitivity: Float = 1f,
    upKey: Int, rightKey: Int, downKey: Int, leftKey: Int,
    onPadInput: (Int, Int, Boolean) -> Unit
) {
    val feel = TouchStickFeel.current
    val shaped = if (feel.isIdentity) null else feel.shape(x, y)
    val shapedX = shaped?.first ?: x
    val shapedY = shaped?.second ?: y
    val scaledX = (shapedX * sensitivity.coerceIn(0.5f, 2f)).coerceIn(-1f, 1f)
    val scaledY = (shapedY * sensitivity.coerceIn(0.5f, 2f)).coerceIn(-1f, 1f)
    val right = (scaledX.coerceAtLeast(0f) * 255f).roundToInt()
    val left = ((-scaledX).coerceAtLeast(0f) * 255f).roundToInt()
    val down = (scaledY.coerceAtLeast(0f) * 255f).roundToInt()
    val up = ((-scaledY).coerceAtLeast(0f) * 255f).roundToInt()
    onPadInput(upKey, up, up > 0)
    onPadInput(rightKey, right, right > 0)
    onPadInput(downKey, down, down > 0)
    onPadInput(leftKey, left, left > 0)
}

internal fun updateRightAnalogStick(
    x: Float,
    y: Float,
    sensitivity: Float = 1f,
    onPadInput: (Int, Int, Boolean) -> Unit
) {
    updateAnalogStick(
        x = x,
        y = y,
        sensitivity = sensitivity,
        upKey = PadKey.RIGHT_STICK_UP,
        rightKey = PadKey.RIGHT_STICK_RIGHT,
        downKey = PadKey.RIGHT_STICK_DOWN,
        leftKey = PadKey.RIGHT_STICK_LEFT,
        onPadInput = onPadInput
    )
}

internal fun updateLeftAnalogStick(
    x: Float,
    y: Float,
    sensitivity: Float = 1f,
    onPadInput: (Int, Int, Boolean) -> Unit
) {
    updateAnalogStick(
        x = x,
        y = y,
        sensitivity = sensitivity,
        upKey = PadKey.LEFT_STICK_UP,
        rightKey = PadKey.LEFT_STICK_RIGHT,
        downKey = PadKey.LEFT_STICK_DOWN,
        leftKey = PadKey.LEFT_STICK_LEFT,
        onPadInput = onPadInput
    )
}
