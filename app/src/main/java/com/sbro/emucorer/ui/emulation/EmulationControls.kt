// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import com.sbro.emucorer.core.inOwnSize
import com.sbro.emucorer.core.ownSizeDensity
import androidx.compose.ui.platform.LocalDensity
import android.os.Build
import android.view.InputDevice
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.SideEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.platform.LocalLayoutDirection
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.unit.LayoutDirection
import androidx.compose.ui.zIndex
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.InputRemapRepository
import com.sbro.emucorer.data.OverlayControlLayout
import com.sbro.emucorer.ui.common.ControlSkinBitmaps
import com.sbro.emucorer.ui.common.LocalControlSkin

/** The touch controls over the game, for one player or for two. */
@Composable
internal fun EmulationControls(
    state: EmulationUiState,
    padIndex: Int,
    dimming: OverlayDimming,
    dimFactor: () -> Float,
    insets: ScreenInsets,
    onToggleLeftInputMode: () -> Unit,
    onPadInput: (Int, Int, Int, Boolean) -> Unit
) {
    val opacity = state.overlayOpacity / 100f
    val alpha = remember(opacity, dimFactor) { { opacity * dimFactor() } }
    val layer = Modifier.fillMaxSize().zIndex(20f).wakesOverlay(dimming)
    if (state.localMultiplayerMode == AppPreferences.LOCAL_MULTIPLAYER_OFF) {
        OnScreenControls(
            state = state,
            modifier = layer.graphicsLayer { this.alpha = alpha() },
            scaleFactor = state.overlayScale / 100f,
            onToggleLeftInputMode = onToggleLeftInputMode,
            onPadInput = remember(padIndex, onPadInput) { { key, range, pressed -> onPadInput(padIndex, key, range, pressed) } },
            // The controls always avoid the camera cutout and the system bars, whatever the picture does.
            safeInsets = remember(insets) {
                PaddingValues(
                    start = insets.left.inOwnSize(),
                    top = insets.top.inOwnSize(),
                    end = insets.right.inOwnSize(),
                    bottom = insets.bottom.inOwnSize()
                )
            }
        )
    } else {
        LocalMultiplayerTouchControls(
            modifier = layer,
            mode = state.localMultiplayerMode,
            uiState = state,
            scaleFactor = state.overlayScale / 100f,
            alpha = alpha,
            onToggleLeftInputMode = onToggleLeftInputMode,
            onPadInput = onPadInput
        )
    }
}

/**
 * Android keeps touches and the axes of gamepads back until the next frame of the interface. The game
 * takes its input at its own pace, so for it they come as soon as they are reported.
 */
@Composable
internal fun InputAtOnce() {
    val view = LocalView.current
    if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R) return
    DisposableEffect(view) {
        view.requestUnbufferedDispatch(InputDevice.SOURCE_CLASS_POINTER or InputDevice.SOURCE_CLASS_JOYSTICK)
        onDispose { view.requestUnbufferedDispatch(InputDevice.SOURCE_CLASS_NONE) }
    }
}

/** The controls of one pad, set up as [state] says. */
@Composable
internal fun OnScreenControls(
    state: EmulationUiState,
    modifier: Modifier,
    scaleFactor: Float,
    onToggleLeftInputMode: () -> Unit,
    onPadInput: (Int, Int, Boolean) -> Unit,
    controlLayouts: Map<String, OverlayControlLayout> = state.controlLayouts,
    respectSystemInsets: Boolean = true,
    safeInsets: PaddingValues? = null
) = OnScreenControls(
    modifier = modifier,
    scaleFactor = scaleFactor,
    stickScaleFactor = state.stickScale / 100f,
    leftStickSensitivity = state.leftStickSensitivity / 100f,
    rightStickSensitivity = state.rightStickSensitivity / 100f,
    invertLeftStick = state.invertLeftStick,
    invertRightStick = state.invertRightStick,
    invertLeftStickHorizontal = state.invertLeftStickHorizontal,
    invertRightStickHorizontal = state.invertRightStickHorizontal,
    rightStickUpToR2 = state.gamepadRightStickUpToR2,
    rightStickDownToL2 = state.gamepadRightStickDownToL2,
    touchscreenRightStick = state.touchscreenRightStick,
    touchscreenRightStickSensitivity = state.touchscreenRightStickSensitivity / 100f,
    touchscreenLeftStick = state.touchscreenLeftStick,
    touchscreenLeftStickSensitivity = state.touchscreenLeftStickSensitivity / 100f,
    touchHaptics = state.touchHaptics,
    touchHapticsPreset = state.touchHapticsPreset,
    touchHapticsStrength = state.touchHapticsStrength,
    visualStyle = state.touchControlVisualStyle,
    pressEffect = state.touchControlPressEffect,
    customControls = state.customTouchControls.controls,
    dpadOffset = state.dpadOffset,
    lstickOffset = state.lstickOffset,
    rstickOffset = state.rstickOffset,
    actionOffset = state.actionOffset,
    lbtnOffset = state.lbtnOffset,
    rbtnOffset = state.rbtnOffset,
    centerOffset = state.centerOffset,
    controlLayouts = controlLayouts,
    racingMode = state.racingMode,
    stickyButtons = state.stickyButtons,
    onToggleLeftInputMode = onToggleLeftInputMode,
    onPadInput = onPadInput,
    respectSystemInsets = respectSystemInsets,
    safeInsets = safeInsets
)

/**
 * What every touch pad draws with. A gamepad is a thing in the hands: its layout must not be mirrored
 * in Arabic or Persian, and the places that take touches are absolute, so the picture has to be too.
 */
@Composable
internal fun TouchPadLook(skin: ControlSkinBitmaps?, feel: TouchStickFeel, content: @Composable () -> Unit) {
    CompositionLocalProvider(
        LocalLayoutDirection provides LayoutDirection.Ltr,
        // Their layout has its own scale and must not move when the interface gets larger.
        LocalDensity provides ownSizeDensity(),
        LocalControlSkin provides skin,
        LocalTouchStickFeel provides feel,
        content = content
    )
}

/** How the touch sticks behave: the game's own way, or the app's. */
@Composable
internal fun rememberTouchStickFeel(preferences: AppPreferences): TouchStickFeel {
    val ofGame by InputRemapRepository.activeFeel.collectAsState()
    val floatingLeft by preferences.touchStickFloatingLeft.collectAsState(initial = false)
    val floatingRight by preferences.touchStickFloatingRight.collectAsState(initial = false)
    val deadzone by preferences.touchStickDeadzone.collectAsState(initial = AppPreferences.DEFAULT_TOUCH_STICK_DEADZONE)
    val response by preferences.touchStickResponse.collectAsState(initial = AppPreferences.TOUCH_STICK_RESPONSE_LINEAR)
    val snap8 by preferences.touchStickSnap8.collectAsState(initial = false)
    val feel = remember(ofGame, floatingLeft, floatingRight, deadzone, response, snap8) {
        ofGame?.let { TouchStickFeel(it.floatingLeft, it.floatingRight, it.deadzonePercent, it.response, it.snap8) }
            ?: TouchStickFeel(floatingLeft, floatingRight, deadzone, response, snap8)
    }
    SideEffect { TouchStickFeel.current = feel }
    return feel
}
