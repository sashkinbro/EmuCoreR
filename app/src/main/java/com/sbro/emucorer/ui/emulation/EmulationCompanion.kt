package com.sbro.emucorer.ui.emulation

import android.view.Display
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import com.sbro.emucorer.R
import com.sbro.emucorer.core.EmulatorBridge
import com.sbro.emucorer.data.CompanionDisplayMode
import com.sbro.emucorer.data.CompanionDisplaySettings
import com.sbro.emucorer.ui.common.AppliedControlSkin
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.withContext
import kotlin.time.Duration.Companion.milliseconds

/** The second display of the session: what it shows and what can be done there. */
@Composable
internal fun EmulationCompanion(
    viewModel: EmulationViewModel,
    state: EmulationUiState,
    session: SecondaryDisplaySession,
    display: Display?,
    companionSettings: CompanionDisplaySettings,
    padIndex: Int,
    skin: AppliedControlSkin,
    feel: TouchStickFeel,
    actions: GameMenuActions,
    onSwapScreens: (() -> Unit)?
) {
    MoveToSecondDisplay(state.isRunning, session, display, companionSettings.startOnSecondDisplay)
    val connected = display != null
    val analog = connected && padAnalogMode(
        // Only these panels look different for a game that reads the digital pad.
        watch = state.isRunning && !state.isPaused &&
            (companionSettings.mode == CompanionDisplayMode.Gamepad || companionSettings.mode == CompanionDisplayMode.Touchpad),
        padIndex = padIndex
    )
    // Both change every second, so without a second display nothing listens to them.
    val nothing = remember { MutableStateFlow(PerformanceReadout()) }
    val noTime = remember { MutableStateFlow(0L) }
    val performance by (if (connected) viewModel.performance else nothing).collectAsState()
    val played by (if (connected) viewModel.activePlayTimeMs else noTime).collectAsState()
    val slots by viewModel.saveSlots.collectAsState()
    val pad by rememberUpdatedState(padIndex)
    val canSave = !state.isActionInProgress

    val measured = performance.vps.replace(',', '.').toFloatOrNull()?.let { it > 0f } == true

    SecondDisplayHost(
        session = session,
        active = state.isRunning,
        game = CompanionGame(
            title = state.currentGameTitle.ifBlank { state.currentGameSubtitle },
            artwork = state.currentGameCoverPath,
            paused = state.isPaused,
            timePlayed = stringResource(R.string.emulation_play_time_badge, formatPlayTime(played)),
            // A still picture has no new ones, which is not the same as no numbers yet.
            fps = performance.fps.takeIf { measured },
            vps = performance.vps.takeIf { measured },
            speedPercent = performance.speedPercent.toInt(),
            slot = state.currentSlot
        ),
        actions = CompanionActions(
            pause = actions.togglePause,
            openMenu = actions.toggleMenu,
            exit = actions.exit,
            save = actions.save.takeIf { canSave },
            load = actions.load.takeIf { canSave },
            toggleControls = actions.toggleControls,
            controlsVisible = state.controlsVisible,
            changeSlot = viewModel::setSlot,
            toggleSound = { viewModel.settings.setAudioMuted(!state.audioMuted) },
            audioMuted = state.audioMuted,
            toggleSpeed = viewModel.settings::toggleFrameLimit,
            speedLimited = state.frameLimitEnabled,
            swapScreens = onSwapScreens
        ),
        onPerformanceRequested = viewModel::setCompanionPerformanceRequested,
        input = CompanionInput(
            rightStick = { x, y ->
                updateRightAnalogStick(x, y) { key, range, pressed -> viewModel.onPadInput(pad, key, range, pressed) }
            },
            padKey = { key, pressed -> viewModel.onPadInput(pad, key, 0, pressed) },
            analog = analog,
            loadSlots = viewModel::companionSaveSlots,
            selectSlot = viewModel::setSlot,
            save = viewModel::quickSave.takeIf { canSave },
            load = viewModel::quickLoad.takeIf { canSave },
            slotsRevision = slots.current.modified
        ),
        gamepad = {
            if (skin.loaded) TouchPadLook(skin.bitmaps, feel) {
                LocalMultiplayerTouchZone(
                    modifier = Modifier.fillMaxSize(),
                    padIndex = pad,
                    uiState = state,
                    scaleFactor = state.overlayScale / 100f,
                    alpha = { 1f },
                    onToggleLeftInputMode = viewModel.settings::toggleLeftInputMode,
                    onPadInput = viewModel::onPadInput,
                    showPlayerLabel = false,
                    // A game for the digital pad has no sticks: show the D-pad and no L3/R3.
                    controlLayouts = if (analog) state.controlLayouts
                    else remember(state.controlLayouts, state.stickScale) { digitalPadLayouts(state.controlLayouts, state.stickScale) }
                )
            }
        }
    )
}

/** "Start games on the second display": moves the game over once, when its surface first exists. */
@Composable
private fun MoveToSecondDisplay(running: Boolean, session: SecondaryDisplaySession, display: Display?, wanted: Boolean) {
    var moved by remember(session) { mutableStateOf(false) }
    val ready = running && wanted && session.gameplaySurface != null
    LaunchedEffect(session, display?.displayId, ready) {
        if (display != null && ready && !moved) {
            moved = true
            session.requestedDisplayId = display.displayId
        }
    }
}

/** Whether the game reads the pad as an analog one. It can change its mind at any time. */
@Composable
private fun padAnalogMode(watch: Boolean, padIndex: Int): Boolean {
    var analog by remember { mutableStateOf(true) }
    LaunchedEffect(watch, padIndex) {
        while (watch) {
            // The core answers between two frames; the main thread must not wait for that.
            withContext(Dispatchers.Default) { EmulatorBridge.isPadAnalogActive(padIndex) }?.let { analog = it }
            delay(1_000.milliseconds)
        }
    }
    return analog
}
