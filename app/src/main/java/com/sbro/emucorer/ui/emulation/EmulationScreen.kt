// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import com.sbro.emucorer.core.inOwnSize
import com.sbro.emucorer.core.ownSizeDensity
import com.sbro.emucorer.ui.common.steadyBarsPadding
import android.app.Activity
import com.sbro.emucorer.ui.common.clickableBackdrop
import android.graphics.PixelFormat
import android.view.MotionEvent
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.widget.Toast
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.animation.core.MutableTransitionState
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.asPaddingValues
import androidx.compose.foundation.layout.displayCutout
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.navigationBars
import androidx.compose.foundation.layout.padding
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.saveable.rememberSaveableStateHolder
import androidx.compose.runtime.setValue
import androidx.compose.runtime.snapshotFlow
import androidx.compose.ui.ExperimentalComposeUiApi
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.pointer.pointerInteropFilter
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.LayoutDirection
import androidx.compose.ui.unit.dp
import androidx.lifecycle.viewmodel.compose.viewModel
import com.sbro.emucorer.R
import com.sbro.emucorer.core.EmulatorBridge
import com.sbro.emucorer.core.GamepadManager
import com.sbro.emucorer.core.LocalTvUiEnvironment
import com.sbro.emucorer.core.UiSoundManager
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.CompanionDisplaySettings
import com.sbro.emucorer.data.GameMenuMotionSpec
import com.sbro.emucorer.data.InputRemapRepository
import com.sbro.emucorer.data.OverlayLayoutSnapshot
import com.sbro.emucorer.data.SettingsSnapshot
import com.sbro.emucorer.ui.common.EmulationSideArtworkOverlay
import com.sbro.emucorer.ui.common.ProvideGamepadMenuAction
import com.sbro.emucorer.ui.common.ProvideGamepadUiNavigation
import com.sbro.emucorer.ui.common.LocalControlSkin
import com.sbro.emucorer.ui.common.rememberAppliedControlSkin
import com.sbro.emucorer.ui.common.rememberDebouncedClick
import com.sbro.emucorer.ui.common.safeLaunch
import com.sbro.emucorer.ui.common.showNoDocumentPickerMessage
import com.sbro.emucorer.ui.settings.ControlsEditorScreen
import com.sbro.emucorer.ui.settings.toControlsEditorState
import com.sbro.emucorer.ui.theme.neon.LocalNeonTheme
import com.sbro.emucorer.ui.theme.neon.NeonCrtOverlay
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.withTimeoutOrNull

private val DISC_IMAGE_TYPES = arrayOf(
    "application/octet-stream",
    "application/x-iso9660-image",
    "application/x-cd-image",
    "application/x-chd",
    "application/gzip",
    "application/zip",
    "application/x-7z-compressed",
    "application/vnd.rar",
    "application/x-rar-compressed"
)

private val ALWAYS_VISIBLE: () -> Float = { 1f }

