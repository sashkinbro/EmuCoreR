// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import com.sbro.emucorer.ui.settings.touchSettingsShown
import android.widget.Toast
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.SideEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableLongStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.zIndex
import com.sbro.emucorer.R
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.QuickDockActionId
import com.sbro.emucorer.data.QuickDockConfig
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import com.sbro.emucorer.core.MotionKind
import com.sbro.emucorer.core.motionDelay

/** How long the quick actions stay open without being touched. */
private const val QUICK_DOCK_AUTO_CLOSE_MILLIS = 5_000L

/** The handle on the edge of the screen that opens the menu, and the quick actions next to it. */
@Composable
internal fun GameMenuHandle(
    state: EmulationUiState,
    preferences: AppPreferences,
    hidden: Boolean,
    dimming: OverlayDimming,
    dimFactor: () -> Float,
    tapGuard: QuickDockTapGuard,
    actions: GameMenuActions,
    secondDisplaySession: SecondaryDisplaySession,
    onSwapScreens: (() -> Unit)?,
    onFastForward: (Boolean) -> Unit,
    onRewind: (Boolean) -> Unit
) {
    val switchedOn by preferences.gameMenuEdgeHandle.collectAsState(initial = true)
    // The handle is for a finger: on a TV without a touchscreen it would only cover the game.
    val enabled = switchedOn && touchSettingsShown()
    val style by preferences.gameMenuHandleStyle.collectAsState(initial = AppPreferences.GAME_MENU_HANDLE_STYLE_PILL)
    val size by preferences.gameMenuHandleSize.collectAsState(initial = AppPreferences.DEFAULT_GAME_MENU_HANDLE_SIZE)
    val opacity by preferences.gameMenuHandleOpacity.collectAsState(initial = AppPreferences.DEFAULT_GAME_MENU_HANDLE_OPACITY)
    val left by preferences.gameMenuHandleLeft.collectAsState(initial = false)
    val position by preferences.gameMenuHandlePosition.collectAsState(initial = AppPreferences.DEFAULT_GAME_MENU_HANDLE_POSITION)
    val gestures by preferences.gameMenuHandleGestures.collectAsState(initial = AppPreferences.GAME_MENU_HANDLE_GESTURES_TAP_DOCK)
    val skinId by preferences.gameMenuHandleSkin.collectAsState(initial = null)
    val skin = rememberGameMenuHandleSkin(skinId)
    val dockConfig by preferences.quickDockActions.collectAsState(initial = QuickDockConfig.DEFAULT)

    val scope = rememberCoroutineScope()
    var dockOpen by remember { mutableStateOf(false) }
    var dockTouchedAt by remember { mutableLongStateOf(0L) }
    val visible = enabled && !hidden
    SideEffect {
        tapGuard.open = dockOpen
        tapGuard.onClose = { dockOpen = false }
    }
    // It closes by itself a few seconds after the last touch. While the game is paused or
    // rewound it stays, so the button to go on is right where the player left it.
    LaunchedEffect(dockOpen, dockTouchedAt, state.isPaused, state.rewinding) {
        if (dockOpen && !state.isPaused && !state.rewinding) {
            delay(QUICK_DOCK_AUTO_CLOSE_MILLIS)
            dockOpen = false
        }
    }
    LaunchedEffect(visible) { if (!visible) dockOpen = false }
    // No fade of its own: it would be one more layer of the size of the screen, drawn just when the
    // menu slides in or out.
    if (!visible) return

    fun open(target: HandleTarget) = when (target) {
        HandleTarget.MENU -> {
            dockOpen = false
            actions.toggleMenu()
        }
        HandleTarget.DOCK -> {
            dockTouchedAt = System.nanoTime()
            dockOpen = !dockOpen
        }
    }

    val context = LocalContext.current
    val screenshotSaved = stringResource(R.string.game_screenshot_saved)
    val screenshotFailed = stringResource(R.string.game_screenshot_failed)
    fun takeScreenshot() {
        val surface = secondDisplaySession.gameplaySurface
        val title = state.currentGameTitle
        scope.launch {
            // The dock fades first, so the message comes when the panel is gone.
            motionDelay(MotionKind.GAME_MENU, 160)
            val saved = surface != null && captureGameScreenshot(context, surface, title)
            Toast.makeText(context, if (saved) screenshotSaved else screenshotFailed, Toast.LENGTH_SHORT).show()
        }
    }

    // Above the performance numbers (30), below messages and the menu.
    Box(Modifier.fillMaxSize().zIndex(31f)) {
        GameMenuEdgeHandleHost(
            look = GameMenuHandleLook(style = style, sizePercent = size, opacityPercent = opacity, left = left, skin = skin),
            position = position,
            dimFactor = dimFactor,
            contentDescription = stringResource(R.string.game_menu_edge_handle_open),
            onInteraction = dimming::touched,
            onPositionCommit = { fraction -> scope.launch { preferences.setGameMenuHandlePosition(fraction) } },
            onOpen = { open(gameMenuHandlePullTarget(gestures)) },
            onTap = { open(gameMenuHandleTapTarget(gestures)) },
            dockVisible = dockOpen,
            tapGuard = tapGuard,
            dock = {
                val ids = QuickDockConfig.visible(
                    dockConfig,
                    menuReachableOtherwise = gestures != AppPreferences.GAME_MENU_HANDLE_GESTURES_DOCK_ONLY
                ).filter { it != QuickDockActionId.SWAP_SCREENS || onSwapScreens != null }
                GameQuickDock(
                    actions = ids.map { id ->
                        QuickDockAction(
                            icon = quickDockIcon(id, state.isPaused),
                            label = quickDockLabel(id, state.isPaused),
                            enabled = when (id) {
                                QuickDockActionId.SCREENSHOT, QuickDockActionId.GUIDE -> state.isRunning
                                else -> true
                            },
                            active = when (id) {
                                QuickDockActionId.TURBO -> state.fastForwardLatched
                                QuickDockActionId.REWIND -> state.rewinding
                                QuickDockActionId.PAUSE -> state.isPaused
                                QuickDockActionId.CONTROLS -> !state.controlsVisible
                                QuickDockActionId.SWAP_SCREENS -> secondDisplaySession.requestedDisplayId != null
                                else -> false
                            },
                            onClick = {
                                // Actions the player may repeat leave the dock open.
                                when (id) {
                                    QuickDockActionId.SAVE, QuickDockActionId.LOAD,
                                    QuickDockActionId.SCREENSHOT, QuickDockActionId.SWAP_SCREENS,
                                    QuickDockActionId.GUIDE -> dockOpen = false
                                    else -> Unit
                                }
                                when (id) {
                                    QuickDockActionId.SAVE -> actions.save()
                                    QuickDockActionId.LOAD -> actions.load()
                                    QuickDockActionId.TURBO -> onFastForward(!state.fastForwardLatched)
                                    QuickDockActionId.REWIND -> onRewind(!state.rewinding)
                                    QuickDockActionId.SCREENSHOT -> takeScreenshot()
                                    QuickDockActionId.PAUSE -> actions.togglePause()
                                    QuickDockActionId.CONTROLS -> actions.toggleControls()
                                    QuickDockActionId.MENU -> open(HandleTarget.MENU)
                                    QuickDockActionId.SWAP_SCREENS -> onSwapScreens?.invoke()
                                    QuickDockActionId.GUIDE -> actions.openGuide()
                                }
                            }
                        )
                    },
                    onInteraction = {
                        dockTouchedAt = System.nanoTime()
                        dimming.touched()
                    }
                )
            }
        )
    }
}
