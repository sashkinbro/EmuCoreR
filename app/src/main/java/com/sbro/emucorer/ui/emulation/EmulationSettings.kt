// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import com.sbro.emucorer.core.AudioDefaults
import com.sbro.emucorer.core.EmulatorBridge
import com.sbro.emucorer.core.normalizeUpscale
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.CustomTouchControl
import com.sbro.emucorer.data.CustomTouchControlLibrary
import com.sbro.emucorer.data.DisplayCrop
import com.sbro.emucorer.data.KeyboardMouseSettings
import com.sbro.emucorer.data.OverlayControlLayout
import com.sbro.emucorer.data.PerGameInterfaceSettings
import com.sbro.emucorer.data.overlayControlActionId
import com.sbro.emucorer.data.toggleStick
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.getAndUpdate
import kotlinx.coroutines.launch

/**
 * Everything the player can change while playing. Each change is shown at once; the core and the
 * files get it in the background, in the order the changes were made.
 */
internal class EmulationSettings(
    private val scope: CoroutineScope,
    private val state: MutableStateFlow<EmulationUiState>,
    private val keeper: SessionSettingsKeeper,
    private val game: () -> PlayedGame,
    /** Gives the core the cheats and patches that are on now. */
    private val syncCheats: suspend () -> Unit,
    /** The core may run the game in a new session now, which has no achievements yet. */
    private val onSessionReplaced: () -> Unit
) {
    /** [core] tells the running game about the change. */
    private fun change(
        saveGlobal: suspend AppPreferences.() -> Unit = {},
        core: (suspend () -> Unit)? = null,
        transform: (EmulationUiState) -> EmulationUiState
    ) {
        keeper.change(saveGlobal = saveGlobal, transform = transform)
        if (core != null) scope.launch {
            core()
            EmulationCrashContext.update(state.value, game())
        }
    }

    private fun changeInterface(
        key: String,
        saveGlobal: suspend AppPreferences.() -> Unit,
        transform: (PerGameInterfaceSettings) -> PerGameInterfaceSettings
    ) = keeper.changeInterface(key, saveGlobal, transform)

    // region Picture

    fun setRenderer(renderer: Int) {
        // Not shown before it happened: the session starts anew, and that can fail.
        scope.launch {
            val switched = EmulatorBridge.setRenderer(renderer)
            // Also when it failed and the game went back to the old one: the new session starts without the
            // achievements and cheats of the game.
            onSessionReplaced()
            syncCheats()
            if (!switched) return@launch
            change({ setRenderer(renderer) }) { it.copy(renderer = renderer) }
            EmulationCrashContext.update(state.value, game())
        }
    }

    fun setUpscale(upscale: Float) {
        val value = normalizeUpscale(upscale)
        change({ setUpscaleMultiplier(value) }, { EmulatorBridge.setUpscaleMultiplier(value) }) { it.copy(upscale = value) }
    }

    fun setAspectRatio(value: Int) =
        change(
            saveGlobal = { setAspectRatio(value) },
            core = {
                EmulatorBridge.setAspectRatio(value)
                // The patches for a wide picture depend on it.
                if (state.value.widescreenPatches) syncCheats()
            }
        ) { it.copy(aspectRatio = value) }

    fun setDisplayCrop(value: DisplayCrop) {
        val crop = value.sanitized()
        change({ setDisplayCrop(crop) }, { EmulatorBridge.setDisplayCrop(crop) }) { it.copy(displayCrop = crop) }
    }

    fun setWidescreenPatches(enabled: Boolean) = change(
        saveGlobal = { setEnableWidescreenPatches(enabled) },
        core = {
            EmulatorBridge.setSetting("EmuCore", "EnableWideScreenPatches", enabled.toString())
            syncCheats()
        }
    ) { it.copy(widescreenPatches = enabled) }

    fun toggleFps() {
        val show = !state.value.showFps
        change({ setShowFps(show) }) { it.copy(showFps = show) }
    }

    fun setFpsOverlayMode(mode: Int) = change({ setFpsOverlayMode(mode) }) { it.copy(fpsOverlayMode = mode) }

    fun setFpsOverlayCorner(corner: Int) =
        changeInterface("fpsOverlayCorner", { setFpsOverlayCorner(corner) }) { it.copy(fpsOverlayCorner = corner) }

    fun setFpsOverlayScale(scale: Int) =
        changeInterface("fpsOverlayScale", { setFpsOverlayScale(scale) }) { it.copy(fpsOverlayScale = scale) }

    fun setFpsOverlayMetrics(metrics: Int) =
        changeInterface("fpsOverlayMetrics", { setFpsOverlayMetrics(metrics) }) { it.copy(fpsOverlayMetrics = metrics) }

    // endregion

    // region Speed, sound and the core

    fun setFrameSkip(value: Int) =
        change({ setFrameSkip(value) }, { EmulatorBridge.setFrameSkip(value) }) { it.copy(frameSkip = value) }

    fun toggleFrameLimit() = setFrameLimitEnabled(!state.value.frameLimitEnabled)

    fun setFrameLimitEnabled(enabled: Boolean) =
        change({ setFrameLimitEnabled(enabled) }, { EmulatorBridge.setFrameLimitEnabled(enabled) }) {
            it.copy(frameLimitEnabled = enabled, fastForwardLatched = false)
        }

    /**
     * Turbo from the quick dock (a toggle) or the Select hotkey (while held): the speed limit is
     * lifted for this session only and the saved frame-limit choice comes back when it ends.
     */
    fun setFastForward(on: Boolean) {
        val before = state.getAndUpdate { if (on && !it.isRunning) it else it.copy(fastForwardLatched = on) }
        if (before.fastForwardLatched == on || (on && !before.isRunning)) return
        scope.launch { EmulatorBridge.setFrameLimitEnabled(!on && state.value.frameLimitEnabled) }
    }

    fun setTargetFps(value: Int) {
        val fps = if (value <= 0) 0 else value.coerceIn(20, 120)
        change({ setTargetFps(fps) }, { EmulatorBridge.setTargetFps(fps) }) { it.copy(targetFps = fps) }
    }

    fun setAudioVolume(value: Int) {
        val volume = value.coerceIn(AudioDefaults.VOLUME_MIN, AudioDefaults.VOLUME_MAX)
        change({ setAudioVolume(volume) }, { EmulatorBridge.setSetting("Audio/Output", "Volume", volume.toString()) }) {
            it.copy(audioVolume = volume)
        }
    }

    fun setAudioMuted(muted: Boolean) =
        change({ setAudioMuted(muted) }, { EmulatorBridge.setSetting("Audio/Output", "Mute", muted.toString()) }) {
            it.copy(audioMuted = muted)
        }

    /** A core option changed in a game belongs to that game; with only the BIOS running, to the app. */
    fun setCoreOption(key: String, value: String) {
        val inGame = game().key != null
        keeper.changeCoreOption(key, value)
        scope.launch {
            if (inGame) EmulatorBridge.applyCoreOptions(mapOf(key to value)) else EmulatorBridge.setCoreOption(key, value)
        }
    }

    fun setCheatsEnabled(enabled: Boolean) = changeCheatsEnabled(enabled, syncCheats)

    /** The caller gives the core its cheats itself. */
    fun enableCheats() {
        if (!state.value.enableCheats) changeCheatsEnabled(true) {}
    }

    private fun changeCheatsEnabled(enabled: Boolean, sync: suspend () -> Unit) = change(
        saveGlobal = { setEnableCheats(enabled) },
        core = sync
    ) { it.copy(enableCheats = enabled) }

    // endregion

    // region Automatic saves

    fun setAutoSaveEnabled(enabled: Boolean) =
        changeInterface("autoSaveEnabled", { setAutoSaveEnabled(enabled) }) { it.copy(autoSaveEnabled = enabled) }

    fun setAutoSaveIntervalMinutes(value: Int) {
        val minutes = value.coerceIn(1, 999)
        changeInterface("autoSaveIntervalMinutes", { setAutoSaveIntervalMinutes(minutes) }) {
            it.copy(autoSaveIntervalMinutes = minutes)
        }
    }

    // These two exist only for a game, so there is nothing to save for the app.
    fun setAutoSaveOnExit(enabled: Boolean) = change { it.copy(autoSaveOnExit = enabled) }
    fun setAutoLoadOnStart(enabled: Boolean) = change { it.copy(autoLoadOnStart = enabled) }

    // endregion

    // region On-screen controls

    fun toggleControls() {
        val show = !state.value.controlsVisible
        changeInterface("overlayShow", { setOverlayShow(show) }) { it.copy(overlayShow = show) }
    }

    fun setOverlayScale(value: Int) =
        changeInterface("overlayScale", { setOverlayScale(value) }) { it.copy(overlayScale = value.coerceIn(50, 150)) }

    fun setOverlayOpacity(value: Int) {
        val opacity = value.coerceIn(AppPreferences.OVERLAY_OPACITY_MIN, AppPreferences.OVERLAY_OPACITY_MAX)
        changeInterface("overlayOpacity", { setOverlayOpacity(opacity) }) { it.copy(overlayOpacity = opacity) }
    }

    fun setHideOverlayOnGamepad(enabled: Boolean) =
        changeInterface("hideOverlayOnGamepad", { setHideOverlayOnGamepad(enabled) }) { it.copy(hideOverlayOnGamepad = enabled) }

    fun setKeepScreenOn(enabled: Boolean) =
        changeInterface("keepScreenOn", { setKeepScreenOn(enabled) }) { it.copy(keepScreenOn = enabled) }

    fun setLeftStickSensitivity(value: Int) {
        val percent = value.coerceIn(50, 200)
        changeInterface("leftStickSensitivity", { setLeftStickSensitivity(percent) }) { it.copy(leftStickSensitivity = percent) }
    }

    fun setRightStickSensitivity(value: Int) {
        val percent = value.coerceIn(50, 200)
        changeInterface("rightStickSensitivity", { setRightStickSensitivity(percent) }) { it.copy(rightStickSensitivity = percent) }
    }

    fun setInvertLeftStick(enabled: Boolean) =
        changeInterface("invertLeftStick", { setInvertLeftStick(enabled) }) { it.copy(invertLeftStick = enabled) }

    fun setInvertRightStick(enabled: Boolean) =
        changeInterface("invertRightStick", { setInvertRightStick(enabled) }) { it.copy(invertRightStick = enabled) }

    fun setInvertLeftStickHorizontal(enabled: Boolean) =
        changeInterface("invertLeftStickHorizontal", { setInvertLeftStickHorizontal(enabled) }) {
            it.copy(invertLeftStickHorizontal = enabled)
        }

    fun setInvertRightStickHorizontal(enabled: Boolean) =
        changeInterface("invertRightStickHorizontal", { setInvertRightStickHorizontal(enabled) }) {
            it.copy(invertRightStickHorizontal = enabled)
        }

    fun setTouchscreenRightStick(enabled: Boolean) =
        change({ setTouchscreenRightStick(enabled) }) { it.copy(touchscreenRightStick = enabled) }

    fun setTouchscreenRightStickSensitivity(value: Int) {
        val percent = value.coerceTouchscreenSensitivity()
        change({ setTouchscreenRightStickSensitivity(percent) }) { it.copy(touchscreenRightStickSensitivity = percent) }
    }

    fun setTouchscreenLeftStick(enabled: Boolean) =
        change({ setTouchscreenLeftStick(enabled) }) { it.copy(touchscreenLeftStick = enabled) }

    fun setTouchscreenLeftStickSensitivity(value: Int) {
        val percent = value.coerceTouchscreenSensitivity()
        change({ setTouchscreenLeftStickSensitivity(percent) }) { it.copy(touchscreenLeftStickSensitivity = percent) }
    }

    private fun Int.coerceTouchscreenSensitivity(): Int = coerceIn(
        AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MIN,
        AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MAX
    )

    // endregion

    // region The layout of the on-screen controls

    private inline fun changeControls(
        ids: Collection<String>,
        crossinline transform: OverlayControlLayout.(id: String) -> OverlayControlLayout
    ) = keeper.changeLayout { current ->
        val defaults = AppPreferences.defaultOverlayControlLayouts(current.stickScale)
        val changed = ids.associateWith { id ->
            (current.controlLayouts[id] ?: defaults[id] ?: OverlayControlLayout()).transform(id)
        }
        current.copy(controlLayouts = current.controlLayouts + changed)
    }

    fun setStickScale(value: Int) {
        val scale = value.coerceControlScale()
        keeper.changeLayout { current ->
            current.copy(
                stickScale = scale,
                controlLayouts = current.controlLayouts.mapValues { (id, layout) ->
                    if (id in STICK_IDS) layout.copy(scale = scale) else layout
                }
            )
        }
    }

    fun setControlOffset(id: String, offset: Pair<Float, Float>) = setControlOffsets(mapOf(id to offset))

    fun setControlOffsets(offsets: Map<String, Pair<Float, Float>>) {
        if (offsets.isNotEmpty()) changeControls(offsets.keys) { id -> copy(offset = offsets.getValue(id)) }
    }

    fun setControlScale(id: String, scale: Int) = changeControls(listOf(id)) { copy(scale = scale.coerceControlScale()) }

    fun setControlWidthScale(id: String, widthScale: Int) =
        changeControls(listOf(id)) { copy(widthScale = widthScale.coerceIn(100, 240)) }

    fun setControlOpacity(id: String, opacity: Int) = changeControls(listOf(id)) {
        copy(opacity = opacity.coerceIn(AppPreferences.OVERLAY_CONTROL_OPACITY_MIN, AppPreferences.OVERLAY_CONTROL_OPACITY_MAX))
    }

    /** A second action pressed together with the control's own. */
    fun setControlCombo(id: String, secondaryActionId: String?) = changeControls(listOf(id)) {
        copy(
            secondaryActionId = secondaryActionId
                ?.takeIf { it in CustomTouchControl.ALLOWED_ACTION_IDS && it != overlayControlActionId(id) }
        )
    }

    fun setControlVisible(id: String, visible: Boolean) = changeControls(listOf(id)) { copy(visible = visible) }

    fun setStickSurfaceMode(id: String, enabled: Boolean) {
        if (id in STICK_IDS) changeControls(listOf(id)) { copy(surfaceOnly = enabled) }
    }

    /** Swaps the stick with its own D-pad, which has the same place. The main D-pad stays as it is. */
    fun toggleLeftInputMode() {
        // The port stays a DualShock: as a digital pad it couldn't vibrate.
        EmulatorBridge.setPadAnalogMode(0, true)
        keeper.changeLayout {
            it.copy(controlLayouts = it.toTouchControlsLayout().toggleStick(AppPreferences.DEFAULT_STICK_TOGGLE_TARGET).controlLayouts)
        }
    }

    /** The whole layout at once: undo and redo in the editor, and saved layouts. */
    fun restoreLayout(layouts: Map<String, OverlayControlLayout>, library: CustomTouchControlLibrary) {
        keeper.changeLayout { it.copy(controlLayouts = layouts) }
        if (library.sanitized() != state.value.customTouchControls) keeper.changeCustomControls(library)
    }

    fun resetLayout() = keeper.resetLayout()

    fun setCustomControls(library: CustomTouchControlLibrary) = keeper.changeCustomControls(library)

    private fun Int.coerceControlScale(): Int =
        coerceIn(AppPreferences.OVERLAY_CONTROL_SCALE_MIN, AppPreferences.OVERLAY_CONTROL_SCALE_MAX)

    // endregion

    // region Gamepads, keyboard and mouse. The gamepad gets these from the state, see EmulationViewModel.

    fun setGamepadStickDeadzone(value: Int) {
        val percent = value.coerceIn(0, 35)
        change({ setGamepadStickDeadzone(percent) }) { it.copy(gamepadStickDeadzone = percent) }
    }

    fun setGamepadLeftStickSensitivity(value: Int) {
        val percent = value.coerceIn(50, 200)
        change({ setGamepadLeftStickSensitivity(percent) }) { it.copy(gamepadLeftStickSensitivity = percent) }
    }

    fun setGamepadRightStickSensitivity(value: Int) {
        val percent = value.coerceIn(50, 200)
        change({ setGamepadRightStickSensitivity(percent) }) { it.copy(gamepadRightStickSensitivity = percent) }
    }

    fun setGamepadLeftStickNegativeDeadzone(value: Int) {
        val percent = value.coerceIn(0, AppPreferences.GAMEPAD_STICK_NEGATIVE_DEADZONE_MAX)
        change({ setGamepadLeftStickNegativeDeadzone(percent) }) { it.copy(gamepadLeftStickNegativeDeadzone = percent) }
    }

    fun setGamepadRightStickNegativeDeadzone(value: Int) {
        val percent = value.coerceIn(0, AppPreferences.GAMEPAD_STICK_NEGATIVE_DEADZONE_MAX)
        change({ setGamepadRightStickNegativeDeadzone(percent) }) { it.copy(gamepadRightStickNegativeDeadzone = percent) }
    }

    fun setGamepadLeftStickAntiDeadzone(value: Int) {
        val percent = value.coerceIn(0, AppPreferences.GAMEPAD_STICK_ANTI_DEADZONE_MAX)
        change({ setGamepadLeftStickAntiDeadzone(percent) }) { it.copy(gamepadLeftStickAntiDeadzone = percent) }
    }

    fun setGamepadRightStickAntiDeadzone(value: Int) {
        val percent = value.coerceIn(0, AppPreferences.GAMEPAD_STICK_ANTI_DEADZONE_MAX)
        change({ setGamepadRightStickAntiDeadzone(percent) }) { it.copy(gamepadRightStickAntiDeadzone = percent) }
    }

    fun setGamepadLeftStickCurve(value: Int) {
        val percent = value.coerceIn(AppPreferences.GAMEPAD_STICK_CURVE_MIN, AppPreferences.GAMEPAD_STICK_CURVE_MAX)
        change({ setGamepadLeftStickCurve(percent) }) { it.copy(gamepadLeftStickCurve = percent) }
    }

    fun setGamepadRightStickCurve(value: Int) {
        val percent = value.coerceIn(AppPreferences.GAMEPAD_STICK_CURVE_MIN, AppPreferences.GAMEPAD_STICK_CURVE_MAX)
        change({ setGamepadRightStickCurve(percent) }) { it.copy(gamepadRightStickCurve = percent) }
    }

    fun setGamepadRightStickUpToR2(enabled: Boolean) =
        change({ setGamepadRightStickUpToR2(enabled) }) { it.copy(gamepadRightStickUpToR2 = enabled) }

    fun setGamepadRightStickDownToL2(enabled: Boolean) =
        change({ setGamepadRightStickDownToL2(enabled) }) { it.copy(gamepadRightStickDownToL2 = enabled) }

    /** The buttons of this game. Without a game the screen changes those of the app itself. */
    fun changeGamepadBindings(padIndex: Int, transform: (Map<String, Int>) -> Map<String, Int>) {
        if (game().key == null) return
        change { current ->
            val pad = transform(current.gamepadBindingsByPad[padIndex].orEmpty())
            current.copy(
                gamepadBindingsByPad = if (pad.isEmpty()) current.gamepadBindingsByPad - padIndex
                else current.gamepadBindingsByPad + (padIndex to pad)
            )
        }
    }

    fun setKeyboardMouse(settings: KeyboardMouseSettings?) = keeper.changeKeyboardMouse(settings)

    // endregion

    private companion object {
        val STICK_IDS = setOf("left_stick", "right_stick")
    }
}
