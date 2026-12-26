// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.compose.ui.platform.LocalDensity
import com.sbro.emucorer.core.inOwnSize
import com.sbro.emucorer.core.ownSizeDensity
import androidx.compose.runtime.CompositionLocalProvider
import android.app.Activity
import android.content.pm.ActivityInfo
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.asPaddingValues
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawing
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.State
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalLayoutDirection
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.LayoutDirection
import androidx.compose.ui.unit.dp
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import com.sbro.emucorer.MainActivity
import com.sbro.emucorer.data.CustomTouchControlLibrary
import com.sbro.emucorer.data.OverlayControlLayout
import kotlinx.coroutines.delay

@Composable
fun ControlsEditorScreen(
    state: ControlsEditorState,
    onBackClick: () -> Unit,
    subtitle: String? = null,
    manageActivityOrientation: Boolean = true,
    overlayLeftSafeInset: Dp? = null,
    overlayRightSafeInset: Dp? = null,
    overlayTopSafeInset: Dp? = null,
    overlayBottomSafeInset: Dp? = null,
    onUpdateControlOffset: (String, Pair<Float, Float>) -> Unit,
    onUpdateControlOffsets: (Map<String, Pair<Float, Float>>) -> Unit,
    onUpdateControlScale: (String, Int) -> Unit,
    onUpdateControlWidthScale: (String, Int) -> Unit,
    onUpdateControlOpacity: (String, Int) -> Unit,
    onUpdateControlCombo: (String, String?) -> Unit = { _, _ -> },
    onSetControlVisible: (String, Boolean) -> Unit,
    onSetStickSurfaceMode: (String, Boolean) -> Unit,
    onResetLayout: () -> Unit,
    onCustomControlsChange: (CustomTouchControlLibrary) -> Unit = {},
    /**
     * Replaces the whole layout (standard overlay + custom buttons) in one step. Enables undo/redo
     * and saved layouts; hosts that cannot replace a layout atomically leave it null.
     */
    onRestoreLayout: ((Map<String, OverlayControlLayout>, CustomTouchControlLibrary) -> Unit)? = null
) {
    val host = rememberUpdatedState(
        ControlsEditorHost(
            onUpdateControlOffset = onUpdateControlOffset,
            onUpdateControlOffsets = onUpdateControlOffsets,
            onUpdateControlScale = onUpdateControlScale,
            onUpdateControlWidthScale = onUpdateControlWidthScale,
            onUpdateControlOpacity = onUpdateControlOpacity,
            onUpdateControlCombo = onUpdateControlCombo,
            onSetControlVisible = onSetControlVisible,
            onSetStickSurfaceMode = onSetStickSurfaceMode,
            onResetLayout = onResetLayout,
            onCustomControlsChange = onCustomControlsChange,
            onRestoreLayout = onRestoreLayout
        )
    )
    val model = rememberControlsEditorModel(state, host)

    BackHandler(onBack = onBackClick)
    if (manageActivityOrientation) LandscapeWithoutSystemBars()

    // The editor's own panels sit over the game, so they keep a fixed dark scheme; its menus and dialogs
    // use the app theme's colours like every other dialog (see AppThemed).
    ControlsEditorTheme {
        Box(modifier = Modifier.fillMaxSize()) {
            Box(
                modifier = Modifier
                    .fillMaxSize()
                    .background(Color.Black.copy(alpha = 0.34f))
            )
            val insets = editorInsets(
                left = overlayLeftSafeInset,
                right = overlayRightSafeInset,
                top = overlayTopSafeInset,
                bottom = overlayBottomSafeInset
            )
            // As large as in the game, whatever the scale of the interface.
            CompositionLocalProvider(LocalLayoutDirection provides LayoutDirection.Ltr, LocalDensity provides ownSizeDensity()) {
                ControlsEditorPreview(
                    model = model,
                    insets = OverlaySafeInsets(
                        left = insets.left.inOwnSize(),
                        right = insets.right.inOwnSize(),
                        top = insets.top.inOwnSize(),
                        bottom = insets.bottom.inOwnSize()
                    )
                )
            }
            Column(
                modifier = Modifier
                    .align(Alignment.TopCenter)
                    .padding(top = 6.dp),
                horizontalAlignment = Alignment.CenterHorizontally
            ) {
                ControlsEditorToolbar(model = model, subtitle = subtitle, onDone = onBackClick)
                SelectedControlPanel(model)
            }
        }
        ControlsEditorDialogs(model)
    }
}

@Composable
private fun rememberControlsEditorModel(
    state: ControlsEditorState,
    host: State<ControlsEditorHost>
): ControlsEditorModel {
    val currentState = rememberUpdatedState(state)
    val selectedId = rememberSaveable { mutableStateOf<String?>(null) }
    val showGrid = rememberSaveable { mutableStateOf(false) }
    val snapToGrid = rememberSaveable { mutableStateOf(false) }
    val model = remember { ControlsEditorModel(currentState, host, selectedId, showGrid, snapToGrid) }

    LaunchedEffect(state.controlLayouts) { model.acceptControlLayouts(state.controlLayouts) }
    LaunchedEffect(state.customControls) { model.acceptCustomControls(state.customControls) }
    LaunchedEffect(state.controlLayouts, state.customControls) {
        delay(EditorLayoutHistory.SETTLE_MILLIS)
        model.history.settle(EditorLayoutSnapshot(state.controlLayouts, state.customControls.sanitized()))
    }
    return model
}

@Composable
private fun editorInsets(left: Dp?, right: Dp?, top: Dp?, bottom: Dp?): OverlaySafeInsets {
    val safeDrawing = WindowInsets.safeDrawing.asPaddingValues()
    return OverlaySafeInsets(
        left = left ?: safeDrawing.calculateLeftPadding(LayoutDirection.Ltr),
        right = right ?: safeDrawing.calculateRightPadding(LayoutDirection.Ltr),
        top = top ?: safeDrawing.calculateTopPadding(),
        bottom = bottom ?: safeDrawing.calculateBottomPadding()
    )
}

private const val EDITOR_ORIENTATION = "controls_editor"

/**
 * The standalone editor must lay controls out on the same canvas as the game,
 * which runs with the system bars hidden. With the navigation bar showing, its
 * inset pulled right-anchored controls (R1/R2, action pad) inward while
 * left-anchored ones kept their place, so a layout arranged here came out
 * differently in game (e.g. L moved next to R overlapped it in the editor).
 */
@Composable
private fun LandscapeWithoutSystemBars() {
    val activity = LocalContext.current as? Activity ?: return
    DisposableEffect(activity) {
        val controller = activity.window?.let { WindowCompat.getInsetsController(it, it.decorView) }
        controller?.systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        controller?.hide(WindowInsetsCompat.Type.systemBars())
        // Through the activity's stack: the screen that follows (the PS1 shell, a game) asks for its own
        // orientation before this one is gone, and putting the old value back here undid it.
        val host = activity as? MainActivity
        host?.setOrientationOverride(EDITOR_ORIENTATION, ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE)
        onDispose {
            // The app shell keeps the status bar hidden and the navigation bar shown.
            controller?.show(WindowInsetsCompat.Type.navigationBars())
            host?.clearOrientationOverrideDeferred(EDITOR_ORIENTATION)
        }
    }
}
