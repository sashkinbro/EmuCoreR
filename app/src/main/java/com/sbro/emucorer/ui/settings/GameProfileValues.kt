// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.compose.foundation.layout.aspectRatio
import com.sbro.emucorer.data.GameItem
import com.sbro.emucorer.data.PerGameInterfaceSettings
import com.sbro.emucorer.data.PerGameSettings
import com.sbro.emucorer.data.SettingsSnapshot

/** What the game would get from the settings of the app. */
internal fun SettingsSnapshot.toPerGameSettings(game: GameItem): PerGameSettings {
    return PerGameSettings(
        gameKey = game.path,
        gameTitle = game.title,
        gameSerial = game.serial,
        renderer = renderer,
        upscaleMultiplier = upscaleMultiplier,
        aspectRatio = aspectRatio,
        localMultiplayerMode = localMultiplayerMode,
        displayCrop = displayCrop,
        showFps = showFps,
        fpsOverlayMode = fpsOverlayMode,
        racingMode = racingMode,
        stickyButtons = stickyButtons,
        touchscreenRightStick = touchscreenRightStick,
        touchscreenRightStickSensitivity = touchscreenRightStickSensitivity,
        touchscreenLeftStick = touchscreenLeftStick,
        touchscreenLeftStickSensitivity = touchscreenLeftStickSensitivity,
        touchHaptics = touchHaptics,
        touchHapticsPreset = touchHapticsPreset,
        gyroMode = gyroMode,
        gyroSensitivity = gyroSensitivity,
        gyroSmoothing = gyroSmoothing,
        gyroInvertX = gyroInvertX,
        gyroInvertY = gyroInvertY,
        gamepadRightStickUpToR2 = gamepadRightStickUpToR2,
        gamepadRightStickDownToL2 = gamepadRightStickDownToL2,
        gamepadButtonHaptics = gamepadButtonHaptics,
        gamepadStickDeadzone = gamepadStickDeadzone,
        gamepadLeftStickSensitivity = gamepadLeftStickSensitivity,
        gamepadRightStickSensitivity = gamepadRightStickSensitivity,
        gamepadLeftStickNegativeDeadzone = gamepadLeftStickNegativeDeadzone,
        gamepadRightStickNegativeDeadzone = gamepadRightStickNegativeDeadzone,
        gamepadLeftStickAntiDeadzone = gamepadLeftStickAntiDeadzone,
        gamepadRightStickAntiDeadzone = gamepadRightStickAntiDeadzone,
        gamepadLeftStickCurve = gamepadLeftStickCurve,
        gamepadRightStickCurve = gamepadRightStickCurve,
        audioVolume = audioVolume,
        audioMuted = audioMuted,
        audioOutputLatencyMs = audioOutputLatencyMs,
        audioMinimalOutputLatency = audioMinimalOutputLatency,
        autoSaveOnExit = false,
        autoLoadOnStart = false,
        enableFastBoot = enableFastBoot,
        enableCheats = enableCheats,
        frameSkip = frameSkip,
        frameLimitEnabled = frameLimitEnabled,
        targetFps = targetFps,
        textureFiltering = textureFiltering,
        enableWidescreenPatches = enableWidescreenPatches,
        enableIcacheEmulation = enableIcacheEmulation,
        enableCddaAudio = enableCddaAudio,
        multitapMode = multitapMode
    )
}