/** A game on the screen: the picture, the controls over it, messages, the menu and its dialogs. */
@Composable
fun EmulationScreen(
    gamePath: String? = null,
    bootToBios: Boolean = false,
    bootSmokeProbe: Boolean = false,
    saveSlot: Int? = null,
    autotestMode: Boolean = false,
    rendererOverride: Int? = null,
    restoredAfterProcessDeath: Boolean = false,
    launchedFromNativeUi: Boolean = false,
    onExit: (activePlayTimeMs: Long) -> Unit,
    viewModel: EmulationViewModel = viewModel()
) {
    val state by viewModel.uiState.collectAsState()
    val context = LocalContext.current
    val preferences = remember(context) { AppPreferences(context) }
    val defaults by preferences.settingsSnapshot.collectAsState(initial = SettingsSnapshot())
    val layoutDefaults by preferences.overlayLayoutSnapshot.collectAsState(initial = OverlayLayoutSnapshot())
    val companionSettings by preferences.companionDisplaySettings.collectAsState(initial = CompanionDisplaySettings())
    val menuMotion by preferences.gameMenuMotion.collectAsState(initial = GameMenuMotionSpec())
    val controlsFeel by InputRemapRepository.activeFeel.collectAsState()

    // --- the host: window, lifecycle, start and end -------------------------------------------
    val restoreWindow = rememberGameWindow(preferences)
    val navigateAway by rememberUpdatedState(onExit)
    var exiting by remember { mutableStateOf(false) }
    KeepScreenOn(state.keepScreenOn)
    PauseInBackground(viewModel)
    // The activity was recreated, for another language for example: the view model kept the game running.
    val resumed = remember { viewModel.hasGame }
    val processDied = restoredAfterProcessDeath && !resumed
    LaunchedEffect(gamePath, bootToBios, bootSmokeProbe, autotestMode, rendererOverride, processDied) {
        if (processDied || resumed) return@LaunchedEffect
        viewModel.startEmulation(
            path = gamePath,
            slotToLoad = saveSlot,
            bootToBios = bootToBios,
            bootSmokeProbe = bootSmokeProbe,
            autotestMode = autotestMode,
            rendererOverride = rendererOverride
        )
    }
    val sessionLost = stringResource(R.string.emulation_session_restored_unavailable)
    LaunchedEffect(processDied) {
        if (!processDied || exiting) return@LaunchedEffect
        Toast.makeText(context, sessionLost, Toast.LENGTH_LONG).show()
        exiting = true
        completeEmulationExit(0L, restoreWindow, navigateAway)
    }
    DisposableEffect(Unit) {
        onDispose {
            GamepadManager.setEmulationInputEnabled(false)
            if ((context as? Activity)?.isChangingConfigurations != true) viewModel.stopEmulation()
        }
    }

    // --- what the player can open -------------------------------------------------------------
    val dialogs = remember { EmulationDialogs() }
    var editingControls by remember { mutableStateOf(false) }
    var shortcutShown by remember { mutableStateOf(false) }
    LaunchedEffect(state.showMenu) { if (state.showMenu) shortcutShown = false }
    val confirmSaves by rememberUpdatedState(state.confirmSaveLoadActions)
    val toggleMenu = rememberDebouncedClick(onClick = viewModel::toggleMenu)
    val requestExit = rememberDebouncedClick(onClick = { dialogs.open = EmulationDialog.Exit })
    val requestSave = rememberDebouncedClick(onClick = {
        if (confirmSaves) dialogs.open = EmulationDialog.Save else viewModel.quickSave()
    })
    val requestLoad = rememberDebouncedClick(onClick = {
        if (confirmSaves) dialogs.open = EmulationDialog.Load else viewModel.quickLoad()
    })
    val exit = rememberDebouncedClick(onClick = {
        if (exiting) return@rememberDebouncedClick
        exiting = true
        dialogs.close()
        val played = viewModel.activePlayTimeMs.value
        viewModel.stopEmulation(onExit = { completeEmulationExit(played, restoreWindow, navigateAway) })
    })
    val discPicker = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        uri?.let(viewModel::swapDisc)
    }
    val togglePause = rememberDebouncedClick(onClick = viewModel::togglePause)
    val toggleControls = rememberDebouncedClick(onClick = viewModel.settings::toggleControls)
    val requestAutomaticLoad = rememberDebouncedClick(onClick = { dialogs.open = EmulationDialog.LoadAutomatic })
    // The game was running when the guide was asked for: it stops first and goes on afterwards.
    var guideAsked by remember { mutableStateOf(false) }
    val openGuide: () -> Unit = {
        val now = viewModel.uiState.value
        if (now.showMenu || now.isPaused) dialogs.open = EmulationDialog.Guide else if (now.isRunning) guideAsked = true
    }
    val actions = remember(viewModel) {
        GameMenuActions(
            toggleMenu = toggleMenu,
            togglePause = togglePause,
            exit = requestExit,
            openGuide = openGuide,
            swapDisc = { discPicker.safeLaunch(DISC_IMAGE_TYPES) { context.showNoDocumentPickerMessage() } },
            save = requestSave,
            load = requestLoad,
            loadAutomatic = requestAutomaticLoad,
            toggleControls = toggleControls,
            editControls = { editingControls = true },
            mapGamepad = { dialogs.open = EmulationDialog.GamepadMapping },
            setUpKeyboardMouse = { dialogs.open = EmulationDialog.KeyboardMouse }
        )
    }
    PauseWhileEditing(editingControls, state.isPaused, viewModel::togglePause)
    PauseForGuide(guideAsked, dialogs, state.isPaused, onOpened = { guideAsked = false }, viewModel::togglePause)
    BackHandler {
        when (resolveEmulationBackAction(state.backButtonExitsGame)) {
            EmulationBackAction.OpenGameMenu -> toggleMenu()
            EmulationBackAction.RequestExit -> requestExit()
        }
    }

    // --- input --------------------------------------------------------------------------------
    val uiTakesGamepad = state.showMenu || editingControls || dialogs.anyOpen
    LaunchedEffect(uiTakesGamepad) { GamepadManager.setEmulationInputEnabled(!uiTakesGamepad) }
    ProvideGamepadMenuAction(onMenu = toggleMenu)
    ProvideGamepadUiNavigation(
        enabled = uiTakesGamepad,
        onBack = {
            when {
                dialogs.back() -> true
                editingControls -> {
                    editingControls = false
                    true
                }
                state.showMenu -> {
                    toggleMenu()
                    true
                }
                else -> false
            }
        }
    )
    GamepadHotkeys(viewModel, preferences, requestSave = {
        if (confirmSaves) dialogs.open = EmulationDialog.Save else viewModel.quickSave()
    }, requestLoad = {
        if (confirmSaves) dialogs.open = EmulationDialog.Load else viewModel.quickLoad()
    }, openGuide = openGuide)
    val connectedGamepads by GamepadManager.connectedGamepadCountState.collectAsState()
    val gamepadConnected = connectedGamepads > 0
    val freePad = GamepadManager.resolveTouchPadIndex()
    val touchPad = freePad ?: 0
    GyroscopeInput(state, touchPad, viewModel::onPadInput)
    val playing = state.isRunning && !state.isPaused
    PadRumble(playing)
    MemoryCardMessages(preferences, playing)

    // --- the second display -------------------------------------------------------------------
    val secondDisplay = rememberSecondaryDisplay()
    val session = remember(gamePath) { SecondaryDisplaySession() }
    val swapScreens: (() -> Unit)? = secondDisplay?.let { display ->
        { session.requestedDisplayId = if (session.requestedDisplayId == display.displayId) null else display.displayId }
    }
    // While the second display shows the touch gamepad, the controls here step aside unless kept.
    val controlsElsewhere = session.gamepadShown && !companionSettings.keepMainOverlay
    val controlsWanted = !LocalTvUiEnvironment.current.enabled && state.controlsVisible && !controlsElsewhere &&
        (freePad != null || !gamepadConnected || !state.hideOverlayOnGamepad)

    val insets = screenInsets()
    // Kept here, outside of what the menu hides: loading the pictures again took place every time it closed.
    val skin = rememberAppliedControlSkin()
    val feel = rememberTouchStickFeel(preferences)
    val dimming = remember { OverlayDimming() }
    val dimAfter by preferences.overlayAutoDimSeconds.collectAsState(initial = AppPreferences.DEFAULT_OVERLAY_AUTO_DIM_SECONDS)
    val dimTo by preferences.overlayDimOpacity.collectAsState(initial = AppPreferences.DEFAULT_OVERLAY_DIM_OPACITY)
    val dimFactor = dimming.factor(controlsFeel?.autoDimSeconds ?: dimAfter, controlsFeel?.dimOpacity ?: dimTo)
    val menuTransition = remember { MutableTransitionState(false) }
    val covered = state.showMenu || editingControls
    // The controls come back when the menu has slid away, together with the game: building them takes
    // a frame or two, and the animation must not lose those.
    val menuAway = !menuTransition.currentState && menuTransition.isIdle
    // Not before the skin is known: the ordinary controls would show up for a moment.
    val controlsShown = controlsWanted && !covered && menuAway && skin.loaded
    DisposableEffect(freePad, controlsShown) {
        onDispose { if (controlsShown) freePad?.let(EmulatorBridge::resetPadState) }
    }
    val dockTapGuard = remember { QuickDockTapGuard() }

    Box(modifier = Modifier.fillMaxSize().closeQuickDockOnOutsideTap(dockTapGuard)) {
        GamePicture(
            session = session,
            respectCutout = defaults.respectDisplayCutout,
            acceptsTaps = !covered,
            onDoubleTap = { shortcutShown = true }
        )
        EmulationCompanion(
            viewModel, state, session, secondDisplay, companionSettings, touchPad, skin, feel, actions, swapScreens
        )
        val picture by rememberPictureBounds(state.isRunning, state.isPaused)
        // A SurfaceView can keep the last picture of the previous game over a fast restart.
        if (picture == null) Box(Modifier.fillMaxSize().background(Color.Black))
        EmulationSideArtworkOverlay(
            artwork = defaults.emulationSideArtwork,
            revision = defaults.emulationSideArtworkRevision,
            aspectRatioMode = state.aspectRatio,
            nativeDrawRect = picture,
            modifier = Modifier.fillMaxSize(),
            dimPercent = defaults.emulationSideArtworkDim
        )

        if (!editingControls) {
            ConnectedInputs(state, insets)
            MenuShortcut(shortcutShown && !state.showMenu, insets, onHide = { shortcutShown = false }, onOpenMenu = toggleMenu)
            ToastNotice(state.toastMessage?.takeUnless { launchedFromNativeUi && (it == "saved" || it == "loaded") }, insets)
            AchievementBanner(state, insets)
            AchievementIndicators(state, insets)
            LoadingCover(state, quiet = launchedFromNativeUi)
            if (!launchedFromNativeUi) StatusNotice(state)
            PerformanceOverlay(state, viewModel.performance, viewModel::performanceHeader, hidden = state.showMenu, insets = insets)
            val patches by viewModel.activePatchNotice.collectAsState()
            PatchNotice(patches, hidden = state.showMenu, insets = insets)
        }
        GameMenuHandle(
            state = state,
            preferences = preferences,
            hidden = covered || !menuAway,
            dimming = dimming,
            dimFactor = if (controlsWanted) dimFactor else ALWAYS_VISIBLE,
            tapGuard = dockTapGuard,
            actions = actions,
            secondDisplaySession = session,
            onSwapScreens = swapScreens,
            onFastForward = viewModel.settings::setFastForward,
            onRewind = viewModel::setRewinding
        )
        if (!covered) InputAtOnce()
        if (controlsShown) {
            TouchPadLook(skin.bitmaps, feel) {
                EmulationControls(
                    state, touchPad, dimming, dimFactor, insets, viewModel.settings::toggleLeftInputMode, viewModel::onPadInput
                )
            }
        }
        if (!covered) FloatingQuickActions(state, preferences, onSave = requestSave, onLoad = requestLoad)

        if (editingControls) {
            CompositionLocalProvider(LocalControlSkin provides skin.bitmaps) {
                ControlsEditor(state, viewModel.settings, insets, onClose = { editingControls = false })
            }
        }

        val menuShown = state.showMenu && !editingControls
        LaunchedEffect(menuShown) { UiSoundManager.setGameMenuOpen(menuShown) }
        // The menu leaves the composition while it is closed; this keeps its tab and scroll positions.
        val menuPlace = rememberSaveableStateHolder()
        EmulationMenuVisibility(
            uiState = state,
            showControlsEditor = editingControls,
            motion = menuMotion,
            modifier = Modifier.fillMaxHeight(),
            transition = menuTransition
        ) { menuState ->
            menuPlace.SaveableStateProvider("emulation_game_menu") {
                Box(Modifier.fillMaxSize()) {
                    Box(Modifier.matchParentSize().clickableBackdrop(onClick = toggleMenu))
                    GameMenu(
                        viewModel, menuState, actions, defaults, layoutDefaults, gamepadConnected, session, Modifier.fillMaxSize()
                    )
                    if (LocalNeonTheme.current) NeonCrtOverlay()
                }
            }
        }
    }
    EmulationDialogsHost(dialogs, viewModel, state, preferences, gamePath, onExit = exit)
}

