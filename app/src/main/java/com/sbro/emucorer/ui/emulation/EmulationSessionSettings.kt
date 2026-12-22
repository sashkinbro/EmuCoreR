package com.sbro.emucorer.ui.emulation

import com.sbro.emucorer.data.DisplayCrop
import com.sbro.emucorer.data.PER_GAME_CUSTOM_TOUCH_CONTROLS_KEY
import com.sbro.emucorer.data.PER_GAME_TOUCH_CONTROLS_LAYOUT_KEY
import com.sbro.emucorer.data.PerGameSettings
import com.sbro.emucorer.data.SettingsSnapshot
import com.sbro.emucorer.data.resolvePerGameMemoryCardOverride
import com.sbro.emucorer.data.resolveShaderChain

// How the settings of the app and of one game become what a session runs with, and how a change made
// while playing becomes a part of that game's profile.

/** Profiles saved by the manager own every setting (no key list); those made in a game only some. */
private fun PerGameSettings.owns(key: String): Boolean = providedKeys?.contains(key) ?: true

internal data class EmulationLaunchConfig(
    val biosPath: String?,
    val emulatorDataPath: String?,
    val memoryCardSlot1: String?,
    val memoryCardSlot2: String?,
    val renderer: Int,
    val upscaleMultiplier: Float,
    val aspectRatio: Int,
    val displayCrop: DisplayCrop,
    val audioVolume: Int,
    val audioMuted: Boolean,
    val audioOutputLatencyMs: Int,
    val audioMinimalOutputLatency: Boolean,
    val enableFastBoot: Boolean,
    val enableCheats: Boolean,
    val frameSkip: Int,
    val frameLimitEnabled: Boolean,
    val targetFps: Int,
    val textureFiltering: Int,
    val shaderChainEnabled: Boolean,
    val shaderChainPreset: String,
    val widescreenPatches: Boolean,
    val enableIcacheEmulation: Boolean = false,
    val cdReadAhead: Int = 0,
    val enableCddaAudio: Boolean = true,
    val multitapMode: Int = 0
)

/** The app's own settings, for a game without a profile. */
internal fun SettingsSnapshot.toLaunchConfig(memoryCardSlot1: String?, memoryCardSlot2: String?): EmulationLaunchConfig =
    EmulationLaunchConfig(
        biosPath = biosPath,
        emulatorDataPath = emulatorDataPath,
        memoryCardSlot1 = memoryCardSlot1,
        memoryCardSlot2 = memoryCardSlot2,
        renderer = renderer,
        upscaleMultiplier = upscaleMultiplier,
        aspectRatio = aspectRatio,
        displayCrop = displayCrop,
        audioVolume = audioVolume,
        audioMuted = audioMuted,
        audioOutputLatencyMs = audioOutputLatencyMs,
        audioMinimalOutputLatency = audioMinimalOutputLatency,
        enableFastBoot = enableFastBoot,
        enableCheats = enableCheats,
        frameSkip = frameSkip,
        frameLimitEnabled = frameLimitEnabled,
        targetFps = targetFps,
        textureFiltering = textureFiltering,
        shaderChainEnabled = shaderChainEnabled,
        shaderChainPreset = shaderChainPreset,
        widescreenPatches = enableWidescreenPatches,
        enableIcacheEmulation = enableIcacheEmulation,
        cdReadAhead = cdReadAhead,
        enableCddaAudio = enableCddaAudio,
        multitapMode = multitapMode
    )

