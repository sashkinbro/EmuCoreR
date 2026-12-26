// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.core.MutableTransitionState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.SideEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import com.sbro.emucorer.data.GameMenuMotionSpec

@Composable
internal fun EmulationMenuVisibility(
    uiState: EmulationUiState,
    showControlsEditor: Boolean,
    motion: GameMenuMotionSpec = GameMenuMotionSpec(),
    modifier: Modifier = Modifier,
    transition: MutableTransitionState<Boolean> = remember { MutableTransitionState(false) },
    content: @Composable (EmulationUiState) -> Unit
) {
    val visible = uiState.showMenu && !showControlsEditor
    var lastVisibleState by remember { mutableStateOf(uiState) }
    val menuState = if (visible) uiState else lastVisibleState
    SideEffect {
        if (visible) lastVisibleState = uiState
    }
    transition.targetState = visible
    // Shutdown clears the live game metadata while AnimatedVisibility is still drawing its exit.
    AnimatedVisibility(
        visibleState = transition,
        enter = motion.enterTransition(gameMenuSideIsRight()),
        exit = motion.exitTransition(gameMenuSideIsRight()),
        modifier = modifier
    ) {
        content(menuState)
    }
}
