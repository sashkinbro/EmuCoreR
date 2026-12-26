// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import android.app.Activity
import android.content.pm.ActivityInfo
import android.widget.Toast
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.areNavigationBarsVisible
import androidx.compose.foundation.layout.areStatusBarsVisible
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.State
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.res.stringResource
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleEventObserver
import androidx.lifecycle.compose.LocalLifecycleOwner
import com.sbro.emucorer.MainActivity
import com.sbro.emucorer.R
import com.sbro.emucorer.core.AndroidGyroscopeInput
import com.sbro.emucorer.core.EmulatorBridge
import com.sbro.emucorer.core.LocalTvUiEnvironment
import com.sbro.emucorer.core.NativeApp
import com.sbro.emucorer.data.AppPreferences
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.withContext
import java.util.Locale
import kotlin.time.Duration.Companion.milliseconds

private const val ORIENTATION_TOKEN = "emulation"

/**
 * Turns the screen the way games want it and hides the system bars. Returns what puts both back;
 * leaving the game calls it before the navigation, so the next screen starts the right way round.
 */
@OptIn(ExperimentalLayoutApi::class)
@Composable
internal fun rememberGameWindow(preferences: AppPreferences): () -> Unit {
    val activity = LocalContext.current as? Activity
    // The orientation goes through MainActivity's stack: writing requestedOrientation directly lost
    // to the PS1 shell, which releases its own override when it leaves the composition.
    val host = activity as? MainActivity
    val original = remember(activity) { activity?.requestedOrientation ?: ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED }
    var left by remember { mutableStateOf(false) }
    val restore: () -> Unit = remember(activity, original) {
        {
            left = true
            if (host != null) host.clearOrientationOverrideDeferred(ORIENTATION_TOKEN) else activity?.requestedOrientation = original
            activity?.window?.let { window ->
                val bars = WindowCompat.getInsetsController(window, window.decorView)
                bars.show(WindowInsetsCompat.Type.navigationBars())
                bars.hide(WindowInsetsCompat.Type.statusBars())
            }
        }
    }
    val lock by preferences.orientationLock.collectAsState(initial = null)
    val bothWays by preferences.emulationAllowsBothOrientations.collectAsState(initial = null)
    val tv = LocalTvUiEnvironment.current.enabled
    val orientation: Int? = when {
        lock == null || bothWays == null -> null
        tv -> ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE
        lock == AppPreferences.ORIENTATION_LOCK_PORTRAIT -> ActivityInfo.SCREEN_ORIENTATION_PORTRAIT
        lock == AppPreferences.ORIENTATION_LOCK_LANDSCAPE -> ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE
        bothWays == true -> ActivityInfo.SCREEN_ORIENTATION_SENSOR
        else -> ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE
    }
    if (orientation != null) {
        DisposableEffect(activity, original, orientation) {
            if (host != null) host.setOrientationOverride(ORIENTATION_TOKEN, orientation) else activity?.requestedOrientation = orientation
            left = false
            hideSystemBars(activity)
            onDispose { restore() }
        }
    }
    // The screen before the game may show the bars once more while it goes away, as the library does when a shortcut
    // opens a game right at the start.
    val barsVisible = WindowInsets.areNavigationBarsVisible || WindowInsets.areStatusBarsVisible
    LaunchedEffect(barsVisible, left, orientation) {
        if (!barsVisible || left || orientation == null) return@LaunchedEffect
        hideSystemBars(activity)
        delay(700.milliseconds)
        hideSystemBars(activity)
    }
    return restore
}

private fun hideSystemBars(activity: Activity?) {
    val window = activity?.window ?: return
    val bars = WindowCompat.getInsetsController(window, window.decorView)
    bars.systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
    bars.hide(WindowInsetsCompat.Type.systemBars())
}

@Composable
internal fun KeepScreenOn(on: Boolean) {
    val view = LocalView.current
    DisposableEffect(on) {
        val before = view.keepScreenOn
        view.keepScreenOn = on
        onDispose { view.keepScreenOn = before }
    }
}

/** Pauses the game while the app is in the background. */
@Composable
internal fun PauseInBackground(viewModel: EmulationViewModel) {
    val context = LocalContext.current
    val lifecycle = LocalLifecycleOwner.current.lifecycle
    DisposableEffect(lifecycle, viewModel) {
        val observer = LifecycleEventObserver { _, event ->
            when (event) {
                Lifecycle.Event.ON_START, Lifecycle.Event.ON_RESUME -> viewModel.onHostForegrounded()
                Lifecycle.Event.ON_PAUSE, Lifecycle.Event.ON_STOP ->
                    if ((context as? Activity)?.isChangingConfigurations != true) viewModel.onHostBackgrounded()
                else -> Unit
            }
        }
        lifecycle.addObserver(observer)
        onDispose { lifecycle.removeObserver(observer) }
    }
}