internal fun EmulationLaunchConfig.applyProfile(profile: PerGameSettings?): EmulationLaunchConfig {
    if (profile == null) return this
    val resolvedShaderChain = profile.resolveShaderChain(
        globalEnabled = shaderChainEnabled,
        globalPreset = shaderChainPreset
    )
    fun <T> pick(key: String, current: T, value: PerGameSettings.() -> T): T =
        if (profile.owns(key)) profile.value() else current
    return copy(
        memoryCardSlot1 = resolvePerGameMemoryCardOverride(
            profile.providedKeys, "memoryCardSlot1", memoryCardSlot1, profile.memoryCardSlot1
        ),
        memoryCardSlot2 = resolvePerGameMemoryCardOverride(
            profile.providedKeys, "memoryCardSlot2", memoryCardSlot2, profile.memoryCardSlot2
        ),
        renderer = pick("renderer", renderer) { renderer },
        upscaleMultiplier = pick("upscaleMultiplier", upscaleMultiplier) { upscaleMultiplier },
        aspectRatio = pick("aspectRatio", aspectRatio) { aspectRatio },
        displayCrop = pick("displayCrop", displayCrop) { displayCrop },
        enableFastBoot = pick("enableFastBoot", enableFastBoot) { enableFastBoot },
        enableCheats = pick("enableCheats", enableCheats) { enableCheats },
        frameSkip = pick("frameSkip", frameSkip) { frameSkip },
        frameLimitEnabled = pick("frameLimitEnabled", frameLimitEnabled) { frameLimitEnabled },
        targetFps = pick("targetFps", targetFps) { targetFps },
        textureFiltering = pick("textureFiltering", textureFiltering) { textureFiltering },
        shaderChainEnabled = resolvedShaderChain.enabled,
        shaderChainPreset = resolvedShaderChain.preset,
        widescreenPatches = pick("enableWidescreenPatches", widescreenPatches) { enableWidescreenPatches },
        audioVolume = pick("audioVolume", audioVolume) { audioVolume },
        audioMuted = pick("audioMuted", audioMuted) { audioMuted },
        audioOutputLatencyMs = pick("audioOutputLatencyMs", audioOutputLatencyMs) { audioOutputLatencyMs },
        audioMinimalOutputLatency = pick("audioMinimalOutputLatency", audioMinimalOutputLatency) { audioMinimalOutputLatency },
        enableIcacheEmulation = pick("enableIcacheEmulation", enableIcacheEmulation) { enableIcacheEmulation },
        cdReadAhead = pick("cdReadAhead", cdReadAhead) { cdReadAhead },
        enableCddaAudio = pick("enableCddaAudio", enableCddaAudio) { enableCddaAudio },
        multitapMode = pick("multitapMode", multitapMode) { multitapMode }
    )
}

/** The app's settings a session can change. Saving on exit and loading on start exist only per game. */
internal fun EmulationUiState.withGlobalSettings(settings: SettingsSnapshot): EmulationUiState = copy(
    showFps = settings.showFps,
    fpsOverlayMode = settings.fpsOverlayMode,
    confirmSaveLoadActions = settings.confirmSaveLoadActions,
    backButtonExitsGame = settings.backButtonExitsGame,
    renderer = settings.renderer,
    upscale = settings.upscaleMultiplier,
    aspectRatio = settings.aspectRatio,
    localMultiplayerMode = settings.localMultiplayerMode,
    displayCrop = settings.displayCrop,
    enableFastBoot = settings.enableFastBoot,
    enableCheats = settings.enableCheats,
    frameSkip = settings.frameSkip,
    frameLimitEnabled = settings.frameLimitEnabled,
    racingMode = settings.racingMode,
    stickyButtons = settings.stickyButtons,
    touchscreenRightStick = settings.touchscreenRightStick,
    touchscreenRightStickSensitivity = settings.touchscreenRightStickSensitivity,
    touchscreenLeftStick = settings.touchscreenLeftStick,
    touchscreenLeftStickSensitivity = settings.touchscreenLeftStickSensitivity,
    touchHaptics = settings.touchHaptics,
    touchHapticsPreset = settings.touchHapticsPreset,
    touchHapticsStrength = settings.touchHapticsStrength,
    touchControlVisualStyle = settings.touchControlVisualStyle,
    touchControlPressEffect = settings.touchControlPressEffect,
    gyroMode = settings.gyroMode,
    gyroSensitivity = settings.gyroSensitivity,
    gyroSmoothing = settings.gyroSmoothing,
    gyroInvertX = settings.gyroInvertX,
    gyroInvertY = settings.gyroInvertY,
    gamepadRightStickUpToR2 = settings.gamepadRightStickUpToR2,
    gamepadRightStickDownToL2 = settings.gamepadRightStickDownToL2,
    gamepadButtonHaptics = settings.gamepadButtonHaptics,
    gamepadStickDeadzone = settings.gamepadStickDeadzone,
    gamepadLeftStickSensitivity = settings.gamepadLeftStickSensitivity,
    gamepadRightStickSensitivity = settings.gamepadRightStickSensitivity,
    gamepadLeftStickNegativeDeadzone = settings.gamepadLeftStickNegativeDeadzone,
    gamepadRightStickNegativeDeadzone = settings.gamepadRightStickNegativeDeadzone,
    gamepadLeftStickAntiDeadzone = settings.gamepadLeftStickAntiDeadzone,
    gamepadRightStickAntiDeadzone = settings.gamepadRightStickAntiDeadzone,
    gamepadLeftStickCurve = settings.gamepadLeftStickCurve,
    gamepadRightStickCurve = settings.gamepadRightStickCurve,
    gamepadBindingsByPad = settings.gamepadBindingsByPad,
    autoSaveOnExit = false,
    autoLoadOnStart = false,
    targetFps = settings.targetFps,
    textureFiltering = settings.textureFiltering,
    widescreenPatches = settings.enableWidescreenPatches,
    enableIcacheEmulation = settings.enableIcacheEmulation,
    cdReadAhead = settings.cdReadAhead,
    enableCddaAudio = settings.enableCddaAudio,
    multitapMode = settings.multitapMode,
    audioVolume = settings.audioVolume,
    audioMuted = settings.audioMuted
)