/** The game stands still while its controls are being moved around. */
@Composable
private fun PauseWhileEditing(editing: Boolean, paused: Boolean, togglePause: () -> Unit) {
    var resumeAfter by remember { mutableStateOf(false) }
    val isPaused by rememberUpdatedState(paused)
    LaunchedEffect(editing) {
        if (editing && !isPaused) {
            resumeAfter = true
            togglePause()
        } else if (!editing && resumeAfter) {
            resumeAfter = false
            if (isPaused) togglePause()
        }
    }
}

/** The game stands still while its guide is read, and goes on when the guide is closed. */
@Composable
private fun PauseForGuide(
    asked: Boolean,
    dialogs: EmulationDialogs,
    paused: Boolean,
    onOpened: () -> Unit,
    togglePause: () -> Unit
) {
    var resumeAfter by remember { mutableStateOf(false) }
    val isPaused by rememberUpdatedState(paused)
    LaunchedEffect(asked) {
        if (!asked) return@LaunchedEffect
        if (!isPaused) togglePause()
        // Achievements in Hardcore mode may forbid a pause for a while.
        if (withTimeoutOrNull(1_500) { snapshotFlow { isPaused }.first { it } } != null) {
            resumeAfter = true
            dialogs.open = EmulationDialog.Guide
        }
        onOpened()
    }
    val reading = dialogs.open == EmulationDialog.Guide
    LaunchedEffect(reading) {
        if (!reading && resumeAfter) {
            resumeAfter = false
            if (isPaused) togglePause()
        }
    }
}

