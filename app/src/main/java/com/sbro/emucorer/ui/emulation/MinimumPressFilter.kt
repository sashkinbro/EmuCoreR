// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import com.sbro.emucorer.data.PadKeys

/**
 * Keeps a very short on-screen button tap pressed for at least [minimumMillis], so the game sees it.
 *
 * The core takes the pad once per emulated frame: a press that begins and ends between two frames
 * would never reach it, and a game that reads its input every second frame misses more. 40 ms is
 * two frames at 50 and at 60 Hz; any real tap is still a tap.
 *
 * Only digital buttons of the touch controls go through here, before the input remapper; stick
 * directions and the walk key stay immediate. Main thread only.
 */
internal class MinimumPressFilter(
    private val minimumMillis: Long = DEFAULT_MINIMUM_MILLIS,
    private val clock: () -> Long,
    private val postDelayed: (delayMillis: Long, Runnable) -> Unit,
    private val removeCallbacks: (Runnable) -> Unit,
    private val send: (padIndex: Int, keyCode: Int, range: Int, pressed: Boolean) -> Unit
) {
    private val pressedAt = LongArray(PADS * KEYS) { NOT_PRESSED }
    private val pendingRelease = arrayOfNulls<Runnable>(PADS * KEYS)

    fun input(padIndex: Int, keyCode: Int, range: Int, pressed: Boolean) {
        if (!holdsMinimum(keyCode) || padIndex !in 0 until PADS) {
            send(padIndex, keyCode, range, pressed)
            return
        }
        val slot = padIndex * KEYS + keyCode
        if (pressed) {
            // A real d-pad never has two opposite sides down, so a thumb sliding across it must not either.
            oppositeOf(keyCode)?.let { releaseNow(padIndex * KEYS + it) }
            // Pressed again before a delayed release went out: the button simply stays down.
            pendingRelease[slot]?.let { removeCallbacks(it) }
            pendingRelease[slot] = null
            pressedAt[slot] = clock()
            send(padIndex, keyCode, range, true)
            return
        }
        val since = pressedAt[slot]
        val held = if (since == NOT_PRESSED) minimumMillis else clock() - since
        if (held >= minimumMillis) {
            pressedAt[slot] = NOT_PRESSED
            send(padIndex, keyCode, range, false)
            return
        }
        if (pendingRelease[slot] != null) return
        val release = Runnable {
            pendingRelease[slot] = null
            pressedAt[slot] = NOT_PRESSED
            send(padIndex, keyCode, range, false)
        }
        pendingRelease[slot] = release
        postDelayed(minimumMillis - held, release)
    }

    private fun releaseNow(slot: Int) {
        val release = pendingRelease[slot] ?: return
        removeCallbacks(release)
        release.run()
    }

    internal companion object {
        const val DEFAULT_MINIMUM_MILLIS = 40L
        private const val NOT_PRESSED = Long.MIN_VALUE
        private const val PADS = 2
        private const val KEYS = PadKeys.SELECT + 1

        fun holdsMinimum(keyCode: Int): Boolean = keyCode in PadKeys.UP..PadKeys.RIGHT || keyCode in PadKeys.CROSS..PadKeys.SELECT

        private fun oppositeOf(keyCode: Int): Int? = when (keyCode) {
            PadKeys.UP -> PadKeys.DOWN
            PadKeys.DOWN -> PadKeys.UP
            PadKeys.LEFT -> PadKeys.RIGHT
            PadKeys.RIGHT -> PadKeys.LEFT
            else -> null
        }
    }
}
