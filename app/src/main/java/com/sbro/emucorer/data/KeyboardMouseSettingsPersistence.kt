// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.data

private const val KEYBOARD_MOUSE_KEY = "keyboardMouse"

/** Updates only keyboard/mouse settings, retaining every other per-game override. */
fun PerGameSettings.withKeyboardMouseSettings(
    settings: KeyboardMouseSettings?
): PerGameSettings {
    val updatedKeys = providedKeys?.let { keys ->
        if (settings == null) keys - KEYBOARD_MOUSE_KEY else keys + KEYBOARD_MOUSE_KEY
    }
    return copy(keyboardMouse = settings, providedKeys = updatedKeys)
}