@Composable
private fun GamepadHotkeys(
    viewModel: EmulationViewModel,
    preferences: AppPreferences,
    requestSave: () -> Unit,
    requestLoad: () -> Unit,
    openGuide: () -> Unit
) {
    val enabled by preferences.gamepadHotkeysEnabled.collectAsState(initial = false)
    val hotkeys by preferences.gamepadHotkeys.collectAsState(initial = AppPreferences.DEFAULT_HOTKEYS)
    LaunchedEffect(enabled, hotkeys) { GamepadManager.setHotkeys(enabled, hotkeys) }
    DisposableEffect(Unit) { onDispose { GamepadManager.setHotkeys(false, emptyMap()) } }
    LaunchedEffect(viewModel) {
        GamepadManager.gamepadShortcutActions.collect { action ->
            when (action.actionId) {
                GamepadManager.ACTION_QUICK_SAVE -> requestSave()
                GamepadManager.ACTION_QUICK_LOAD -> requestLoad()
                GamepadManager.ACTION_PAUSE -> viewModel.togglePause()
                GamepadManager.ACTION_OPEN_MENU -> viewModel.toggleMenu()
                GamepadManager.ACTION_OPEN_GUIDE -> openGuide()
                GamepadManager.ACTION_FAST_FORWARD -> viewModel.settings.setFastForward(true)
                GamepadManager.ACTION_FAST_FORWARD_RELEASE -> viewModel.settings.setFastForward(false)
                GamepadManager.ACTION_REWIND -> viewModel.setRewinding(true)
                GamepadManager.ACTION_REWIND_RELEASE -> viewModel.setRewinding(false)
            }
        }
    }
}