internal fun EmulationUiState.withProfile(profile: PerGameSettings?): EmulationUiState {
    if (profile == null) return this
    fun <T> pick(key: String, current: T, value: PerGameSettings.() -> T): T =
        if (profile.owns(key)) profile.value() else current
    return copy(
        showFps = pick("showFps", showFps) { showFps },
        fpsOverlayMode = pick("fpsOverlayMode", fpsOverlayMode) { fpsOverlayMode },
        racingMode = pick("racingMode", racingMode) { racingMode },
        stickyButtons = pick("stickyButtons", stickyButtons) { stickyButtons },
        touchscreenRightStick = pick("touchscreenRightStick", touchscreenRightStick) { touchscreenRightStick },
        touchscreenRightStickSensitivity = pick(
            "touchscreenRightStickSensitivity",
            touchscreenRightStickSensitivity
        ) { touchscreenRightStickSensitivity },
        touchscreenLeftStick = pick("touchscreenLeftStick", touchscreenLeftStick) { touchscreenLeftStick },
        touchscreenLeftStickSensitivity = pick(
            "touchscreenLeftStickSensitivity",
            touchscreenLeftStickSensitivity
        ) { touchscreenLeftStickSensitivity },
        touchHaptics = pick("touchHaptics", touchHaptics) { touchHaptics },
        touchHapticsPreset = pick("touchHapticsPreset", touchHapticsPreset) { touchHapticsPreset },
        touchControlVisualStyle = profile.touchControlVisualStyle ?: touchControlVisualStyle,
        touchControlPressEffect = profile.touchControlPressEffect ?: touchControlPressEffect,
        gyroMode = pick("gyroMode", gyroMode) { gyroMode },
        gyroSensitivity = pick("gyroSensitivity", gyroSensitivity) { gyroSensitivity },
        gyroSmoothing = pick("gyroSmoothing", gyroSmoothing) { gyroSmoothing },
        gyroInvertX = pick("gyroInvertX", gyroInvertX) { gyroInvertX },
        gyroInvertY = pick("gyroInvertY", gyroInvertY) { gyroInvertY },
        gamepadRightStickUpToR2 = pick("gamepadRightStickUpToR2", gamepadRightStickUpToR2) { gamepadRightStickUpToR2 },
        gamepadRightStickDownToL2 = pick("gamepadRightStickDownToL2", gamepadRightStickDownToL2) { gamepadRightStickDownToL2 },
        gamepadButtonHaptics = pick("gamepadButtonHaptics", gamepadButtonHaptics) { gamepadButtonHaptics },
        gamepadStickDeadzone = pick("gamepadStickDeadzone", gamepadStickDeadzone) { gamepadStickDeadzone },
        gamepadLeftStickSensitivity = pick("gamepadLeftStickSensitivity", gamepadLeftStickSensitivity) { gamepadLeftStickSensitivity },
        gamepadRightStickSensitivity = pick("gamepadRightStickSensitivity", gamepadRightStickSensitivity) { gamepadRightStickSensitivity },
        gamepadLeftStickNegativeDeadzone = pick("gamepadLeftStickNegativeDeadzone", gamepadLeftStickNegativeDeadzone) { gamepadLeftStickNegativeDeadzone },
        gamepadRightStickNegativeDeadzone = pick("gamepadRightStickNegativeDeadzone", gamepadRightStickNegativeDeadzone) { gamepadRightStickNegativeDeadzone },
        gamepadLeftStickAntiDeadzone = pick("gamepadLeftStickAntiDeadzone", gamepadLeftStickAntiDeadzone) { gamepadLeftStickAntiDeadzone },
        gamepadRightStickAntiDeadzone = pick("gamepadRightStickAntiDeadzone", gamepadRightStickAntiDeadzone) { gamepadRightStickAntiDeadzone },
        gamepadLeftStickCurve = pick("gamepadLeftStickCurve", gamepadLeftStickCurve) { gamepadLeftStickCurve },
        gamepadRightStickCurve = pick("gamepadRightStickCurve", gamepadRightStickCurve) { gamepadRightStickCurve },
        gamepadBindingsByPad = pick("gamepadBindingsByPad", gamepadBindingsByPad) { gamepadBindingsByPad },
        autoSaveOnExit = pick("autoSaveOnExit", autoSaveOnExit) { autoSaveOnExit },
        autoLoadOnStart = pick("autoLoadOnStart", autoLoadOnStart) { autoLoadOnStart },
        renderer = pick("renderer", renderer) { renderer },
        upscale = pick("upscaleMultiplier", upscale) { upscaleMultiplier },
        aspectRatio = pick("aspectRatio", aspectRatio) { aspectRatio },
        localMultiplayerMode = pick("localMultiplayerMode", localMultiplayerMode) { localMultiplayerMode },
        displayCrop = pick("displayCrop", displayCrop) { displayCrop },
        enableFastBoot = pick("enableFastBoot", enableFastBoot) { enableFastBoot },
        enableCheats = pick("enableCheats", enableCheats) { enableCheats },
        frameSkip = pick("frameSkip", frameSkip) { frameSkip },
        frameLimitEnabled = pick("frameLimitEnabled", frameLimitEnabled) { frameLimitEnabled },
        targetFps = pick("targetFps", targetFps) { targetFps },
        textureFiltering = pick("textureFiltering", textureFiltering) { textureFiltering },
        widescreenPatches = pick("enableWidescreenPatches", widescreenPatches) { enableWidescreenPatches },
        enableIcacheEmulation = pick("enableIcacheEmulation", enableIcacheEmulation) { enableIcacheEmulation },
        cdReadAhead = pick("cdReadAhead", cdReadAhead) { cdReadAhead },
        enableCddaAudio = pick("enableCddaAudio", enableCddaAudio) { enableCddaAudio },
        multitapMode = pick("multitapMode", multitapMode) { multitapMode },
        audioVolume = pick("audioVolume", audioVolume) { audioVolume },
        audioMuted = pick("audioMuted", audioMuted) { audioMuted }
    )
}