/** Aims or steers by tilting the device. */
@Composable
internal fun GyroscopeInput(state: EmulationUiState, padIndex: Int, onPadInput: (Int, Int, Int, Boolean) -> Unit) {
    val context = LocalContext.current
    val lifecycle = LocalLifecycleOwner.current.lifecycle
    val pad by rememberUpdatedState(padIndex)
    val gyroscope = remember(context) {
        AndroidGyroscopeInput(context) { mode, x, y ->
            val send: (Int, Int, Boolean) -> Unit = { key, range, pressed -> onPadInput(pad, key, range, pressed) }
            if (mode == AppPreferences.GYRO_MODE_AIM) updateRightAnalogStick(x, y, onPadInput = send)
            else updateLeftAnalogStick(x, y, onPadInput = send)
        }
    }
    DisposableEffect(
        lifecycle, state.isRunning, state.gyroMode, state.gyroSensitivity, state.gyroSmoothing, state.gyroInvertX, state.gyroInvertY
    ) {
        fun start() {
            if (!state.isRunning || state.gyroMode == AppPreferences.GYRO_MODE_OFF) return
            gyroscope.start(
                mode = state.gyroMode,
                sensitivityPercent = state.gyroSensitivity,
                smoothingPercent = state.gyroSmoothing,
                invertX = state.gyroInvertX,
                invertY = state.gyroInvertY
            )
        }
        val observer = LifecycleEventObserver { _, event ->
            when (event) {
                Lifecycle.Event.ON_RESUME -> start()
                Lifecycle.Event.ON_PAUSE, Lifecycle.Event.ON_STOP -> gyroscope.stop()
                else -> Unit
            }
        }
        lifecycle.addObserver(observer)
        if (lifecycle.currentState.isAtLeast(Lifecycle.State.RESUMED)) start()
        onDispose {
            lifecycle.removeObserver(observer)
            gyroscope.stop()
        }
    }
}

/** Passes the rumble the game asks for to the gamepad or to the device. */
@Composable
internal fun PadRumble(playing: Boolean) {
    LaunchedEffect(playing) {
        if (!playing) return@LaunchedEffect
        try {
            // The core answers between two frames; the main thread must not wait for that.
            withContext(Dispatchers.Default) {
                while (isActive) {
                    for (port in 0..1) {
                        EmulatorBridge.getPadRumble(port)?.let { NativeApp.onPadVibration(port, it[0], it[1]) }
                    }
                    delay(50L)
                }
            }
        } finally {
            NativeApp.onPadVibration(0, 0f, 0f)
            NativeApp.onPadVibration(1, 0f, 0f)
        }
    }
}

/**
 * Says when the game has written a memory card, if the player wants to know, and always when
 * something is wrong with one. Only a running game touches the cards, so nobody asks during a pause.
 */
@Composable
internal fun MemoryCardMessages(preferences: AppPreferences, playing: Boolean) {
    val context = LocalContext.current
    val texts = listOf(
        stringResource(R.string.memory_card_saved),
        stringResource(R.string.memory_card_not_saved),
        stringResource(R.string.memory_card_replaced),
        stringResource(R.string.memory_card_unreadable)
    )
    val sayWhenSaved by preferences.memoryCardNotifications.collectAsState(initial = false)
    LaunchedEffect(playing) {
        while (true) {
            // The first digit is what happened, the rest is the card.
            val event = NativeApp.pollMemoryCardEvent()
            val type = event?.firstOrNull()?.digitToIntOrNull() ?: 0
            val text = texts.getOrNull(type)
            if (event != null && text != null && (type != 0 || sayWhenSaved)) {
                Toast.makeText(
                    context,
                    String.format(Locale.getDefault(), text, event.drop(1).substringAfterLast('/')),
                    if (type == 0) Toast.LENGTH_SHORT else Toast.LENGTH_LONG
                ).show()
            }
            // One look after the game stopped, for what its last frames did.
            if (!playing && event == null) break
            delay(500.milliseconds)
        }
    }
}

/** Where the picture is inside the surface; null until the first frame of this game is drawn. */
@Composable
internal fun rememberPictureBounds(running: Boolean, paused: Boolean): State<FloatArray?> {
    val isPaused by rememberUpdatedState(paused)
    return produceState<FloatArray?>(initialValue = null, running) {
        // After the game the last picture stays until the screen is left; a new game starts from black.
        if (running) value = null
        while (running) {
            val bounds = runCatching { NativeApp.getDisplayDrawRect() }.getOrNull()
                ?.takeIf { it.size >= 4 && it[2] > it[0] && it[3] > it[1] }
            // A new array with the same numbers would build everything around the picture again.
            if (!bounds.contentEquals(value)) value = bounds
            // During a pause only turning the device can change it.
            delay(if (isPaused) 500.milliseconds else 100.milliseconds)
        }
    }
}