@Composable
private fun screenInsets(): ScreenInsets {
    val cutout = WindowInsets.displayCutout.asPaddingValues()
    val bars = steadyBarsPadding(WindowInsets.navigationBars)
    return ScreenInsets(
        left = maxOf(cutout.calculateLeftPadding(LayoutDirection.Ltr), bars.calculateLeftPadding(LayoutDirection.Ltr)),
        top = maxOf(cutout.calculateTopPadding(), bars.calculateTopPadding()),
        right = maxOf(cutout.calculateRightPadding(LayoutDirection.Ltr), bars.calculateRightPadding(LayoutDirection.Ltr)),
        bottom = maxOf(cutout.calculateBottomPadding(), bars.calculateBottomPadding())
    )
}

/** The surface the core draws to. Only the picture may stay clear of the cutout: everything else always does. */
@OptIn(ExperimentalComposeUiApi::class)
@Composable
private fun GamePicture(
    session: SecondaryDisplaySession,
    respectCutout: Boolean,
    acceptsTaps: Boolean,
    onDoubleTap: () -> Unit
) {
    val generation by EmulatorBridge.presentationSurfaceGeneration.collectAsState()
    val taps = remember { DoubleTapDetector() }
    key(generation) {
        GameplaySurface(
            session = session,
            factory = { context ->
                SurfaceView(context).apply {
                    isClickable = false
                    isFocusable = false
                    isFocusableInTouchMode = false
                    setZOrderOnTop(false)
                    setZOrderMediaOverlay(false)
                    holder.setFormat(PixelFormat.OPAQUE)
                    holder.addCallback(CoreSurfaceCallback(session, generation))
                }
            },
            modifier = Modifier
                .fillMaxSize()
                .padding(if (respectCutout) WindowInsets.displayCutout.asPaddingValues() else PaddingValues(0.dp))
                .pointerInteropFilter { event ->
                    if (acceptsTaps && event.actionMasked == MotionEvent.ACTION_DOWN && taps.isDoubleTap(event)) onDoubleTap()
                    false
                }
        )
    }
}

