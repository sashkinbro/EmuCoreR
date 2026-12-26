// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import android.os.SystemClock
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.tween
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.Stable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.input.pointer.PointerEventPass
import androidx.compose.ui.input.pointer.pointerInput
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.delay

/**
 * Fades the touch controls and the menu handle when nobody has touched them for a while.
 *
 * A finger on a stick reports a move for every frame, so [touched] only writes down the time; the
 * one waiting coroutine looks at it when it wakes up.
 */
@Stable
internal class OverlayDimming {
    private var touchedAt = 0L
    private val wake = Channel<Unit>(Channel.CONFLATED)
    var idle by mutableStateOf(false)
        private set

    fun touched() {
        touchedAt = SystemClock.uptimeMillis()
        if (idle) {
            idle = false
            wake.trySend(Unit)
        }
    }

    suspend fun watch(seconds: Int) {
        idle = false
        if (seconds <= 0) return
        touchedAt = SystemClock.uptimeMillis()
        while (true) {
            val left = touchedAt + seconds * 1000L - SystemClock.uptimeMillis()
            if (left > 0) {
                delay(left)
            } else {
                idle = true
                wake.receive()
            }
        }
    }
}

/** How visible the controls are now, 0..1. Read it while drawing: composition would run for every frame of the fade. */
@Composable
internal fun OverlayDimming.factor(seconds: Int, dimPercent: Int): () -> Float {
    LaunchedEffect(this, seconds) { watch(seconds) }
    val factor = animateFloatAsState(
        targetValue = if (idle) dimPercent / 100f else 1f,
        animationSpec = tween(durationMillis = if (idle) 600 else 120),
        label = "overlay_auto_dim"
    )
    return remember(factor) { { factor.value } }
}

/** Notices touches without taking them. */
internal fun Modifier.wakesOverlay(dimming: OverlayDimming): Modifier = pointerInput(dimming) {
    awaitPointerEventScope {
        while (true) {
            awaitPointerEvent(PointerEventPass.Initial)
            dimming.touched()
        }
    }
}