/** The profile with the values it doesn't own taken from [defaultProfile]. */
internal fun PerGameSettings.resolveAgainst(defaultProfile: PerGameSettings): PerGameSettings {
    // Interface overrides are always sparse, whatever the profile's own providedKeys say.
    val effectiveInterface = interfaceSettings
        ?.resolveAgainst(defaultProfile.interfaceSettings ?: PerGameInterfaceSettings())
        ?: defaultProfile.interfaceSettings
    val keys = providedKeys ?: return copy(interfaceSettings = effectiveInterface, providedKeys = null)
    fun <T> pick(key: String, current: T, fallback: T): T = if (key in keys) current else fallback
    return defaultProfile.copy(
        interfaceSettings = effectiveInterface,
        gameKey = gameKey,
        gameTitle = gameTitle,
        gameSerial = gameSerial,
        memoryCardSlot1 = pick("memoryCardSlot1", memoryCardSlot1, defaultProfile.memoryCardSlot1),
        memoryCardSlot2 = pick("memoryCardSlot2", memoryCardSlot2, defaultProfile.memoryCardSlot2),
        dedicatedMemoryCards = pick(
            "dedicatedMemoryCards",
            dedicatedMemoryCards,
            defaultProfile.dedicatedMemoryCards
        ),
        renderer = pick("renderer", renderer, defaultProfile.renderer),
        upscaleMultiplier = pick("upscaleMultiplier", upscaleMultiplier, defaultProfile.upscaleMultiplier),
        aspectRatio = pick("aspectRatio", aspectRatio, defaultProfile.aspectRatio),
        localMultiplayerMode = pick(
            "localMultiplayerMode",
            localMultiplayerMode,
            defaultProfile.localMultiplayerMode
        ),
        displayCrop = pick("displayCrop", displayCrop, defaultProfile.displayCrop),
        showFps = pick("showFps", showFps, defaultProfile.showFps),
        fpsOverlayMode = pick("fpsOverlayMode", fpsOverlayMode, defaultProfile.fpsOverlayMode),
        racingMode = pick("racingMode", racingMode, defaultProfile.racingMode),
        stickyButtons = pick("stickyButtons", stickyButtons, defaultProfile.stickyButtons),
        touchscreenRightStick = pick("touchscreenRightStick", touchscreenRightStick, defaultProfile.touchscreenRightStick),
        touchscreenRightStickSensitivity = pick(
            "touchscreenRightStickSensitivity",
            touchscreenRightStickSensitivity,
            defaultProfile.touchscreenRightStickSensitivity
        ),
        touchscreenLeftStick = pick("touchscreenLeftStick", touchscreenLeftStick, defaultProfile.touchscreenLeftStick),
        touchscreenLeftStickSensitivity = pick(
            "touchscreenLeftStickSensitivity",
            touchscreenLeftStickSensitivity,
            defaultProfile.touchscreenLeftStickSensitivity
        ),
        touchHaptics = pick("touchHaptics", touchHaptics, defaultProfile.touchHaptics),
        touchHapticsPreset = pick("touchHapticsPreset", touchHapticsPreset, defaultProfile.touchHapticsPreset),
        gyroMode = pick("gyroMode", gyroMode, defaultProfile.gyroMode),
        gyroSensitivity = pick("gyroSensitivity", gyroSensitivity, defaultProfile.gyroSensitivity),
        gyroSmoothing = pick("gyroSmoothing", gyroSmoothing, defaultProfile.gyroSmoothing),
        gyroInvertX = pick("gyroInvertX", gyroInvertX, defaultProfile.gyroInvertX),
        gyroInvertY = pick("gyroInvertY", gyroInvertY, defaultProfile.gyroInvertY),
        gamepadRightStickUpToR2 = pick("gamepadRightStickUpToR2", gamepadRightStickUpToR2, defaultProfile.gamepadRightStickUpToR2),
        gamepadRightStickDownToL2 = pick("gamepadRightStickDownToL2", gamepadRightStickDownToL2, defaultProfile.gamepadRightStickDownToL2),
        gamepadButtonHaptics = pick("gamepadButtonHaptics", gamepadButtonHaptics, defaultProfile.gamepadButtonHaptics),
        gamepadStickDeadzone = pick("gamepadStickDeadzone", gamepadStickDeadzone, defaultProfile.gamepadStickDeadzone),
        gamepadLeftStickSensitivity = pick("gamepadLeftStickSensitivity", gamepadLeftStickSensitivity, defaultProfile.gamepadLeftStickSensitivity),
        gamepadRightStickSensitivity = pick("gamepadRightStickSensitivity", gamepadRightStickSensitivity, defaultProfile.gamepadRightStickSensitivity),
        gamepadLeftStickNegativeDeadzone = pick("gamepadLeftStickNegativeDeadzone", gamepadLeftStickNegativeDeadzone, defaultProfile.gamepadLeftStickNegativeDeadzone),
        gamepadRightStickNegativeDeadzone = pick("gamepadRightStickNegativeDeadzone", gamepadRightStickNegativeDeadzone, defaultProfile.gamepadRightStickNegativeDeadzone),
        gamepadLeftStickAntiDeadzone = pick("gamepadLeftStickAntiDeadzone", gamepadLeftStickAntiDeadzone, defaultProfile.gamepadLeftStickAntiDeadzone),
        gamepadRightStickAntiDeadzone = pick("gamepadRightStickAntiDeadzone", gamepadRightStickAntiDeadzone, defaultProfile.gamepadRightStickAntiDeadzone),
        gamepadLeftStickCurve = pick("gamepadLeftStickCurve", gamepadLeftStickCurve, defaultProfile.gamepadLeftStickCurve),
        gamepadRightStickCurve = pick("gamepadRightStickCurve", gamepadRightStickCurve, defaultProfile.gamepadRightStickCurve),
        gamepadBindingsByPad = pick("gamepadBindingsByPad", gamepadBindingsByPad, defaultProfile.gamepadBindingsByPad),
        keyboardMouse = pick("keyboardMouse", keyboardMouse, defaultProfile.keyboardMouse),
        autoSaveOnExit = pick("autoSaveOnExit", autoSaveOnExit, defaultProfile.autoSaveOnExit),
        autoLoadOnStart = pick("autoLoadOnStart", autoLoadOnStart, defaultProfile.autoLoadOnStart),
        enableFastBoot = pick("enableFastBoot", enableFastBoot, defaultProfile.enableFastBoot),
        enableCheats = pick("enableCheats", enableCheats, defaultProfile.enableCheats),
        frameSkip = pick("frameSkip", frameSkip, defaultProfile.frameSkip),
        frameLimitEnabled = pick("frameLimitEnabled", frameLimitEnabled, defaultProfile.frameLimitEnabled),
        targetFps = pick("targetFps", targetFps, defaultProfile.targetFps),
        textureFiltering = pick("textureFiltering", textureFiltering, defaultProfile.textureFiltering),
        shaderChainOverrideEnabled = shaderChainOverrideEnabled,
        shaderChainPreset = shaderChainPreset,
        enableWidescreenPatches = pick("enableWidescreenPatches", enableWidescreenPatches, defaultProfile.enableWidescreenPatches),
        enableIcacheEmulation = pick("enableIcacheEmulation", enableIcacheEmulation, defaultProfile.enableIcacheEmulation),
        enableCddaAudio = pick("enableCddaAudio", enableCddaAudio, defaultProfile.enableCddaAudio),
        multitapMode = pick("multitapMode", multitapMode, defaultProfile.multitapMode),
        audioVolume = pick("audioVolume", audioVolume, defaultProfile.audioVolume),
        audioMuted = pick("audioMuted", audioMuted, defaultProfile.audioMuted),
        audioOutputLatencyMs = pick("audioOutputLatencyMs", audioOutputLatencyMs, defaultProfile.audioOutputLatencyMs),
        audioMinimalOutputLatency = pick(
            "audioMinimalOutputLatency",
            audioMinimalOutputLatency,
            defaultProfile.audioMinimalOutputLatency
        ),
        coreOptions = coreOptions,
        touchControlVisualStyle = pick("touchControlVisualStyle", touchControlVisualStyle, defaultProfile.touchControlVisualStyle),
        touchControlPressEffect = pick("touchControlPressEffect", touchControlPressEffect, defaultProfile.touchControlPressEffect),
        // Only a game has these: the ones of the app are not in its profile at all.
        touchControlsLayout = touchControlsLayout,
        customTouchControls = customTouchControls,
        providedKeys = null,
        updatedAt = updatedAt
    )
}