private class DoubleTapDetector {
    private var time = 0L
    private var x = 0f
    private var y = 0f

    fun isDoubleTap(down: MotionEvent): Boolean {
        val dx = down.x - x
        val dy = down.y - y
        val isDouble = down.eventTime - time in 40L..300L && dx * dx + dy * dy <= 120f * 120f
        // A third tap starts a new pair.
        time = if (isDouble) 0L else down.eventTime
        x = down.x
        y = down.y
        return isDouble
    }
}

private class CoreSurfaceCallback(
    private val session: SecondaryDisplaySession,
    private val generation: Long
) : SurfaceHolder.Callback {
    override fun surfaceCreated(holder: SurfaceHolder) {
        EmulatorBridge.onSurfaceCreated(generation)
    }

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
        EmulatorBridge.onSurfaceChanged(holder.surface, width, height, generation)
    }

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        EmulatorBridge.onSurfaceDestroyed(generation, pauseSession = session.shouldPauseForSurfaceLoss)
    }
}

@Composable
private fun ControlsEditor(state: EmulationUiState, settings: EmulationSettings, insets: ScreenInsets, onClose: () -> Unit) {
    ControlsEditorScreen(
        state = state.toControlsEditorState(),
        onBackClick = onClose,
        manageActivityOrientation = false,
        overlayLeftSafeInset = insets.left,
        overlayRightSafeInset = insets.right,
        overlayTopSafeInset = insets.top,
        overlayBottomSafeInset = insets.bottom,
        onUpdateControlOffset = settings::setControlOffset,
        onUpdateControlOffsets = settings::setControlOffsets,
        onUpdateControlScale = settings::setControlScale,
        onUpdateControlWidthScale = settings::setControlWidthScale,
        onUpdateControlOpacity = settings::setControlOpacity,
        onUpdateControlCombo = settings::setControlCombo,
        onSetControlVisible = settings::setControlVisible,
        onSetStickSurfaceMode = settings::setStickSurfaceMode,
        onResetLayout = settings::resetLayout,
        onCustomControlsChange = settings::setCustomControls,
        onRestoreLayout = settings::restoreLayout
    )
}