/**
 * The profile to store for [game] after a change made while playing: the settings of this state that
 * differ from the app's, and everything of [existing] that this state doesn't know about.
 */
internal fun EmulationUiState.toProfile(
    game: PlayedGame,
    title: String,
    settings: SettingsSnapshot,
    existing: PerGameSettings?,
    shaders: ShaderChainUpdate? = null
): PerGameSettings {
    val changed = runtimeProfile(requireNotNull(game.key), title, game.serialOrNull, settings)
    val profile = changed.copy(
        touchControlsLayout = existing?.touchControlsLayout,
        customTouchControls = existing?.customTouchControls,
        touchControlVisualStyle = existing?.touchControlVisualStyle ?: changed.touchControlVisualStyle,
        touchControlPressEffect = existing?.touchControlPressEffect ?: changed.touchControlPressEffect,
        keyboardMouse = existing?.keyboardMouse,
        memoryCardSlot1 = existing?.memoryCardSlot1,
        memoryCardSlot2 = existing?.memoryCardSlot2,
        dedicatedMemoryCards = existing?.dedicatedMemoryCards.orEmpty(),
        coreOptions = existing?.coreOptions.orEmpty(),
        interfaceSettings = existing?.interfaceSettings,
        shaderChainOverrideEnabled = if (shaders != null) shaders.overrideEnabled else existing?.shaderChainOverrideEnabled,
        shaderChainPreset = if (shaders != null) shaders.preset else existing?.shaderChainPreset.orEmpty(),
        audioOutputLatencyMs = existing?.audioOutputLatencyMs ?: changed.audioOutputLatencyMs,
        audioMinimalOutputLatency = existing?.audioMinimalOutputLatency ?: changed.audioMinimalOutputLatency
    )
    val keys = buildSet {
        addAll(keysDifferentFrom(settings, changed))
        // What the profile owns stays its own, even if the value is the same as in the app now.
        existing?.providedKeys?.filterTo(this) { it in SESSION_KEYS }
        if (profile.touchControlVisualStyle != null) add("touchControlVisualStyle")
        if (profile.touchControlPressEffect != null) add("touchControlPressEffect")
        listOf("audioOutputLatencyMs", "audioMinimalOutputLatency").filterTo(this) { existing?.owns(it) == true }
        if (profile.keyboardMouse != null) add("keyboardMouse")
        if (profile.memoryCardSlot1 != null) add("memoryCardSlot1")
        if (profile.memoryCardSlot2 != null) add("memoryCardSlot2")
        if (profile.dedicatedMemoryCards.isNotEmpty()) add("dedicatedMemoryCards")
        if (profile.touchControlsLayout != null) add(PER_GAME_TOUCH_CONTROLS_LAYOUT_KEY)
        if (profile.customTouchControls != null) add(PER_GAME_CUSTOM_TOUCH_CONTROLS_KEY)
        if (profile.interfaceSettings != null) add("interfaceSettings")
        if (shaders?.overrideEnabled != null) {
            add("shaderChainOverrideEnabled")
            add("shaderChainPreset")
        }
    }
    return profile.copy(providedKeys = keys)
}

