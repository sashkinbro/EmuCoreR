// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.runtime.key
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.layout.layout
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.zIndex
import com.sbro.emucorer.R
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.OverlayControlLayout
import com.sbro.emucorer.ui.theme.neon.neonShape
import com.sbro.emucorer.ui.theme.style.Surface

@Composable
internal fun LocalMultiplayerTouchControls(
    modifier: Modifier,
    mode: Int,
    uiState: EmulationUiState,
    scaleFactor: Float,
    alpha: () -> Float,
    onToggleLeftInputMode: () -> Unit,
    onPadInput: (Int, Int, Int, Boolean) -> Unit
) {
    val sideBySide = mode == AppPreferences.LOCAL_MULTIPLAYER_SIDE_BY_SIDE
    val (firstPad, secondPad) = localMultiplayerPadOrder(mode)

    if (sideBySide) {
        Row(modifier = modifier) {
            LocalMultiplayerTouchZone(
                modifier = Modifier.weight(1f).fillMaxHeight(),
                padIndex = firstPad,
                uiState = uiState,
                scaleFactor = scaleFactor * 0.58f,
                alpha = alpha,
                onToggleLeftInputMode = onToggleLeftInputMode,
                onPadInput = onPadInput
            )
            Box(
                modifier = Modifier
                    .width(1.dp)
                    .fillMaxHeight()
                    .background(Color.White.copy(alpha = 0.16f))
            )
            LocalMultiplayerTouchZone(
                modifier = Modifier.weight(1f).fillMaxHeight(),
                padIndex = secondPad,
                uiState = uiState,
                scaleFactor = scaleFactor * 0.58f,
                alpha = alpha,
                onToggleLeftInputMode = onToggleLeftInputMode,
                onPadInput = onPadInput
            )
        }
    } else {
        Column(modifier = modifier) {
            LocalMultiplayerTouchZone(
                modifier = Modifier.weight(1f).fillMaxWidth(),
                padIndex = firstPad,
                uiState = uiState,
                scaleFactor = scaleFactor * 0.50f,
                alpha = alpha,
                onToggleLeftInputMode = onToggleLeftInputMode,
                onPadInput = onPadInput
            )
            HorizontalDivider(color = Color.White.copy(alpha = 0.16f))
            LocalMultiplayerTouchZone(
                modifier = Modifier.weight(1f).fillMaxWidth(),
                padIndex = secondPad,
                uiState = uiState,
                scaleFactor = scaleFactor * 0.50f,
                alpha = alpha,
                onToggleLeftInputMode = onToggleLeftInputMode,
                onPadInput = onPadInput
            )
        }
    }
}

@Composable
internal fun LocalMultiplayerTouchZone(
    modifier: Modifier,
    padIndex: Int,
    uiState: EmulationUiState,
    scaleFactor: Float,
    alpha: () -> Float,
    onToggleLeftInputMode: () -> Unit,
    onPadInput: (Int, Int, Int, Boolean) -> Unit,
    showPlayerLabel: Boolean = true,
    controlLayouts: Map<String, OverlayControlLayout> = uiState.controlLayouts
) {
    Box(modifier = modifier) {
        OnScreenControls(
            state = uiState,
            modifier = Modifier
                .fillMaxSize()
                .graphicsLayer { this.alpha = alpha() },
            scaleFactor = scaleFactor,
            controlLayouts = controlLayouts,
            onToggleLeftInputMode = onToggleLeftInputMode,
            onPadInput = remember(padIndex, onPadInput) { { key, range, pressed -> onPadInput(padIndex, key, range, pressed) } },
            respectSystemInsets = false
        )
        if (showPlayerLabel) Surface(
            modifier = Modifier
                .align(Alignment.TopStart)
                .padding(8.dp)
                .zIndex(30f),
            shape = neonShape(999.dp),
            color = Color.Black.copy(alpha = 0.56f),
            border = BorderStroke(1.dp, Color.White.copy(alpha = 0.20f))
        ) {
            Text(
                text = stringResource(
                    if (padIndex == 0) R.string.settings_gamepad_player_1
                    else R.string.settings_gamepad_player_2
                ),
                modifier = Modifier.padding(horizontal = 10.dp, vertical = 5.dp),
                style = MaterialTheme.typography.labelSmall.copy(fontWeight = FontWeight.Bold),
                color = Color.White
            )
        }
    }
}

internal fun localMultiplayerPadOrder(mode: Int): Pair<Int, Int> {
    return if (mode == AppPreferences.LOCAL_MULTIPLAYER_HORIZONTAL_CROP_SWAPPED) {
        1 to 0
    } else {
        0 to 1
    }
}

/**
 * The touch layout for a game that only reads the digital pad: both sticks, L3/R3 and the
 * stick/D-pad toggle hidden, and the D-pad shown even where the player had hidden it.
 */
internal fun digitalPadLayouts(layouts: Map<String, OverlayControlLayout>, stickScale: Int): Map<String, OverlayControlLayout> {
    val defaults = AppPreferences.defaultOverlayControlLayouts(stickScale)
    fun layout(id: String) = layouts[id] ?: defaults[id] ?: OverlayControlLayout()
    return layouts + listOf("left_stick", "right_stick", "l3", "r3", "left_input_toggle", "dpad_toggle").associateWith {
        layout(it).copy(visible = false)
    } + ("dpad_cluster" to layout("dpad_cluster").copy(visible = true))
}