private fun EmulationUiState.runtimeProfile(
    gameKey: String,
    gameTitle: String,
    gameSerial: String?,
    settings: SettingsSnapshot
): PerGameSettings {
    return PerGameSettings(
        gameKey = gameKey,
        gameTitle = gameTitle,
        gameSerial = gameSerial,
        renderer = renderer,
        upscaleMultiplier = upscale,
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
        touchControlVisualStyle = touchControlVisualStyle.takeIf { it != settings.touchControlVisualStyle },
        touchControlPressEffect = touchControlPressEffect.takeIf { it != settings.touchControlPressEffect },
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
        gamepadBindingsByPad = gamepadBindingsByPad,
        autoSaveOnExit = autoSaveOnExit,
        autoLoadOnStart = autoLoadOnStart,
        enableFastBoot = enableFastBoot,
        enableCheats = enableCheats,
        frameSkip = frameSkip,
        frameLimitEnabled = frameLimitEnabled,
        targetFps = targetFps,
        textureFiltering = textureFiltering,
        enableWidescreenPatches = widescreenPatches,
        enableIcacheEmulation = enableIcacheEmulation,
        enableCddaAudio = enableCddaAudio,
        multitapMode = multitapMode,
        cdReadAhead = cdReadAhead,
        audioVolume = audioVolume,
        audioMuted = audioMuted
    )
}

private fun EmulationUiState.keysDifferentFrom(
    settings: SettingsSnapshot,
    profile: PerGameSettings
): Set<String> = buildSet {
    if (renderer != settings.renderer) add("renderer")
    if (upscale != settings.upscaleMultiplier) add("upscaleMultiplier")
    if (aspectRatio != settings.aspectRatio) add("aspectRatio")
    if (localMultiplayerMode != settings.localMultiplayerMode) add("localMultiplayerMode")
    if (displayCrop != settings.displayCrop) add("displayCrop")
    if (showFps != settings.showFps) add("showFps")
    if (fpsOverlayMode != settings.fpsOverlayMode) add("fpsOverlayMode")
    if (enableFastBoot != settings.enableFastBoot) add("enableFastBoot")
    if (enableCheats != settings.enableCheats) add("enableCheats")
    if (profile.frameSkip != settings.frameSkip) add("frameSkip")
    if (frameLimitEnabled != settings.frameLimitEnabled) add("frameLimitEnabled")
    if (racingMode != settings.racingMode) add("racingMode")
    if (stickyButtons != settings.stickyButtons) add("stickyButtons")
    if (touchscreenRightStick != settings.touchscreenRightStick) add("touchscreenRightStick")
    if (touchscreenRightStickSensitivity != settings.touchscreenRightStickSensitivity) {
        add("touchscreenRightStickSensitivity")
    }
    if (touchscreenLeftStick != settings.touchscreenLeftStick) add("touchscreenLeftStick")
    if (touchscreenLeftStickSensitivity != settings.touchscreenLeftStickSensitivity) {
        add("touchscreenLeftStickSensitivity")
    }
    if (touchHaptics != settings.touchHaptics) add("touchHaptics")
    if (touchHapticsPreset != settings.touchHapticsPreset) add("touchHapticsPreset")
    if (profile.touchControlVisualStyle != null) add("touchControlVisualStyle")
    if (profile.touchControlPressEffect != null) add("touchControlPressEffect")
    if (gyroMode != settings.gyroMode) add("gyroMode")
    if (gyroSensitivity != settings.gyroSensitivity) add("gyroSensitivity")
    if (gyroSmoothing != settings.gyroSmoothing) add("gyroSmoothing")
    if (gyroInvertX != settings.gyroInvertX) add("gyroInvertX")
    if (gyroInvertY != settings.gyroInvertY) add("gyroInvertY")
    if (gamepadRightStickUpToR2 != settings.gamepadRightStickUpToR2) add("gamepadRightStickUpToR2")
    if (gamepadRightStickDownToL2 != settings.gamepadRightStickDownToL2) add("gamepadRightStickDownToL2")
    if (gamepadButtonHaptics != settings.gamepadButtonHaptics) add("gamepadButtonHaptics")
    if (gamepadStickDeadzone != settings.gamepadStickDeadzone) add("gamepadStickDeadzone")
    if (gamepadLeftStickSensitivity != settings.gamepadLeftStickSensitivity) add("gamepadLeftStickSensitivity")
    if (gamepadRightStickSensitivity != settings.gamepadRightStickSensitivity) add("gamepadRightStickSensitivity")
    if (gamepadLeftStickNegativeDeadzone != settings.gamepadLeftStickNegativeDeadzone) add("gamepadLeftStickNegativeDeadzone")
    if (gamepadRightStickNegativeDeadzone != settings.gamepadRightStickNegativeDeadzone) add("gamepadRightStickNegativeDeadzone")
    if (gamepadLeftStickAntiDeadzone != settings.gamepadLeftStickAntiDeadzone) add("gamepadLeftStickAntiDeadzone")
    if (gamepadRightStickAntiDeadzone != settings.gamepadRightStickAntiDeadzone) add("gamepadRightStickAntiDeadzone")
    if (gamepadLeftStickCurve != settings.gamepadLeftStickCurve) add("gamepadLeftStickCurve")
    if (gamepadRightStickCurve != settings.gamepadRightStickCurve) add("gamepadRightStickCurve")
    if (gamepadBindingsByPad != settings.gamepadBindingsByPad) add("gamepadBindingsByPad")
    if (autoSaveOnExit) add("autoSaveOnExit")
    if (autoLoadOnStart) add("autoLoadOnStart")
    if (targetFps != settings.targetFps) add("targetFps")
    if (textureFiltering != settings.textureFiltering) add("textureFiltering")
    if (profile.enableWidescreenPatches != settings.enableWidescreenPatches) add("enableWidescreenPatches")
    if (enableIcacheEmulation != settings.enableIcacheEmulation) add("enableIcacheEmulation")
    if (cdReadAhead != settings.cdReadAhead) add("cdReadAhead")
    if (enableCddaAudio != settings.enableCddaAudio) add("enableCddaAudio")
    if (multitapMode != settings.multitapMode) add("multitapMode")
    if (audioVolume != settings.audioVolume) add("audioVolume")
    if (audioMuted != settings.audioMuted) add("audioMuted")
}

/** Every setting of [runtimeProfile] a profile can own. */
private val SESSION_KEYS = setOf(
    "renderer",
    "upscaleMultiplier",
    "aspectRatio",
    "localMultiplayerMode",
    "displayCrop",
    "showFps",
    "fpsOverlayMode",
    "enableFastBoot",
    "enableCheats",
    "frameSkip",
    "frameLimitEnabled",
    "racingMode",
    "stickyButtons",
    "touchscreenRightStick",
    "touchscreenRightStickSensitivity",
    "touchscreenLeftStick",
    "touchscreenLeftStickSensitivity",
    "touchHaptics",
    "touchHapticsPreset",
    "gyroMode",
    "gyroSensitivity",
    "gyroSmoothing",
    "gyroInvertX",
    "gyroInvertY",
    "gamepadRightStickUpToR2",
    "gamepadRightStickDownToL2",
    "gamepadButtonHaptics",
    "gamepadStickDeadzone",
    "gamepadLeftStickSensitivity",
    "gamepadRightStickSensitivity",
    "gamepadLeftStickNegativeDeadzone",
    "gamepadRightStickNegativeDeadzone",
    "gamepadLeftStickAntiDeadzone",
    "gamepadRightStickAntiDeadzone",
    "gamepadLeftStickCurve",
    "gamepadRightStickCurve",
    "gamepadBindingsByPad",
    "autoSaveOnExit",
    "autoLoadOnStart",
    "targetFps",
    "textureFiltering",
    "enableWidescreenPatches",
    "enableIcacheEmulation",
    "cdReadAhead",
    "enableCddaAudio",
    "multitapMode",
    "audioVolume",
    "audioMuted"
)
