
package com.sbro.emucorer.ui.emulation

import android.app.Application
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.util.Log
import androidx.core.content.pm.PackageInfoCompat
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.sbro.emucorer.EmuCoreRApp
import com.sbro.emucorer.discord.DiscordIntegration
import com.sbro.emucorer.core.AndroidGamePerformance
import com.sbro.emucorer.core.AndroidGamePhase
import com.sbro.emucorer.core.AudioDefaults
import com.sbro.emucorer.core.AppAnalytics
import com.sbro.emucorer.core.BiosValidator
import com.sbro.emucorer.core.CrashLogger
import com.sbro.emucorer.core.DocumentPathResolver
import com.sbro.emucorer.core.EmulatorBridge
import com.sbro.emucorer.core.RendererDefaults
import com.sbro.emucorer.core.SetupValidator
import com.sbro.emucorer.core.EmulatorStorage
import com.sbro.emucorer.core.GamepadManager
import com.sbro.emucorer.core.GpuHardwareProfiles
import com.sbro.emucorer.core.KeyboardMouseManager
import com.sbro.emucorer.core.MobileSocNameMapper
import com.sbro.emucorer.core.NativeApp
import com.sbro.emucorer.core.RuntimeFailure
import com.sbro.emucorer.core.EcrCoreOptions
import com.sbro.emucorer.core.resolveAndroidGamePhase
import com.sbro.emucorer.core.normalizeUpscale
import com.sbro.emucorer.data.ActivePatchNotice
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.InputRemapRepository
import com.sbro.emucorer.data.SettingsSnapshot
import com.sbro.emucorer.data.AppPreferences.Companion.FPS_OVERLAY_MODE_SIMPLE
import com.sbro.emucorer.data.AppPreferences.Companion.FPS_OVERLAY_MODE_DETAILED
import com.sbro.emucorer.data.CheatBlock
import com.sbro.emucorer.data.InstalledCheatPack
import com.sbro.emucorer.data.DisplayCrop
import com.sbro.emucorer.data.KeyboardMouseSettings
import com.sbro.emucorer.data.OverlayControlLayout
import com.sbro.emucorer.data.CheatRepository
import com.sbro.emucorer.data.RemoteCheatPack
import com.sbro.emucorer.data.RemoteContentCatalogRepository
import com.sbro.emucorer.data.GamePatchRepository
import com.sbro.emucorer.data.GameRepository
import com.sbro.emucorer.data.ps1.Ps1TitleIndexRepository
import com.sbro.emucorer.data.MemoryCardRepository
import com.sbro.emucorer.data.OverlayLayoutSnapshot
import com.sbro.emucorer.data.PerGameInterfaceSettings
import com.sbro.emucorer.data.PerGameSettings
import com.sbro.emucorer.data.PerGameSettingsRepository
import com.sbro.emucorer.data.PlayerPlayTimeDelta
import com.sbro.emucorer.data.PlayerProfileRepository
import com.sbro.emucorer.data.PlayTimeSyncCacheRepository
import com.sbro.emucorer.data.RetroAchievementsRepository
import com.sbro.emucorer.data.PlayTimeRepository
import com.sbro.emucorer.data.RetroArchShaderRepository
import com.sbro.emucorer.data.SaveStateRepository
import com.sbro.emucorer.data.ShaderPackInstallProgress
import com.sbro.emucorer.data.ShaderPackInstallStage
import com.sbro.emucorer.data.resolveShaderChain
import com.sbro.emucorer.data.resolvePerGameMemoryCardOverride
import com.sbro.emucorer.data.validatePerGameMemoryCardName
import com.sbro.emucorer.data.TouchControlsLayoutProfile
import com.sbro.emucorer.data.PER_GAME_CUSTOM_TOUCH_CONTROLS_KEY
import com.sbro.emucorer.data.PER_GAME_TOUCH_CONTROLS_LAYOUT_KEY
import com.sbro.emucorer.data.overlayControlActionId
import com.sbro.emucorer.data.saveTouchControlsLayout
import com.sbro.emucorer.data.toggleStick
import com.sbro.emucorer.data.withCustomTouchControls
import com.sbro.emucorer.data.withKeyboardMouseSettings
import com.sbro.emucorer.data.withTouchControlsLayout
import com.sbro.emucorer.data.TouchControlVisualStyle
import com.sbro.emucorer.data.TouchControlPressEffect
import com.sbro.emucorer.data.CustomTouchControl
import com.sbro.emucorer.data.CustomTouchControlLibrary
import com.sbro.emucorer.data.GameMenuLayoutStyle
import com.sbro.emucorer.data.GameMenuTabId
import com.sbro.emucorer.data.GameMenuSectionId
import com.sbro.emucorer.data.DefaultGameMenuTabOrder
import com.sbro.emucorer.data.DefaultGameMenuSectionOrder
import com.sbro.emucorer.data.PerformanceOverlayMetrics
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.combine
import kotlinx.coroutines.flow.SharingStarted
import kotlinx.coroutines.flow.stateIn
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.flow.drop
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.flow.map
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import java.io.File
import java.util.Locale
import kotlin.time.Duration.Companion.milliseconds

private val PER_GAME_AUDIO_KEYS = setOf(
    "audioVolume",
    "audioMuted",
    "audioOutputLatencyMs",
    "audioMinimalOutputLatency"
)

private fun buildPerformanceOverlayHeader(application: Application): String {
    val packageInfo = runCatching {
        application.packageManager.getPackageInfo(application.packageName, 0)
    }.getOrNull()
    val appVersion = packageInfo?.versionName?.takeIf(String::isNotBlank) ?: "?"
    val buildNumber = packageInfo?.let { PackageInfoCompat.getLongVersionCode(it).toString() } ?: "?"
    val coreName = runCatching { NativeApp.getCoreName().orEmpty() }
        .getOrDefault("")
        .ifBlank { "?" }
    val coreVersion = runCatching { NativeApp.getCoreVersion().orEmpty() }
        .getOrDefault("")
        .ifBlank { "?" }
    return "EmuCoreR-$appVersion | $buildNumber | $coreName $coreVersion"
}

internal fun replacePerformanceCpuName(text: String, cpuName: String): String {
    if (cpuName.isBlank() || cpuName == "Unknown") return text
    return text.lineSequence().joinToString("\n") { line ->
        if (!line.startsWith("CPU:")) return@joinToString line
        val valuesStart = line.indexOf(" | ")
        if (valuesStart < 0) "CPU:$cpuName" else "CPU:$cpuName${line.substring(valuesStart)}"
    }
}

internal fun replacePerformanceGpuName(text: String, gpuName: String): String {
    if (gpuName.isBlank() || gpuName == "Unknown") return text
    return text.lineSequence().joinToString("\n") { line ->
        if (!line.contains("GPU:")) return@joinToString line
        line.split(" | ").joinToString(" | ") { segment ->
            if (segment.startsWith("GPU:")) "GPU:$gpuName" else segment
        }
    }
}

data class EmulationUiState(
    val runtimeFailure: RuntimeFailure? = null,
    val isRunning: Boolean = false,
    val isStarting: Boolean = false,
    val isPaused: Boolean = false,
    val showMenu: Boolean = false,
    val isActionInProgress: Boolean = false,
    val actionLabel: String? = null,
    val controlsVisible: Boolean = true,
    val showFps: Boolean = true,
    val confirmSaveLoadActions: Boolean = true,
    val backButtonExitsGame: Boolean = false,
    val compactControls: Boolean = true,
    val keepScreenOn: Boolean = true,
    val fpsOverlayCorner: Int = AppPreferences.FPS_OVERLAY_CORNER_TOP_RIGHT,
    val fpsOverlayScale: Int = AppPreferences.DEFAULT_FPS_OVERLAY_SCALE,
    val fpsOverlayMetrics: Int = PerformanceOverlayMetrics.DEFAULT,
    val overlayScale: Int = 100,
    val overlayOpacity: Int = AppPreferences.DEFAULT_OVERLAY_OPACITY,
    val touchControlVisualStyle: TouchControlVisualStyle = TouchControlVisualStyle.CLASSIC,
    val touchControlPressEffect: TouchControlPressEffect = TouchControlPressEffect.GROW,
    val customTouchControls: CustomTouchControlLibrary = CustomTouchControlLibrary.Empty,
    val gameMenuLayoutStyle: GameMenuLayoutStyle = GameMenuLayoutStyle.SIDEBAR,
    val gameMenuTabOrder: List<GameMenuTabId> = DefaultGameMenuTabOrder,
    val hiddenGameMenuTabs: Set<GameMenuTabId> = emptySet(),
    val gameMenuSectionOrder: List<GameMenuSectionId> = DefaultGameMenuSectionOrder,
    val hiddenGameMenuSections: Set<GameMenuSectionId> = emptySet(),
    val hideOverlayOnGamepad: Boolean = true,
    val dpadOffset: Pair<Float, Float> = AppPreferences.DEFAULT_DPAD_OFFSET_X to AppPreferences.DEFAULT_DPAD_OFFSET_Y,
    val lstickOffset: Pair<Float, Float> = AppPreferences.DEFAULT_LSTICK_OFFSET_X to AppPreferences.DEFAULT_LSTICK_OFFSET_Y,
    val rstickOffset: Pair<Float, Float> = AppPreferences.DEFAULT_RSTICK_OFFSET_X to AppPreferences.DEFAULT_RSTICK_OFFSET_Y,
    val actionOffset: Pair<Float, Float> = AppPreferences.DEFAULT_ACTION_OFFSET_X to AppPreferences.DEFAULT_ACTION_OFFSET_Y,
    val lbtnOffset: Pair<Float, Float> = AppPreferences.DEFAULT_LBTN_OFFSET_X to AppPreferences.DEFAULT_LBTN_OFFSET_Y,
    val rbtnOffset: Pair<Float, Float> = AppPreferences.DEFAULT_RBTN_OFFSET_X to AppPreferences.DEFAULT_RBTN_OFFSET_Y,
    val centerOffset: Pair<Float, Float> = AppPreferences.DEFAULT_CENTER_OFFSET_X to AppPreferences.DEFAULT_CENTER_OFFSET_Y,
    val stickScale: Int = 100,
    val leftStickSensitivity: Int = 100,
    val rightStickSensitivity: Int = 100,
    val invertLeftStick: Boolean = false,
    val invertRightStick: Boolean = false,
    val invertLeftStickHorizontal: Boolean = false,
    val invertRightStickHorizontal: Boolean = false,
    val racingMode: Boolean = false,
    val stickyButtons: Set<String> = emptySet(),
    val touchscreenRightStick: Boolean = AppPreferences.DEFAULT_TOUCHSCREEN_RIGHT_STICK,
    val touchscreenRightStickSensitivity: Int = AppPreferences.DEFAULT_TOUCHSCREEN_RIGHT_STICK_SENSITIVITY,
    val touchscreenLeftStick: Boolean = AppPreferences.DEFAULT_TOUCHSCREEN_LEFT_STICK,
    val touchscreenLeftStickSensitivity: Int = AppPreferences.DEFAULT_TOUCHSCREEN_LEFT_STICK_SENSITIVITY,
    val touchHaptics: Boolean = false,
    val touchHapticsPreset: Int = AppPreferences.DEFAULT_TOUCH_HAPTICS_PRESET,
    val touchHapticsStrength: Int = AppPreferences.DEFAULT_TOUCH_HAPTICS_STRENGTH,
    val gyroMode: Int = AppPreferences.GYRO_MODE_OFF,
    val gyroSensitivity: Int = AppPreferences.DEFAULT_GYRO_SENSITIVITY,
    val gyroSmoothing: Int = AppPreferences.DEFAULT_GYRO_SMOOTHING,
    val gyroInvertX: Boolean = false,
    val gyroInvertY: Boolean = false,
    val gamepadStickDeadzone: Int = AppPreferences.DEFAULT_GAMEPAD_STICK_DEADZONE,
    val gamepadLeftStickSensitivity: Int = AppPreferences.DEFAULT_GAMEPAD_STICK_SENSITIVITY,
    val gamepadRightStickSensitivity: Int = AppPreferences.DEFAULT_GAMEPAD_STICK_SENSITIVITY,
    val gamepadLeftStickNegativeDeadzone: Int = AppPreferences.DEFAULT_GAMEPAD_STICK_NEGATIVE_DEADZONE,
    val gamepadRightStickNegativeDeadzone: Int = AppPreferences.DEFAULT_GAMEPAD_STICK_NEGATIVE_DEADZONE,
    val gamepadLeftStickAntiDeadzone: Int = AppPreferences.DEFAULT_GAMEPAD_STICK_ANTI_DEADZONE,
    val gamepadRightStickAntiDeadzone: Int = AppPreferences.DEFAULT_GAMEPAD_STICK_ANTI_DEADZONE,
    val gamepadLeftStickCurve: Int = AppPreferences.DEFAULT_GAMEPAD_STICK_CURVE,
    val gamepadRightStickCurve: Int = AppPreferences.DEFAULT_GAMEPAD_STICK_CURVE,
    val gamepadRightStickUpToR2: Boolean = false,
    val gamepadRightStickDownToL2: Boolean = false,
    val gamepadButtonHaptics: Boolean = false,
    val gamepadBindingsByPad: Map<Int, Map<String, Int>> = emptyMap(),
    val stickSurfaceMode: Boolean = false,
    val controlLayouts: Map<String, OverlayControlLayout> = AppPreferences.defaultOverlayControlLayouts(),
    val fps: String = "0.0",
    val fpsOverlayMode: Int = FPS_OVERLAY_MODE_DETAILED,
    val performanceOverlayText: String = "",
    val performanceOverlayHeader: String = "",
    val speedPercent: Float = 100f,
    val toastMessage: String? = null,
    val statusMessage: String? = null,
    val currentSlot: Int = 1,
    val renderer: Int = RendererDefaults.defaultForHardware(),
    val upscale: Float = 1f,
    val aspectRatio: Int = 1,
    val localMultiplayerMode: Int = AppPreferences.LOCAL_MULTIPLAYER_OFF,
    val displayCrop: DisplayCrop = DisplayCrop.None,
    val enableFastBoot: Boolean = true,
    val enableCheats: Boolean = false,
    val frameSkip: Int = 0,
    val textureFiltering: Int = 0,
    val widescreenPatches: Boolean = false,
    val cheatsGameKey: String? = null,
    val availableCheats: List<CheatBlock> = emptyList(),
    val frameLimitEnabled: Boolean = true,
    /** Turbo from the quick dock or the Select hotkey: the speed limit is lifted until released. */
    val fastForwardLatched: Boolean = false,
    val targetFps: Int = 0,
    val currentGameTitle: String = "",
    val currentGameSubtitle: String = "",
    val currentGameCoverPath: String? = null,
    val gameSettingsProfileActive: Boolean = false,
    val perGameCoreOptions: Map<String, String> = emptyMap(),
    val currentSlotLastModified: Long = 0L,
    val currentSlotPreviewPath: String? = null,
    val autoSaveEnabled: Boolean = false,
    val autoSaveIntervalMinutes: Int = 1,
    val autoSaveOnExit: Boolean = false,
    val autoLoadOnStart: Boolean = false,
    val autoSaveLastModified: Long = 0L,
    val autoSavePreviewPath: String? = null,
    val isAutoSaveInProgress: Boolean = false,
    val activePlayTimeMs: Long = 0L,
    val enableIcacheEmulation: Boolean = false,
    val cdReadAhead: Int = 0,
    val enableCddaAudio: Boolean = true,
    val audioVolume: Int = AudioDefaults.VOLUME_DEFAULT,
    val audioMuted: Boolean = false,
    val multitapMode: Int = 0
)

private data class EmulationLaunchConfig(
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

private data class LiveRuntimeSnapshot(
    val showFps: Boolean,
    val fpsOverlayMode: Int,
    val confirmSaveLoadActions: Boolean,
    val backButtonExitsGame: Boolean,
    val renderer: Int,
    val upscale: Float,
    val aspectRatio: Int,
    val localMultiplayerMode: Int,
    val displayCrop: DisplayCrop,
    val enableFastBoot: Boolean,
    val enableCheats: Boolean,
    val frameSkip: Int,
    val frameLimitEnabled: Boolean,
    val racingMode: Boolean,
    val stickyButtons: Set<String>,
    val touchscreenRightStick: Boolean,
    val touchscreenRightStickSensitivity: Int,
    val touchscreenLeftStick: Boolean,
    val touchscreenLeftStickSensitivity: Int,
    val touchHaptics: Boolean,
    val touchHapticsPreset: Int,
    val touchHapticsStrength: Int,
    val touchControlVisualStyle: TouchControlVisualStyle,
    val touchControlPressEffect: TouchControlPressEffect,
    val gyroMode: Int,
    val gyroSensitivity: Int,
    val gyroSmoothing: Int,
    val gyroInvertX: Boolean,
    val gyroInvertY: Boolean,
    val gamepadRightStickUpToR2: Boolean,
    val gamepadRightStickDownToL2: Boolean,
    val gamepadButtonHaptics: Boolean,
    val gamepadStickDeadzone: Int,
    val gamepadLeftStickSensitivity: Int,
    val gamepadRightStickSensitivity: Int,
    val gamepadLeftStickNegativeDeadzone: Int,
    val gamepadRightStickNegativeDeadzone: Int,
    val gamepadLeftStickAntiDeadzone: Int,
    val gamepadRightStickAntiDeadzone: Int,
    val gamepadLeftStickCurve: Int,
    val gamepadRightStickCurve: Int,
    val gamepadBindingsByPad: Map<Int, Map<String, Int>>,
    val autoSaveOnExit: Boolean,
    val autoLoadOnStart: Boolean,
    val targetFps: Int,
    val textureFiltering: Int,
    val widescreenPatches: Boolean,
    val enableIcacheEmulation: Boolean = false,
    val cdReadAhead: Int = 0,
    val enableCddaAudio: Boolean = true,
    val multitapMode: Int = 0
)

class EmulationViewModel(application: Application) : AndroidViewModel(application) {
    private companion object {
        const val TAG = "EmulationViewModel"
        private const val AUTO_SAVE_SLOT = 0
        private const val PLAY_TIME_LOCAL_CACHE_INTERVAL_MS = 60_000L
        private const val PLAY_TIME_CLOUD_SYNC_INTERVAL_MS = 10L * 60_000L
        private const val ACTIVE_PATCH_NOTICE_DURATION_MS = 7_000L
        private val SAVE_STATE_FILE_REGEX = Regex("""^(.+?)\.(\d{2})\.rstate$""")
    }


    private val preferences = AppPreferences(application)
    private val cheatRepository = CheatRepository(application)
    private val remoteContentCatalogRepository = RemoteContentCatalogRepository(application)
    private val retroArchShaderRepository = RetroArchShaderRepository(application)
    private val gamePatchRepository = GamePatchRepository(application)
    private val memoryCardRepository = MemoryCardRepository(application, preferences)
    private val perGameSettingsRepository = PerGameSettingsRepository(application)
    private val gameRepository = GameRepository()
    private val saveStateRepository = SaveStateRepository(application)
    private val playerProfileRepository = PlayerProfileRepository(application)
    private val playTimeSyncCacheRepository = PlayTimeSyncCacheRepository(application)
    private val playTimeSessionTracker = PlayTimeSessionTracker(PlayTimeRepository(application)) { session ->
        playerProfileRepository.recordRecentSession(session)
    }
    private val performanceCpuName = MobileSocNameMapper.currentDeviceName()
    private val performanceGpuName = GpuHardwareProfiles.gpuDisplayName()
    private val androidGamePerformance = AndroidGamePerformance(application)
    private val _uiState = MutableStateFlow(
        EmulationUiState(performanceOverlayHeader = buildPerformanceOverlayHeader(application))
    )
    // Derive terminal presentation from authoritative runtime state. Deferred
    // startup/save-load coroutines cannot overwrite a fatal error with Running.
    val uiState: StateFlow<EmulationUiState> = combine(_uiState, EmulatorBridge.runtimeFailure) {
        state, failure -> state.withRuntimeFailure(failure)
    }.stateIn(viewModelScope, SharingStarted.Eagerly,
        _uiState.value.withRuntimeFailure(EmulatorBridge.runtimeFailure.value))
    // Kept outside EmulationUiState: that data class is near the JVM 255-argument limit.
    private val _activePatchNotice = MutableStateFlow<ActivePatchNotice?>(null)
    val activePatchNotice: StateFlow<ActivePatchNotice?> = _activePatchNotice.asStateFlow()
    private val _keyboardMouseOverride = MutableStateFlow<KeyboardMouseSettings?>(null)
    val keyboardMouseOverride: StateFlow<KeyboardMouseSettings?> = _keyboardMouseOverride.asStateFlow()
    // Kept outside EmulationUiState: that data class is near the JVM 255-argument
    // limit. The cheat pack browser is menu-scoped and must outlive the menu, so
    // its downloads and catalog cache are owned here instead of by the composable.
    private val _cheatPackBrowser = MutableStateFlow(CheatPackBrowserState())
    internal val cheatPackBrowser: StateFlow<CheatPackBrowserState> = _cheatPackBrowser.asStateFlow()
    private var cheatPackCatalogJob: Job? = null
    private var cheatPackInstallJob: Job? = null
    // The in-game Shaders tab keeps its own state: effective selection is
    // resolved from the per-game profile plus the app-wide preference, and
    // pack downloads must survive the menu being closed.
    private val _shaderBrowser = MutableStateFlow(ShaderBrowserState())
    internal val shaderBrowser: StateFlow<ShaderBrowserState> = _shaderBrowser.asStateFlow()
    private var shaderBrowserJob: Job? = null
    private var shaderBrowserRefreshGeneration = 0L
    private var shaderPackInstallJob: Job? = null
    private val shaderSelectionMutex = Mutex()
    private val lifecycleMutex = Mutex()
    private var pausedForBackground = false
    @Volatile
    private var isShuttingDown = false
    @Volatile
    private var cancelPendingStart = false
    @Volatile
    private var currentGameTitle: String = ""
    @Volatile
    private var currentGamePath: String? = null
    @Volatile
    private var currentGameSerial: String = ""
    @Volatile
    private var currentGameRegionLabel: String = ""
    @Volatile
    private var currentGameCoverArtPath: String? = null
    @Volatile
    private var currentGameCrc: String = ""
    @Volatile
    private var currentGameSource: String = ""
    /** Per-game core option overrides resolved at launch, applied after boot. */
    private var pendingPerGameCoreOptions: Map<String, String> = emptyMap()
    private var currentTouchControlsLayoutProfile: TouchControlsLayoutProfile? = null
    private var currentCustomTouchControlsProfile: CustomTouchControlLibrary? = null
    /** App-wide interface values; the running game's overrides are layered on top, never written here. */
    @Volatile
    private var globalInterfaceSettings = PerGameInterfaceSettings()
    /** The running game's sparse interface overrides from the per-game manager; null = follow the app settings. */
    @Volatile
    private var currentInterfaceSettingsProfile: PerGameInterfaceSettings? = null
    private var lastAutoSavePlayTimeMs: Long = 0L
    private var pendingPlayTimeSyncMs: Long = 0L
    private var playTimeSyncJob: Job? = null
    private var savePreviewJob: Job? = null
    private var lastCloudPlayTimeSyncAtMs: Long = 0L
    private var shouldCountCurrentProfileSession = false
    // Autotest and boot-smoke VMs may run for minutes, but must never enter persistent player stats.
    private var shouldTrackCurrentProfilePlayTime = false
    private val playTimeSyncMutex = Mutex()
    init {
        viewModelScope.launch {
            preferences.migrateOverlayLayoutIfNeeded()
        }
        viewModelScope.launch {
            uiState
                .map { state ->
                    resolveAndroidGamePhase(
                        isStarting = state.isStarting,
                        isRunning = state.isRunning,
                        isPaused = state.isPaused,
                        showMenu = state.showMenu
                    )
                }
                .distinctUntilChanged()
                .collect(androidGamePerformance::update)
        }
    }

    private inline fun applyGlobalRuntimePreferenceUpdate(
        crossinline transform: (EmulationUiState) -> EmulationUiState
    ) {
        val current = _uiState.value
        // A running game session owns its per-game overrides: a late global
        // preference emission must not overwrite them (e.g. upscale 2x set in
        // the in-game menu being reset to the global 1x a moment later).
        if (current.gameSettingsProfileActive || activePerGameKey() != null) return
        _uiState.value = transform(current)
        syncNativePerformanceOverlayState(_uiState.value)
        syncGamepadRuntimeSettings(_uiState.value)
    }

    private fun effectiveInterfaceSettings(): PerGameInterfaceSettings =
        currentInterfaceSettingsProfile?.resolveAgainst(globalInterfaceSettings) ?: globalInterfaceSettings

    private fun applyInterfaceSettings(state: EmulationUiState): EmulationUiState =
        state.withInterfaceSettings(effectiveInterfaceSettings())

    /** Re-applies the effective interface settings to the live state after the global or game values changed. */
    private fun publishInterfaceSettings() {
        val autoSaveWasEnabled = _uiState.value.autoSaveEnabled
        val updated = applyInterfaceSettings(_uiState.value)
        _uiState.value = updated
        if (!autoSaveWasEnabled && updated.autoSaveEnabled) {
            lastAutoSavePlayTimeMs = updated.activePlayTimeMs
        }
        syncNativePerformanceOverlayState(updated)
    }

    private fun applyGlobalInterfacePreferenceUpdate(transform: (PerGameInterfaceSettings) -> PerGameInterfaceSettings) {
        globalInterfaceSettings = transform(globalInterfaceSettings).sanitized()
        publishInterfaceSettings()
    }

    private fun setInterfaceSettingsProfile(profile: PerGameInterfaceSettings?) {
        currentInterfaceSettingsProfile = profile?.sanitized()?.takeIf { it.providedKeys.isNotEmpty() }
    }

    /**
     * In-game interface edits keep their app-wide meaning, except for a setting the running game
     * overrides in the per-game manager: that edit updates the game's own value, so it sticks
     * instead of being masked by the override.
     */
    private suspend fun persistInterfaceSetting(
        key: String,
        transform: (PerGameInterfaceSettings) -> PerGameInterfaceSettings,
        persistGlobal: suspend () -> Unit
    ) {
        val gameKey = activePerGameKey()
        val profile = currentInterfaceSettingsProfile
        if (gameKey != null && profile != null && key in profile.providedKeys) {
            val updated = transform(profile.resolveAgainst(globalInterfaceSettings))
                .copy(providedKeys = profile.providedKeys)
                .sanitized()
            withContext(Dispatchers.IO) {
                perGameSettingsRepository.get(gameKey)?.let { existing ->
                    perGameSettingsRepository.save(
                        existing.copy(
                            interfaceSettings = updated,
                            providedKeys = existing.providedKeys?.plus("interfaceSettings")
                        )
                    )
                }
            }
            if (activePerGameKey() != gameKey) return
            currentInterfaceSettingsProfile = updated
            publishInterfaceSettings()
        } else {
            persistGlobal()
            applyGlobalInterfacePreferenceUpdate(transform)
        }
    }

    private fun syncNativePerformanceOverlayState(state: EmulationUiState) {
        // The second display's monitor needs the frame rate too, even with the overlay off; it only reads
        // FPS and speed, so it never turns on the detailed (costlier) metrics by itself.
        val detailed = state.showFps && state.fpsOverlayMode != FPS_OVERLAY_MODE_SIMPLE
        NativeApp.setPerformanceMetricsEnabled(visible = state.showFps || companionPerformanceRequested, detailed = detailed)
    }

    private fun syncGamepadRightStickTriggerMapping(state: EmulationUiState) {
        GamepadManager.setRightStickTriggerMapping(
            upToR2 = state.gamepadRightStickUpToR2,
            downToL2 = state.gamepadRightStickDownToL2
        )
    }

    private fun syncGamepadRuntimeSettings(state: EmulationUiState) {
        syncGamepadRightStickTriggerMapping(state)
        GamepadManager.setButtonHapticsEnabled(
            enabled = state.gamepadButtonHaptics,
            strengthPercent = state.touchHapticsStrength,
            preset = state.touchHapticsPreset
        )
    }

    private fun refreshKeyboardMouseOverride() {
        val override = activePerGameKey()
            ?.let(perGameSettingsRepository::get)
            ?.keyboardMouse
        _keyboardMouseOverride.value = override
        KeyboardMouseManager.setPerGameOverride(override)
    }

    fun setKeyboardMouseSettings(settings: KeyboardMouseSettings?) {
        viewModelScope.launch {
            val gameKey = activePerGameKey() ?: return@launch
            val existing = withContext(Dispatchers.IO) { perGameSettingsRepository.get(gameKey) }
            val base = existing ?: PerGameSettings(
                gameKey = gameKey,
                gameTitle = resolvePerGameTitle(_uiState.value),
                gameSerial = currentGameSerial.takeIf { it.isNotBlank() }
            )
            withContext(Dispatchers.IO) {
                perGameSettingsRepository.save(base.withKeyboardMouseSettings(settings))
            }
            refreshKeyboardMouseOverride()
        }
    }

    init {
        viewModelScope.launch {
            preferences.overlayShow.collect { enabled ->
                applyGlobalInterfacePreferenceUpdate { it.copy(overlayShow = enabled) }
            }
        }
        viewModelScope.launch {
            preferences.showFps.collect { enabled ->
                applyGlobalRuntimePreferenceUpdate { it.copy(showFps = enabled) }
            }
        }
        viewModelScope.launch {
            preferences.overlayLayoutSnapshot.collect { snapshot ->
                applyOverlayLayoutSnapshot(snapshot)
            }
        }
        viewModelScope.launch {
            preferences.touchControlVisualStyle.collect { style ->
                val override = withContext(Dispatchers.IO) {
                    activePerGameKey()
                        ?.let(perGameSettingsRepository::get)
                        ?.touchControlVisualStyle
                }
                _uiState.value = _uiState.value.copy(touchControlVisualStyle = override ?: style)
            }
        }
        viewModelScope.launch {
            preferences.touchControlPressEffect.collect { effect ->
                val override = withContext(Dispatchers.IO) {
                    activePerGameKey()
                        ?.let(perGameSettingsRepository::get)
                        ?.touchControlPressEffect
                }
                _uiState.value = _uiState.value.copy(touchControlPressEffect = override ?: effect)
            }
        }
        viewModelScope.launch {
            preferences.customTouchControls.collect { library ->
                _uiState.value = _uiState.value.copy(
                    customTouchControls = currentCustomTouchControlsProfile ?: library
                )
            }
        }
        viewModelScope.launch {
            preferences.gameMenuLayoutStyle.collect { style ->
                _uiState.value = _uiState.value.copy(gameMenuLayoutStyle = style)
            }
        }
        viewModelScope.launch {
            preferences.gameMenuTabOrder.collect { order ->
                _uiState.value = _uiState.value.copy(gameMenuTabOrder = order)
            }
        }
        viewModelScope.launch {
            preferences.hiddenGameMenuTabs.collect { hidden ->
                _uiState.value = _uiState.value.copy(hiddenGameMenuTabs = hidden)
            }
        }
        viewModelScope.launch {
            preferences.gameMenuSectionOrder.collect { order ->
                _uiState.value = _uiState.value.copy(gameMenuSectionOrder = order)
            }
        }
        viewModelScope.launch {
            preferences.hiddenGameMenuSections.collect { hidden ->
                _uiState.value = _uiState.value.copy(hiddenGameMenuSections = hidden)
            }
        }
        viewModelScope.launch {
            preferences.fpsOverlayMode.collect { mode ->
                applyGlobalRuntimePreferenceUpdate { it.copy(fpsOverlayMode = mode) }
            }
        }
        viewModelScope.launch {
            preferences.fpsOverlayCorner.collect { corner ->
                applyGlobalInterfacePreferenceUpdate { it.copy(fpsOverlayCorner = corner) }
            }
        }
        viewModelScope.launch {
            preferences.fpsOverlayScale.collect { scale ->
                applyGlobalInterfacePreferenceUpdate { it.copy(fpsOverlayScale = scale) }
            }
        }
        viewModelScope.launch {
            preferences.fpsOverlayMetrics.collect { metrics ->
                applyGlobalInterfacePreferenceUpdate { it.copy(fpsOverlayMetrics = metrics) }
            }
        }
        viewModelScope.launch {
            preferences.compactControls.collect { enabled ->
                _uiState.value = _uiState.value.copy(compactControls = enabled)
            }
        }
        viewModelScope.launch {
            preferences.gamepadStickDeadzone.collect { value ->
                _uiState.value = _uiState.value.copy(gamepadStickDeadzone = value)
            }
        }
        viewModelScope.launch {
            preferences.invertLeftStick.collect { enabled ->
                applyGlobalInterfacePreferenceUpdate { it.copy(invertLeftStick = enabled) }
            }
        }
        viewModelScope.launch {
            preferences.invertRightStick.collect { enabled ->
                applyGlobalInterfacePreferenceUpdate { it.copy(invertRightStick = enabled) }
            }
        }
        viewModelScope.launch {
            preferences.invertLeftStickHorizontal.collect { enabled ->
                applyGlobalInterfacePreferenceUpdate { it.copy(invertLeftStickHorizontal = enabled) }
            }
        }
        viewModelScope.launch {
            preferences.invertRightStickHorizontal.collect { enabled ->
                applyGlobalInterfacePreferenceUpdate { it.copy(invertRightStickHorizontal = enabled) }
            }
        }
        viewModelScope.launch {
            preferences.gamepadLeftStickSensitivity.collect { value ->
                _uiState.value = _uiState.value.copy(gamepadLeftStickSensitivity = value)
            }
        }
        viewModelScope.launch {
            preferences.gamepadRightStickSensitivity.collect { value ->
                _uiState.value = _uiState.value.copy(gamepadRightStickSensitivity = value)
            }
        }
        viewModelScope.launch {
            preferences.gamepadLeftStickNegativeDeadzone.collect { value ->
                applyGlobalRuntimePreferenceUpdate { it.copy(gamepadLeftStickNegativeDeadzone = value) }
            }
        }
        viewModelScope.launch {
            preferences.gamepadRightStickNegativeDeadzone.collect { value ->
                applyGlobalRuntimePreferenceUpdate { it.copy(gamepadRightStickNegativeDeadzone = value) }
            }
        }
        viewModelScope.launch {
            preferences.gamepadLeftStickAntiDeadzone.collect { value ->
                applyGlobalRuntimePreferenceUpdate { it.copy(gamepadLeftStickAntiDeadzone = value) }
            }
        }
        viewModelScope.launch {
            preferences.gamepadRightStickAntiDeadzone.collect { value ->
                applyGlobalRuntimePreferenceUpdate { it.copy(gamepadRightStickAntiDeadzone = value) }
            }
        }
        viewModelScope.launch {
            preferences.gamepadLeftStickCurve.collect { value ->
                applyGlobalRuntimePreferenceUpdate { it.copy(gamepadLeftStickCurve = value) }
            }
        }
        viewModelScope.launch {
            preferences.gamepadRightStickCurve.collect { value ->
                applyGlobalRuntimePreferenceUpdate { it.copy(gamepadRightStickCurve = value) }
            }
        }
        viewModelScope.launch {
            preferences.gamepadRightStickUpToR2.collect { enabled ->
                applyGlobalRuntimePreferenceUpdate { it.copy(gamepadRightStickUpToR2 = enabled) }
            }
        }
        viewModelScope.launch {
            preferences.gamepadRightStickDownToL2.collect { enabled ->
                applyGlobalRuntimePreferenceUpdate { it.copy(gamepadRightStickDownToL2 = enabled) }
            }
        }
        viewModelScope.launch {
            preferences.gamepadButtonHaptics.collect { enabled ->
                applyGlobalRuntimePreferenceUpdate { it.copy(gamepadButtonHaptics = enabled) }
            }
        }
        viewModelScope.launch {
            preferences.confirmSaveLoadActions.collect { enabled ->
                applyGlobalRuntimePreferenceUpdate { it.copy(confirmSaveLoadActions = enabled) }
            }
        }
        viewModelScope.launch {
            preferences.backButtonExitsGame.collect { enabled ->
                _uiState.value = _uiState.value.copy(backButtonExitsGame = enabled)
            }
        }
        viewModelScope.launch {
            preferences.keepScreenOn.collect { enabled ->
                applyGlobalInterfacePreferenceUpdate { it.copy(keepScreenOn = enabled) }
            }
        }
        viewModelScope.launch {
            preferences.renderer.collect { value ->
                applyGlobalRuntimePreferenceUpdate { it.copy(renderer = value) }
            }
        }
        viewModelScope.launch {
            preferences.upscaleMultiplier.collect { value ->
                applyGlobalRuntimePreferenceUpdate { it.copy(upscale = value) }
            }
        }
        viewModelScope.launch {
            preferences.aspectRatio.collect { value ->
                applyGlobalRuntimePreferenceUpdate { it.copy(aspectRatio = value) }
            }
        }
        viewModelScope.launch {
            preferences.localMultiplayerMode.collect { value ->
                applyGlobalRuntimePreferenceUpdate { it.copy(localMultiplayerMode = value) }
            }
        }
        viewModelScope.launch {
            preferences.displayCrop.collect { value ->
                applyGlobalRuntimePreferenceUpdate { it.copy(displayCrop = value) }
            }
        }
        viewModelScope.launch {
            preferences.enableFastBoot.collect { value ->
                applyGlobalRuntimePreferenceUpdate { it.copy(enableFastBoot = value) }
            }
        }
        viewModelScope.launch {
            preferences.enableCheats.collect { value ->
                applyGlobalRuntimePreferenceUpdate { it.copy(enableCheats = value) }
            }
        }
        viewModelScope.launch {
            preferences.frameSkip.collect { value ->
                applyGlobalRuntimePreferenceUpdate { it.copy(frameSkip = value) }
            }
        }
        viewModelScope.launch {
            preferences.textureFiltering.collect { value ->
                applyGlobalRuntimePreferenceUpdate { it.copy(textureFiltering = value) }
            }
        }
        viewModelScope.launch {
            preferences.enableWidescreenPatches.collect { value ->
                applyGlobalRuntimePreferenceUpdate { it.copy(widescreenPatches = value) }
            }
        }
        viewModelScope.launch {
            preferences.patchDatabaseRevision
                .distinctUntilChanged()
                .drop(1)
                .collect {
                    val state = _uiState.value
                    if (state.isRunning || state.isPaused) {
                        withContext(Dispatchers.IO) { syncCheatsForCurrentGame() }
                    }
                }
        }
        viewModelScope.launch {
            preferences.frameLimitEnabled.collect { enabled ->
                applyGlobalRuntimePreferenceUpdate { it.copy(frameLimitEnabled = enabled) }
            }
        }
        viewModelScope.launch {
            preferences.targetFps.collect { value ->
                applyGlobalRuntimePreferenceUpdate { it.copy(targetFps = value) }
            }
        }
        viewModelScope.launch {
            preferences.racingMode.collect { enabled ->
                applyGlobalRuntimePreferenceUpdate { it.copy(racingMode = enabled) }
            }
        }
        viewModelScope.launch {
            preferences.stickyButtons.collect { buttons ->
                applyGlobalRuntimePreferenceUpdate { it.copy(stickyButtons = buttons) }
            }
        }
        viewModelScope.launch {
            preferences.touchscreenRightStick.collect { enabled ->
                applyGlobalRuntimePreferenceUpdate { it.copy(touchscreenRightStick = enabled) }
            }
        }
        viewModelScope.launch {
            preferences.touchscreenRightStickSensitivity.collect { value ->
                applyGlobalRuntimePreferenceUpdate { it.copy(touchscreenRightStickSensitivity = value) }
            }
        }
        viewModelScope.launch {
            preferences.touchscreenLeftStick.collect { enabled ->
                applyGlobalRuntimePreferenceUpdate { it.copy(touchscreenLeftStick = enabled) }
            }
        }
        viewModelScope.launch {
            preferences.touchscreenLeftStickSensitivity.collect { value ->
                applyGlobalRuntimePreferenceUpdate { it.copy(touchscreenLeftStickSensitivity = value) }
            }
        }
        viewModelScope.launch {
            preferences.touchHaptics.collect { enabled ->
                applyGlobalRuntimePreferenceUpdate { it.copy(touchHaptics = enabled) }
            }
        }
        viewModelScope.launch {
            preferences.touchHapticsPreset.collect { value ->
                applyGlobalRuntimePreferenceUpdate { it.copy(touchHapticsPreset = value) }
            }
        }
        viewModelScope.launch {
            preferences.touchHapticsStrength.collect { value ->
                applyGlobalRuntimePreferenceUpdate { it.copy(touchHapticsStrength = value) }
            }
        }
        viewModelScope.launch { preferences.gyroMode.collect { value -> applyGlobalRuntimePreferenceUpdate { it.copy(gyroMode = value) } } }
        viewModelScope.launch { preferences.gyroSensitivity.collect { value -> applyGlobalRuntimePreferenceUpdate { it.copy(gyroSensitivity = value) } } }
        viewModelScope.launch { preferences.gyroSmoothing.collect { value -> applyGlobalRuntimePreferenceUpdate { it.copy(gyroSmoothing = value) } } }
        viewModelScope.launch { preferences.gyroInvertX.collect { value -> applyGlobalRuntimePreferenceUpdate { it.copy(gyroInvertX = value) } } }
        viewModelScope.launch { preferences.gyroInvertY.collect { value -> applyGlobalRuntimePreferenceUpdate { it.copy(gyroInvertY = value) } } }
        viewModelScope.launch {
            preferences.autoSaveEnabled.collect { enabled ->
                applyGlobalInterfacePreferenceUpdate { it.copy(autoSaveEnabled = enabled) }
            }
        }
        viewModelScope.launch {
            preferences.autoSaveIntervalMinutes.collect { value ->
                applyGlobalInterfacePreferenceUpdate { it.copy(autoSaveIntervalMinutes = value.coerceIn(1, 999)) }
            }
        }

        viewModelScope.launch {
            while (isActive) {
                delay(1_000.milliseconds)
                pollNativePerformanceMetrics()
            }
        }
        viewModelScope.launch {
            while (isActive) {
                delay(1_000.milliseconds)
                tickActivePlayTimeAndAutoSave()
            }
        }
        syncNativePerformanceOverlayState(_uiState.value)
    }

    private fun tickActivePlayTimeAndAutoSave() {
        val state = _uiState.value
        if (!state.isRunning || state.isStarting || state.isPaused || state.showMenu || isShuttingDown ||
            EmulatorBridge.runtimeFailure.value != null) {
            return
        }

        val nextPlayTimeMs = state.activePlayTimeMs + 1_000L
        _uiState.value = state.copy(activePlayTimeMs = nextPlayTimeMs)
        playTimeSessionTracker.onActiveTick(nextPlayTimeMs)

        if (shouldTrackCurrentProfilePlayTime) {
            pendingPlayTimeSyncMs += 1_000L
            if (pendingPlayTimeSyncMs >= PLAY_TIME_LOCAL_CACHE_INTERVAL_MS) {
                schedulePlayTimeSync()
            }
        }

        val intervalMs = state.autoSaveIntervalMinutes.coerceIn(1, 999) * 60_000L
        if (!state.autoSaveEnabled ||
            state.isActionInProgress ||
            state.isAutoSaveInProgress ||
            nextPlayTimeMs - lastAutoSavePlayTimeMs < intervalMs
        ) {
            return
        }

        lastAutoSavePlayTimeMs = nextPlayTimeMs
        performAutoSave()
    }

    private fun schedulePlayTimeSync() {
        if (playTimeSyncJob?.isActive == true) return
        playTimeSyncJob = viewModelScope.launch {
            try {
                withContext(Dispatchers.IO) {
                    cachePendingPlayTime()
                    flushCachedPlayTimeIfDue(force = false)
                }
            } finally {
                playTimeSyncJob = null
            }
        }
    }

    private suspend fun cachePendingPlayTime() {
        playTimeSyncMutex.withLock {
            if (!shouldTrackCurrentProfilePlayTime) {
                pendingPlayTimeSyncMs = 0L
                shouldCountCurrentProfileSession = false
                return@withLock
            }
            val durationMs = pendingPlayTimeSyncMs
            if (durationMs <= 0L) return@withLock
            val path = currentGamePath
            val title = currentGameTitle
            val serial = currentGameSerial.takeIf { it.isNotBlank() }
            val coverArtPath = currentGameCoverArtPath
            pendingPlayTimeSyncMs = 0L
            val cached = runCatching {
                playTimeSyncCacheRepository.add(
                    PlayerPlayTimeDelta(
                        gamePath = path,
                        title = title,
                        serial = serial,
                        coverArtPath = coverArtPath,
                        durationMs = durationMs,
                        sessionCount = if (shouldCountCurrentProfileSession) 1L else 0L
                    )
                )
            }.isSuccess
            if (cached) {
                shouldCountCurrentProfileSession = false
            } else {
                pendingPlayTimeSyncMs += durationMs
            }
        }
    }

    private suspend fun flushCachedPlayTimeIfDue(force: Boolean) {
        val nowMs = System.currentTimeMillis()
        val lastSyncAtMs = maxOf(lastCloudPlayTimeSyncAtMs, playTimeSyncCacheRepository.getLastCloudSyncAtMs())
        if (!force && nowMs - lastSyncAtMs < PLAY_TIME_CLOUD_SYNC_INTERVAL_MS) {
            return
        }
        if (!playerProfileRepository.hasSignedInUser()) {
            return
        }
        val entries = playTimeSyncCacheRepository.drain()
        if (entries.isEmpty()) return
        val synced = runCatching {
            playerProfileRepository.recordPlayTimeBatch(entries)
        }.isSuccess
        if (synced) {
            lastCloudPlayTimeSyncAtMs = nowMs
            playTimeSyncCacheRepository.setLastCloudSyncAtMs(nowMs)
        } else {
            playTimeSyncCacheRepository.restore(entries)
        }
    }

    private suspend fun syncPendingPlayTime(forceCloud: Boolean = true) {
        cachePendingPlayTime()
        flushCachedPlayTimeIfDue(force = forceCloud)
    }

    private fun syncCachedPlayTimeInBackground(forceCloud: Boolean = true) {
        val app = getApplication<Application>() as EmuCoreRApp
        app.applicationScope.launch {
            flushCachedPlayTimeIfDue(force = forceCloud)
        }
    }

    private fun performAutoSave() {
        viewModelScope.launch(Dispatchers.IO) {
            saveAutoSaveSlot(allowWhileMenu = false, allowPaused = false, showActionProgress = false)
        }
    }

    private suspend fun saveAutoSaveSlot(
        allowWhileMenu: Boolean,
        allowPaused: Boolean,
        showActionProgress: Boolean
    ): Boolean {
        val path = currentGamePath ?: return false
        val previousModified = saveStateLastModified(path, AUTO_SAVE_SLOT)
        val before = _uiState.value
        _uiState.value = before.copy(
            isAutoSaveInProgress = true,
            isActionInProgress = if (showActionProgress) true else before.isActionInProgress,
            actionLabel = if (showActionProgress) "saving" else before.actionLabel
        )
        val scheduled = lifecycleMutex.withLock {
            val state = _uiState.value
            if (isShuttingDown ||
                !state.isRunning ||
                (!allowPaused && state.isPaused) ||
                (!allowWhileMenu && state.showMenu)
            ) {
                false
            } else {
                try {
                    EmulatorBridge.saveState(AUTO_SAVE_SLOT)
                } catch (_: Exception) {
                    false
                }
            }
        }
        val success = scheduled && waitForSaveStateUpdate(path, AUTO_SAVE_SLOT, previousModified)
        val after = _uiState.value
        _uiState.value = after.copy(
            isAutoSaveInProgress = false,
            isActionInProgress = if (showActionProgress) false else after.isActionInProgress,
            actionLabel = if (showActionProgress) null else after.actionLabel
        )
        refreshSaveStateMetadata()
        AppAnalytics.logSaveStateAction(action = "save", automatic = true, success = success)
        return success
    }

    private var companionPerformanceRequested = false

    internal fun setCompanionPerformanceRequested(requested: Boolean) {
        if (companionPerformanceRequested != requested) {
            companionPerformanceRequested = requested
            syncNativePerformanceOverlayState(_uiState.value)
        }
    }

    private fun pollNativePerformanceMetrics() {
        val state = _uiState.value
        if (!state.isRunning || isShuttingDown || state.isPaused || (!state.showFps && !companionPerformanceRequested)) return
        val raw = NativeApp.getPerformanceMetricsSnapshot().orEmpty()
        if (raw.isBlank()) return

        val parts = raw.split('\n', limit = 3)
        if (parts.size < 3) return
        val fps = parts[0].toFloatOrNull() ?: return
        val speedPercent = parts[1].toFloatOrNull() ?: return
        val overlayText = replacePerformanceGpuName(
            replacePerformanceCpuName(parts[2], performanceCpuName),
            performanceGpuName
        )
        _uiState.value = state.copy(
            performanceOverlayText = overlayText,
            fps = "%.1f".format(fps),
            speedPercent = speedPercent
        )
    }

    fun startEmulation(
        path: String?,
        slotToLoad: Int? = null,
        bootToBios: Boolean = false,
        bootSmokeProbe: Boolean = false,
        autotestMode: Boolean = false,
        rendererOverride: Int? = null
    ) {
        val analyticsLaunchType = when {
            bootSmokeProbe -> "smoke_test"
            autotestMode -> "autotest"
            bootToBios -> "bios"
            else -> "game"
        }
        Log.i(
            TAG,
            "startEmulation requested path=$path bootBios=$bootToBios bootSmoke=$bootSmokeProbe autotest=$autotestMode"
        )
        if (_uiState.value.isStarting) {
            Log.w(TAG, "startEmulation skipped because another start is in progress")
            return
        }
        val normalizedSlotToLoad = slotToLoad?.let { normalizeSaveSlot(it) }
        val hasPendingStateLoad = !bootToBios && !bootSmokeProbe && normalizedSlotToLoad != null
        cancelPendingStart = false
        pausedForBackground = false
        if (pendingPlayTimeSyncMs > 0L) {
            val _ = runCatching {
                kotlinx.coroutines.runBlocking(Dispatchers.IO) {
                    cachePendingPlayTime()
                }
            }
        }
        currentGamePath = if (bootToBios) null else path?.takeIf { it.isNotBlank() }
        // Read the per-game touch profile synchronously so the very first rendered frame
        // already uses it; otherwise the global layout flashes while the game is starting.
        val launchProfile = if (!bootToBios && !autotestMode) {
            currentGamePath?.let(perGameSettingsRepository::get)
        } else {
            null
        }
        currentTouchControlsLayoutProfile = launchProfile?.touchControlsLayout
        currentCustomTouchControlsProfile = launchProfile?.customTouchControls
        setInterfaceSettingsProfile(launchProfile?.interfaceSettings)
        currentGameCoverArtPath = null
        lastAutoSavePlayTimeMs = 0L
        pendingPlayTimeSyncMs = 0L
        shouldCountCurrentProfileSession = false
        shouldTrackCurrentProfilePlayTime = false
        playTimeSessionTracker.finish(_uiState.value.activePlayTimeMs)
        _uiState.value = _uiState.value
            .copy(
                activePlayTimeMs = 0L,
                currentSlotLastModified = 0L,
                currentSlotPreviewPath = null,
                autoSaveLastModified = 0L,
                autoSavePreviewPath = null,
                isAutoSaveInProgress = false
            )
            .withTouchControlsProfile(
                layout = currentTouchControlsLayoutProfile,
                customControls = currentCustomTouchControlsProfile
            )
            .let { applyInterfaceSettings(it) }

        viewModelScope.launch(Dispatchers.IO) {
            _uiState.value = _uiState.value.copy(
                statusMessage = "status_preparing"
            )

            if (_uiState.value.isRunning || EmulatorBridge.hasValidVm()) {
                performShutdown()
                delay(300.milliseconds)
            }

            var finalLaunchPath: String? = null
            lifecycleMutex.withLock {
                if (isShuttingDown || cancelPendingStart) return@launch

                _uiState.value = _uiState.value.copy(
                    isStarting = true,
                    statusMessage = "status_checking_bios"
                )

                val config = loadLaunchConfig()
                val renderer = rendererOverride ?: config.renderer
                Log.i(
                    TAG,
                    "Launch config loaded bios=${config.biosPath} renderer=$renderer override=${rendererOverride != null}"
                )

                if (!autotestMode) {
                    val resolvedBiosPath = DocumentPathResolver.prepareBiosDirectory(getApplication(), config.biosPath)
                        ?: config.biosPath?.let(DocumentPathResolver::resolveDirectoryPath)
                    val biosDirExists = !resolvedBiosPath.isNullOrBlank() && File(resolvedBiosPath).exists()
                    val biosLooksUsable = BiosValidator.hasUsableBiosFiles(getApplication(), config.biosPath)
                    if (!biosDirExists || !biosLooksUsable) {
                        AppAnalytics.logEmulationStartFailed(analyticsLaunchType, "bios_missing")
                        _uiState.value = _uiState.value.copy(
                            isStarting = false,
                            statusMessage = null,
                            toastMessage = "bios_missing"
                        )
                        delay(2500.milliseconds)
                        _uiState.value = _uiState.value.copy(toastMessage = null)
                        return@withLock
                    }
                }

                _uiState.value = _uiState.value.copy(
                    statusMessage = "status_applying_config"
                )
                delay(200.milliseconds)

                EmulatorBridge.applyRuntimeConfig(
                    biosPath = config.biosPath,
                    emulatorDataPath = config.emulatorDataPath,
                    memoryCardSlot1 = config.memoryCardSlot1,
                    memoryCardSlot2 = config.memoryCardSlot2,
                    renderer = renderer,
                    upscaleMultiplier = config.upscaleMultiplier,
                    aspectRatio = config.aspectRatio,
                    displayCrop = config.displayCrop,
                    audioVolume = config.audioVolume,
                    audioMuted = config.audioMuted,
                    audioOutputLatencyMs = config.audioOutputLatencyMs,
                    audioMinimalOutputLatency = config.audioMinimalOutputLatency,
                    enableFastBoot = config.enableFastBoot,
                    frameSkip = config.frameSkip,
                    frameLimitEnabled = config.frameLimitEnabled,
                    targetFps = config.targetFps,
                    textureFiltering = config.textureFiltering,
                    shaderChainEnabled = config.shaderChainEnabled,
                    shaderChainPreset = config.shaderChainPreset,
                    widescreenPatches = config.widescreenPatches,
                    enableIcacheEmulation = config.enableIcacheEmulation,
                    cdReadAhead = config.cdReadAhead,
                    enableCddaAudio = config.enableCddaAudio,
                    multitapMode = config.multitapMode
                )
                refreshShaderBrowserSelection()

                _uiState.value = _uiState.value.copy(
                    statusMessage = "status_loading_game"
                )
                delay(200.milliseconds)

                val launchPath = try {
                    when {
                        bootToBios -> ""
                        path.isNullOrBlank() -> null
                        path.startsWith("content://") && DocumentPathResolver.getDisplayName(getApplication(), path)
                            .substringAfterLast('.', "").equals("elf", ignoreCase = true) ->
                                DocumentPathResolver.prepareElfLaunchPath(getApplication(), path)
                        else -> DocumentPathResolver.prepareGameLaunchPath(getApplication(), path)
                    }
                } catch (error: Exception) {
                    // Provider quirks must surface as "launch path error", not as
                    // an app crash on the coroutine worker.
                    Log.e(TAG, "Unable to prepare the launch path for $path", error)
                    CrashLogger.logError(TAG, "Unable to prepare the launch path", error)
                    null
                }

                if (!bootToBios && launchPath.isNullOrBlank()) {
                    AppAnalytics.logEmulationStartFailed(analyticsLaunchType, "path_unavailable")
                    _uiState.value = _uiState.value.copy(
                        isStarting = false,
                        statusMessage = null,
                        toastMessage = "launch_path_error"
                    )
                    delay(2500.milliseconds)
                    _uiState.value = _uiState.value.copy(toastMessage = null)
                    return@withLock
                }

                finalLaunchPath = launchPath
                Log.i(TAG, "Prepared launch path=$launchPath originalPath=$path bootBios=$bootToBios")
                // Button remaps follow the game: its own profile, or the global one.
                val _ = runCatching {
                    InputRemapRepository(getApplication())
                        .activateGame(if (autotestMode || bootToBios) null else activePerGameKey())
                }
                if (bootToBios) {
                    currentGameTitle = "PlayStation BIOS"
                    currentGamePath = null
                    currentGameSerial = ""
                    currentGameRegionLabel = ""
                    currentGameCoverArtPath = null
                    currentGameCrc = ""
                    currentGameSource = "bios_only"
                    shouldCountCurrentProfileSession = false
                    shouldTrackCurrentProfilePlayTime = false
                    pendingPerGameCoreOptions = emptyMap()
                    setInterfaceSettingsProfile(null)
                    _uiState.value = _uiState.value.copy(
                        currentGameTitle = currentGameTitle,
                        currentGameSubtitle = currentGameSubtitle(),
                        currentGameCoverPath = currentGameCoverArtPath,
                        gameSettingsProfileActive = false,
                        perGameCoreOptions = emptyMap(),
                        cheatsGameKey = null,
                        availableCheats = emptyList()
                    )
                } else if (autotestMode) {
                    val safePath = path.orEmpty()
                    currentGameTitle = File(safePath).nameWithoutExtension.ifBlank { "Autotest ELF" }
                    currentGameSerial = ""
                    currentGameRegionLabel = ""
                    currentGameCoverArtPath = null
                    currentGameCrc = ""
                    currentGameSource = "autotest_elf"
                    shouldCountCurrentProfileSession = false
                    shouldTrackCurrentProfilePlayTime = false
                    pendingPerGameCoreOptions = emptyMap()
                    setInterfaceSettingsProfile(null)
                    _uiState.value = _uiState.value.copy(
                        currentGameTitle = currentGameTitle,
                        currentGameSubtitle = currentGameSubtitle(),
                        currentGameCoverPath = currentGameCoverArtPath,
                        gameSettingsProfileActive = false,
                        perGameCoreOptions = emptyMap(),
                        cheatsGameKey = null,
                        availableCheats = emptyList()
                    )
                } else {
                    val safePath = path.orEmpty()
                    val existingProfile = currentGamePath?.let(perGameSettingsRepository::get)
                    currentTouchControlsLayoutProfile = existingProfile?.touchControlsLayout
                    currentCustomTouchControlsProfile = existingProfile?.customTouchControls
                    setInterfaceSettingsProfile(existingProfile?.interfaceSettings)
                    val metadata = EmulatorBridge.getGameMetadata(safePath)
                    currentGameTitle = EmulatorBridge.cleanGameDisplayTitle(metadata.title, safePath)
                    currentGameSerial = metadata.serial?.takeIf { it.isNotBlank() }
                        ?: resolveSerialFromTitle(currentGameTitle, safePath).orEmpty()
                    currentGameRegionLabel = resolveRegionLabel(currentGameSerial, safePath)
                    currentGameCoverArtPath = gameRepository.findCoverForGame(
                        path = safePath,
                        context = getApplication(),
                        serial = currentGameSerial.takeIf { it.isNotBlank() },
                        title = currentGameTitle
                    )
                    currentGameCrc = metadata.serialWithCrc.extractCrc().orEmpty()
                    currentGameSource = when {
                        safePath.startsWith("content://") -> "content_uri"
                        launchPath?.startsWith("/") == true -> "file"
                        else -> "unknown"
                    }
                    shouldTrackCurrentProfilePlayTime = !bootSmokeProbe
                    shouldCountCurrentProfileSession = shouldTrackCurrentProfilePlayTime
                    val sessionPath = currentGamePath ?: safePath
                    if (shouldTrackCurrentProfilePlayTime && sessionPath.isNotBlank()) {
                        playTimeSessionTracker.begin(
                            gamePath = sessionPath,
                            serial = currentGameSerial,
                            title = currentGameTitle,
                            coverArtPath = currentGameCoverArtPath
                        )
                    }
                    pendingPerGameCoreOptions = (
                        existingProfile
                            ?: safePath.takeIf { it.isNotBlank() }?.let(perGameSettingsRepository::get)
                        )?.coreOptions.orEmpty()
                        .filterKeys { !EcrCoreOptions.isManagedKey(it) }
                    refreshCurrentGameCheats(metadata, config.enableCheats)
                    _uiState.value = _uiState.value.copy(
                        currentGameTitle = currentGameTitle,
                        currentGameSubtitle = currentGameSubtitle(),
                        currentGameCoverPath = currentGameCoverArtPath,
                        gameSettingsProfileActive = existingProfile != null,
                        perGameCoreOptions = pendingPerGameCoreOptions
                    )
                    syncCurrentGameProfileMetadata()
                    if (!bootSmokeProbe) {
                        DiscordIntegration.setPlaying(
                            title = currentGameTitle,
                            serial = currentGameSerial.takeIf { it.isNotBlank() }
                        )
                    }
                }
                _uiState.value = _uiState.value.copy(
                    customTouchControls = currentCustomTouchControlsProfile
                        ?: preferences.customTouchControls.first()
                )
                updateCrashContext(
                    launchState = "starting",
                    launchPath = path
                )

                _uiState.value = _uiState.value.copy(
                    isRunning = true,
                    isStarting = false,
                    statusMessage = "status_starting_core"
                )
                refreshSaveStateMetadata()
                if (!autotestMode && !bootSmokeProbe && !bootToBios && !path.isNullOrBlank()) {
                    preferences.markGameLaunched(
                        path = path,
                        title = currentGameTitle.ifBlank {
                            DocumentPathResolver.getDisplayName(getApplication(), path).substringBeforeLast('.')
                        },
                        serial = currentGameSerial.takeIf { it.isNotBlank() }
                    )
                }

                val liveRuntime = loadLiveRuntimeSnapshot()
                val overlaySnapshot = preferences.overlayLayoutSnapshot.first()
                globalInterfaceSettings = preferences.readInterfaceSettings()

                val runtimeState = _uiState.value.copy(
                    showFps = liveRuntime.showFps,
                    fpsOverlayMode = liveRuntime.fpsOverlayMode,
                    confirmSaveLoadActions = liveRuntime.confirmSaveLoadActions,
                    backButtonExitsGame = liveRuntime.backButtonExitsGame,
                    renderer = liveRuntime.renderer,
                    upscale = liveRuntime.upscale,
                    aspectRatio = liveRuntime.aspectRatio,
                    localMultiplayerMode = liveRuntime.localMultiplayerMode,
                    displayCrop = liveRuntime.displayCrop,
                    enableFastBoot = liveRuntime.enableFastBoot,
                    enableCheats = liveRuntime.enableCheats,
                    frameSkip = liveRuntime.frameSkip,
                    textureFiltering = liveRuntime.textureFiltering,
                    widescreenPatches = liveRuntime.widescreenPatches,
                    frameLimitEnabled = liveRuntime.frameLimitEnabled,
                    racingMode = liveRuntime.racingMode,
                    stickyButtons = liveRuntime.stickyButtons,
                    touchscreenRightStick = liveRuntime.touchscreenRightStick,
                    touchscreenRightStickSensitivity = liveRuntime.touchscreenRightStickSensitivity,
                    touchscreenLeftStick = liveRuntime.touchscreenLeftStick,
                    touchscreenLeftStickSensitivity = liveRuntime.touchscreenLeftStickSensitivity,
                    touchHaptics = liveRuntime.touchHaptics,
                    touchHapticsPreset = liveRuntime.touchHapticsPreset,
                    touchHapticsStrength = liveRuntime.touchHapticsStrength,
                    touchControlVisualStyle = liveRuntime.touchControlVisualStyle,
                    touchControlPressEffect = liveRuntime.touchControlPressEffect,
                    gyroMode = liveRuntime.gyroMode,
                    gyroSensitivity = liveRuntime.gyroSensitivity,
                    gyroSmoothing = liveRuntime.gyroSmoothing,
                    gyroInvertX = liveRuntime.gyroInvertX,
                    gyroInvertY = liveRuntime.gyroInvertY,
                    gamepadRightStickUpToR2 = liveRuntime.gamepadRightStickUpToR2,
                    gamepadRightStickDownToL2 = liveRuntime.gamepadRightStickDownToL2,
                    gamepadButtonHaptics = liveRuntime.gamepadButtonHaptics,
                    gamepadStickDeadzone = liveRuntime.gamepadStickDeadzone,
                    gamepadLeftStickSensitivity = liveRuntime.gamepadLeftStickSensitivity,
                    gamepadRightStickSensitivity = liveRuntime.gamepadRightStickSensitivity,
                    gamepadLeftStickNegativeDeadzone = liveRuntime.gamepadLeftStickNegativeDeadzone,
                    gamepadRightStickNegativeDeadzone = liveRuntime.gamepadRightStickNegativeDeadzone,
                    gamepadLeftStickAntiDeadzone = liveRuntime.gamepadLeftStickAntiDeadzone,
                    gamepadRightStickAntiDeadzone = liveRuntime.gamepadRightStickAntiDeadzone,
                    gamepadLeftStickCurve = liveRuntime.gamepadLeftStickCurve,
                    gamepadRightStickCurve = liveRuntime.gamepadRightStickCurve,
                    gamepadBindingsByPad = liveRuntime.gamepadBindingsByPad,
                    autoSaveOnExit = liveRuntime.autoSaveOnExit,
                    autoLoadOnStart = liveRuntime.autoLoadOnStart,
                    targetFps = liveRuntime.targetFps,
                    enableIcacheEmulation = liveRuntime.enableIcacheEmulation,
                    cdReadAhead = liveRuntime.cdReadAhead,
                    enableCddaAudio = liveRuntime.enableCddaAudio,
                    multitapMode = liveRuntime.multitapMode
                )
                val overlayState = runtimeState.withOverlayLayoutSnapshot(overlaySnapshot)
                _uiState.value = applyInterfaceSettings(
                    currentTouchControlsLayoutProfile?.let { overlayState.withTouchControlsLayout(it) } ?: overlayState
                )
                syncNativePerformanceOverlayState(_uiState.value)
                syncGamepadRuntimeSettings(_uiState.value)
                refreshKeyboardMouseOverride()
                if (_uiState.value.gameSettingsProfileActive) {
                    val state = _uiState.value
                    GamepadManager.applyPerGameOverrides(
                        bindingsByPad = state.gamepadBindingsByPad,
                        deadzone = state.gamepadStickDeadzone,
                        leftSensitivity = state.gamepadLeftStickSensitivity,
                        rightSensitivity = state.gamepadRightStickSensitivity,
                        leftNegativeDeadzone = state.gamepadLeftStickNegativeDeadzone,
                        rightNegativeDeadzone = state.gamepadRightStickNegativeDeadzone,
                        leftAntiDeadzone = state.gamepadLeftStickAntiDeadzone,
                        rightAntiDeadzone = state.gamepadRightStickAntiDeadzone,
                        leftStickCurve = state.gamepadLeftStickCurve,
                        rightStickCurve = state.gamepadRightStickCurve
                    )
                }
                updateCrashContext(
                    launchState = "starting",
                    launchPath = path
                )
            }

            if (hasPendingStateLoad) {
                viewModelScope.launch(Dispatchers.IO) {
                    var vmReadyWaitFrames = 0
                    while (vmReadyWaitFrames < 60 && isActive) {
                        try {
                            if (EmulatorBridge.hasValidVm()) break
                        } catch (_: Exception) { }
                        delay(250.milliseconds)
                        vmReadyWaitFrames++
                    }
                    if (!isActive) return@launch

                    if (!EmulatorBridge.hasValidVm()) {
                        _uiState.value = _uiState.value.copy(
                            statusMessage = null,
                            toastMessage = "load_failed"
                        )
                        delay(2500.milliseconds)
                        if (_uiState.value.toastMessage == "load_failed") {
                            _uiState.value = _uiState.value.copy(toastMessage = null)
                        }
                        return@launch
                    }

                    delay(500.milliseconds)
                    val loaded = EmulatorBridge.loadState(normalizedSlotToLoad)
                    AppAnalytics.logSaveStateAction(action = "load", automatic = false, success = loaded)
                    _uiState.value = _uiState.value.copy(
                        isRunning = true,
                        isPaused = false,
                        statusMessage = if (loaded) "status_running" else null,
                        toastMessage = if (loaded) null else "load_failed"
                    )
                    refreshSaveStateMetadata()
                    delay(2000.milliseconds)
                    if (_uiState.value.statusMessage == "status_running") {
                        _uiState.value = _uiState.value.copy(statusMessage = null)
                    }
                    if (_uiState.value.toastMessage == "load_failed") {
                        delay(500.milliseconds)
                        if (_uiState.value.toastMessage == "load_failed") {
                            _uiState.value = _uiState.value.copy(toastMessage = null)
                        }
                    }
                }
            }

            val pathToLaunch = finalLaunchPath ?: return@launch

            if (cancelPendingStart) {
                _uiState.value = _uiState.value.copy(
                    isRunning = false,
                    isStarting = false,
                    statusMessage = null
                )
                return@launch
            }

            if (!hasPendingStateLoad) {
                viewModelScope.launch(Dispatchers.IO) {
                    var waitFrames = 0
                    while (waitFrames < 60 && isActive) {
                        if (EmulatorBridge.hasValidVm()) {
                            if (tryAutoLoadOnStart()) {
                                break
                            }
                            _uiState.value = _uiState.value.copy(statusMessage = "status_running")
                            delay(2000.milliseconds)
                            if (_uiState.value.statusMessage == "status_running") {
                                _uiState.value = _uiState.value.copy(statusMessage = null)
                            }
                            break
                        }
                        delay(250.milliseconds)
                        waitFrames++
                    }
                }
            }

            val started = try {
                EmulatorBridge.startEmulation(
                    pathToLaunch,
                    saveStateIdentityPath = currentGamePath,
                    allowBiosBoot = bootToBios
                )
            } catch (error: Exception) {
                Log.e(TAG, "EmulatorBridge.startEmulation failed", error)
                false
            }
            Log.i(TAG, "EmulatorBridge.startEmulation returned $started path=$pathToLaunch")
            if (started) {
                AppAnalytics.logEmulationStarted(
                    launchType = analyticsLaunchType,
                    renderer = _uiState.value.renderer,
                    upscaleMultiplier = _uiState.value.upscale,
                    saveStateLoad = hasPendingStateLoad
                )
            } else {
                AppAnalytics.logEmulationStartFailed(analyticsLaunchType, "native_start")
            }
            if (started) {
                RetroAchievementsRepository.get(getApplication()).onGameStarted(pathToLaunch)
                syncCheatsForCurrentGame()
                // Per-game core options win over the global store.
                pendingPerGameCoreOptions.forEach { (coreKey, coreValue) ->
                    NativeApp.applyCoreOption(coreKey, coreValue)
                }
                syncPadAnalogModeForLaunch()
                if (!bootToBios && !bootSmokeProbe && !autotestMode) {
                    maybeShowActivePatchNotice()
                }
            }
            updateCrashContext(
                launchState = if (started) "running" else "launch_failed",
                launchPath = path
            )

            if (!started &&
                !_uiState.value.isPaused &&
                !cancelPendingStart &&
                !isShuttingDown
            ) {
                _uiState.value = _uiState.value.copy(
                    isRunning = false,
                    statusMessage = null,
                    toastMessage = "launch_failed"
                )
                delay(2500.milliseconds)
                _uiState.value = _uiState.value.copy(toastMessage = null)
            }
        }
    }

    /**
     * Turbo from the quick dock (a toggle) or the Select hotkey (while held): the speed limit is
     * lifted for this session only and the saved frame-limit choice comes back when it ends.
     */
    fun setFastForwardHeld(held: Boolean) {
        val state = _uiState.value
        if (state.fastForwardLatched == held) return
        if (held && !state.isRunning) return
        _uiState.value = state.copy(fastForwardLatched = held)
        viewModelScope.launch {
            EmulatorBridge.setFrameLimitEnabled(if (held) false else _uiState.value.frameLimitEnabled)
        }
    }

    fun togglePause() {
        val state = _uiState.value
        if (state.showMenu) {
            closeMenu()
            return
        }

        val isPaused = state.isPaused
        pausedForBackground = false
        _uiState.value = _uiState.value.copy(
            isPaused = !isPaused,
            showMenu = if (isPaused) false else _uiState.value.showMenu
        )
        DiscordIntegration.setPaused(!isPaused)
        updateCrashContext(launchState = if (!isPaused) "paused" else "running")
        viewModelScope.launch(Dispatchers.IO) {
            try {
                if (isPaused) {
                    EmulatorBridge.resume()
                } else {
                    EmulatorBridge.pause()
                }
            } catch (_: Exception) { }
        }
    }

    fun toggleMenu() {
        val showMenu = !_uiState.value.showMenu
        if (showMenu) {
            pausedForBackground = false
            EmulatorBridge.resetKeyStatus()
            refreshSaveStateMetadata()
            _uiState.value = _uiState.value.copy(showMenu = true, isPaused = true)
            DiscordIntegration.setPaused(true)
            updateCrashContext(launchState = "paused")
            viewModelScope.launch(Dispatchers.IO) {
                try {
                    EmulatorBridge.pause()
                } catch (_: Exception) { }
            }
        } else {
            closeMenu()
        }
    }

    fun swapDisc(uri: Uri) {
        viewModelScope.launch(Dispatchers.IO) {
            val context = getApplication<Application>()
            val displayName = DocumentPathResolver.getDisplayName(context, uri.toString())
            val readable = runCatching {
                context.contentResolver.openFileDescriptor(uri, "r")?.use { descriptor ->
                    descriptor.statSize != 0L
                } ?: false
            }.getOrDefault(false)

            if (!SetupValidator.isSupportedDiscImageName(displayName) || !readable) {
                _uiState.value = _uiState.value.copy(toastMessage = "disc_swap_invalid")
                delay(2500.milliseconds)
                if (_uiState.value.toastMessage == "disc_swap_invalid") {
                    _uiState.value = _uiState.value.copy(toastMessage = null)
                }
                return@launch
            }

            val _ = runCatching {
                context.contentResolver.takePersistableUriPermission(
                    uri,
                    Intent.FLAG_GRANT_READ_URI_PERMISSION
                )
            }

            _uiState.value = _uiState.value.copy(
                isActionInProgress = true,
                actionLabel = "swapping_disc"
            )
            val success = lifecycleMutex.withLock {
                if (isShuttingDown || !_uiState.value.isRunning) {
                    false
                } else {
                    EmulatorBridge.changeDisc(uri.toString())
                }
            }

            // Rejected replacements keep the mounted image and guest state.
            // Resume the game so it can observe a successful tray cycle.
            val _ = runCatching { EmulatorBridge.resume() }
            pausedForBackground = false
            _uiState.value = _uiState.value.copy(
                isPaused = false,
                showMenu = false,
                isActionInProgress = false,
                actionLabel = null,
                toastMessage = if (success) "disc_swap_success" else "disc_swap_failed"
            )
            DiscordIntegration.setPaused(false)
            updateCrashContext(launchState = "running")
            delay(3000.milliseconds)
            val expectedToast = if (success) "disc_swap_success" else "disc_swap_failed"
            if (_uiState.value.toastMessage == expectedToast) {
                _uiState.value = _uiState.value.copy(toastMessage = null)
            }
        }
    }

    private fun closeMenu() {
        pausedForBackground = false
        _uiState.value = _uiState.value.copy(showMenu = false, isPaused = false)
        DiscordIntegration.setPaused(false)
        updateCrashContext(launchState = "running")
        viewModelScope.launch(Dispatchers.IO) {
            try {
                EmulatorBridge.resume()
            } catch (_: Exception) { }
        }
    }

    fun toggleControlsVisibility() {
        viewModelScope.launch {
            val newValue = !_uiState.value.controlsVisible
            persistInterfaceSetting("overlayShow", { it.copy(overlayShow = newValue) }) {
                preferences.setOverlayShow(newValue)
            }
        }
    }

    /**
     * Applies a ECR core option while a game session is running.
     *
     * Core options edited in-game belong to the running game, so they are stored
     * in that game's profile instead of the global core-option store. A change
     * made while the core is live (BIOS only) still persists globally.
     */
    fun setCoreOption(key: String, value: String) {
        viewModelScope.launch {
            val gameKey = activePerGameKey()
            if (gameKey == null) {
                NativeApp.setCoreOption(key, value)
                return@launch
            }
            NativeApp.applyCoreOption(key, value)
            val existing = perGameSettingsRepository.get(gameKey)
            val coreOptions = (existing?.coreOptions ?: emptyMap()) + (key to value)
            val profile = existing?.copy(coreOptions = coreOptions)
                ?: PerGameSettings(
                    gameKey = gameKey,
                    gameTitle = resolvePerGameTitle(_uiState.value),
                    gameSerial = currentGameSerial.takeIf { it.isNotBlank() },
                    coreOptions = coreOptions,
                    providedKeys = setOf("coreOptions")
                )
            perGameSettingsRepository.save(profile)
            pendingPerGameCoreOptions =
                coreOptions.filterKeys { !EcrCoreOptions.isManagedKey(it) }
            _uiState.value = _uiState.value.copy(
                gameSettingsProfileActive = true,
                perGameCoreOptions = pendingPerGameCoreOptions
            )
        }
    }

    fun setOverlayScale(value: Int) {
        viewModelScope.launch {
            persistInterfaceSetting("overlayScale", { it.copy(overlayScale = value.coerceIn(50, 150)) }) {
                preferences.setOverlayScale(value)
            }
        }
    }

    fun setOverlayOpacity(value: Int) {
        viewModelScope.launch {
            val normalized = value.coerceIn(
                AppPreferences.OVERLAY_OPACITY_MIN,
                AppPreferences.OVERLAY_OPACITY_MAX
            )
            persistInterfaceSetting("overlayOpacity", { it.copy(overlayOpacity = normalized) }) {
                preferences.setOverlayOpacity(value)
            }
        }
    }

    fun setHideOverlayOnGamepad(enabled: Boolean) {
        viewModelScope.launch {
            persistInterfaceSetting("hideOverlayOnGamepad", { it.copy(hideOverlayOnGamepad = enabled) }) {
                preferences.setHideOverlayOnGamepad(enabled)
            }
        }
    }

    fun setCompactControls(enabled: Boolean) {
        viewModelScope.launch {
            preferences.setCompactControls(enabled)
            _uiState.value = _uiState.value.copy(compactControls = enabled)
        }
    }

    fun setKeepScreenOn(enabled: Boolean) {
        viewModelScope.launch {
            persistInterfaceSetting("keepScreenOn", { it.copy(keepScreenOn = enabled) }) {
                preferences.setKeepScreenOn(enabled)
            }
        }
    }

    fun setStickScale(value: Int) {
        viewModelScope.launch {
            val scaledValue = value.coerceIn(
                AppPreferences.OVERLAY_CONTROL_SCALE_MIN,
                AppPreferences.OVERLAY_CONTROL_SCALE_MAX
            )
            val current = _uiState.value
            val updatedLayouts = current.controlLayouts.toMutableMap()
            listOf("left_stick", "right_stick").forEach { id ->
                val existing = updatedLayouts[id]
                if (existing != null) {
                    updatedLayouts[id] = existing.copy(scale = scaledValue)
                }
            }
            persistTouchControlsLayout(
                current.copy(
                    stickScale = scaledValue,
                    controlLayouts = updatedLayouts
                )
            )
        }
    }

    fun setLeftStickSensitivity(value: Int) {
        viewModelScope.launch {
            val normalized = value.coerceIn(50, 200)
            persistInterfaceSetting("leftStickSensitivity", { it.copy(leftStickSensitivity = normalized) }) {
                preferences.setLeftStickSensitivity(normalized)
            }
        }
    }

    fun setRightStickSensitivity(value: Int) {
        viewModelScope.launch {
            val normalized = value.coerceIn(50, 200)
            persistInterfaceSetting("rightStickSensitivity", { it.copy(rightStickSensitivity = normalized) }) {
                preferences.setRightStickSensitivity(normalized)
            }
        }
    }

    fun setInvertLeftStick(enabled: Boolean) {
        viewModelScope.launch {
            persistInterfaceSetting("invertLeftStick", { it.copy(invertLeftStick = enabled) }) {
                preferences.setInvertLeftStick(enabled)
            }
        }
    }

    fun setInvertRightStick(enabled: Boolean) {
        viewModelScope.launch {
            persistInterfaceSetting("invertRightStick", { it.copy(invertRightStick = enabled) }) {
                preferences.setInvertRightStick(enabled)
            }
        }
    }

    fun setInvertLeftStickHorizontal(enabled: Boolean) {
        viewModelScope.launch {
            persistInterfaceSetting("invertLeftStickHorizontal", { it.copy(invertLeftStickHorizontal = enabled) }) {
                preferences.setInvertLeftStickHorizontal(enabled)
            }
        }
    }

    fun setInvertRightStickHorizontal(enabled: Boolean) {
        viewModelScope.launch {
            persistInterfaceSetting("invertRightStickHorizontal", { it.copy(invertRightStickHorizontal = enabled) }) {
                preferences.setInvertRightStickHorizontal(enabled)
            }
        }
    }

    fun setGamepadStickDeadzone(value: Int) {
        viewModelScope.launch {
            val normalized = value.coerceIn(0, 35)
            preferences.setGamepadStickDeadzone(normalized)
            _uiState.value = _uiState.value.copy(gamepadStickDeadzone = normalized)
        }
    }

    fun setGamepadLeftStickSensitivity(value: Int) {
        viewModelScope.launch {
            val normalized = value.coerceIn(50, 200)
            preferences.setGamepadLeftStickSensitivity(normalized)
            _uiState.value = _uiState.value.copy(gamepadLeftStickSensitivity = normalized)
        }
    }

    fun setGamepadRightStickSensitivity(value: Int) {
        viewModelScope.launch {
            val normalized = value.coerceIn(50, 200)
            preferences.setGamepadRightStickSensitivity(normalized)
            _uiState.value = _uiState.value.copy(gamepadRightStickSensitivity = normalized)
        }
    }

    fun setGamepadLeftStickNegativeDeadzone(value: Int) {
        viewModelScope.launch {
            val normalized = value.coerceIn(0, AppPreferences.GAMEPAD_STICK_NEGATIVE_DEADZONE_MAX)
            val finalState = persistRuntimeState(_uiState.value.copy(gamepadLeftStickNegativeDeadzone = normalized)) {
                preferences.setGamepadLeftStickNegativeDeadzone(normalized)
            }
            syncGamepadStickTuning(finalState)
        }
    }

    fun setGamepadRightStickNegativeDeadzone(value: Int) {
        viewModelScope.launch {
            val normalized = value.coerceIn(0, AppPreferences.GAMEPAD_STICK_NEGATIVE_DEADZONE_MAX)
            val finalState = persistRuntimeState(_uiState.value.copy(gamepadRightStickNegativeDeadzone = normalized)) {
                preferences.setGamepadRightStickNegativeDeadzone(normalized)
            }
            syncGamepadStickTuning(finalState)
        }
    }

    fun setGamepadLeftStickAntiDeadzone(value: Int) {
        viewModelScope.launch {
            val normalized = value.coerceIn(0, AppPreferences.GAMEPAD_STICK_ANTI_DEADZONE_MAX)
            val finalState = persistRuntimeState(_uiState.value.copy(gamepadLeftStickAntiDeadzone = normalized)) {
                preferences.setGamepadLeftStickAntiDeadzone(normalized)
            }
            syncGamepadStickTuning(finalState)
        }
    }

    fun setGamepadRightStickAntiDeadzone(value: Int) {
        viewModelScope.launch {
            val normalized = value.coerceIn(0, AppPreferences.GAMEPAD_STICK_ANTI_DEADZONE_MAX)
            val finalState = persistRuntimeState(_uiState.value.copy(gamepadRightStickAntiDeadzone = normalized)) {
                preferences.setGamepadRightStickAntiDeadzone(normalized)
            }
            syncGamepadStickTuning(finalState)
        }
    }

    fun setGamepadLeftStickCurve(value: Int) {
        viewModelScope.launch {
            val normalized = value.coerceIn(AppPreferences.GAMEPAD_STICK_CURVE_MIN, AppPreferences.GAMEPAD_STICK_CURVE_MAX)
            val finalState = persistRuntimeState(_uiState.value.copy(gamepadLeftStickCurve = normalized)) {
                preferences.setGamepadLeftStickCurve(normalized)
            }
            syncGamepadStickTuning(finalState)
        }
    }

    fun setGamepadRightStickCurve(value: Int) {
        viewModelScope.launch {
            val normalized = value.coerceIn(AppPreferences.GAMEPAD_STICK_CURVE_MIN, AppPreferences.GAMEPAD_STICK_CURVE_MAX)
            val finalState = persistRuntimeState(_uiState.value.copy(gamepadRightStickCurve = normalized)) {
                preferences.setGamepadRightStickCurve(normalized)
            }
            syncGamepadStickTuning(finalState)
        }
    }

    /**
     * Pushes the per-stick tuning (negative/anti deadzone, response curve) of an active
     * per-game profile to the gamepad pipeline. Without a profile the global DataStore
     * collectors in [GamepadManager] already apply the new values.
     */
    private fun syncGamepadStickTuning(state: EmulationUiState) {
        if (!state.gameSettingsProfileActive) return
        GamepadManager.applyPerGameOverrides(
            bindingsByPad = null,
            deadzone = null,
            leftSensitivity = null,
            rightSensitivity = null,
            leftNegativeDeadzone = state.gamepadLeftStickNegativeDeadzone,
            rightNegativeDeadzone = state.gamepadRightStickNegativeDeadzone,
            leftAntiDeadzone = state.gamepadLeftStickAntiDeadzone,
            rightAntiDeadzone = state.gamepadRightStickAntiDeadzone,
            leftStickCurve = state.gamepadLeftStickCurve,
            rightStickCurve = state.gamepadRightStickCurve
        )
    }

    fun setGamepadRightStickUpToR2(enabled: Boolean) {
        viewModelScope.launch {
            val newState = _uiState.value.copy(gamepadRightStickUpToR2 = enabled)
            persistRuntimeState(newState) {
                preferences.setGamepadRightStickUpToR2(enabled)
            }
            syncGamepadRightStickTriggerMapping(newState)
        }
    }

    fun setGamepadRightStickDownToL2(enabled: Boolean) {
        viewModelScope.launch {
            val newState = _uiState.value.copy(gamepadRightStickDownToL2 = enabled)
            persistRuntimeState(newState) {
                preferences.setGamepadRightStickDownToL2(enabled)
            }
            syncGamepadRightStickTriggerMapping(newState)
        }
    }

    fun setTouchscreenRightStick(enabled: Boolean) {
        viewModelScope.launch {
            persistRuntimeState(_uiState.value.copy(touchscreenRightStick = enabled)) {
                preferences.setTouchscreenRightStick(enabled)
            }
        }
    }

    fun setTouchscreenRightStickSensitivity(value: Int) {
        viewModelScope.launch {
            val normalized = value.coerceIn(
                AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MIN,
                AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MAX
            )
            persistRuntimeState(_uiState.value.copy(touchscreenRightStickSensitivity = normalized)) {
                preferences.setTouchscreenRightStickSensitivity(normalized)
            }
        }
    }

    fun setTouchscreenLeftStick(enabled: Boolean) {
        viewModelScope.launch {
            persistRuntimeState(_uiState.value.copy(touchscreenLeftStick = enabled)) {
                preferences.setTouchscreenLeftStick(enabled)
            }
        }
    }

    fun setTouchscreenLeftStickSensitivity(value: Int) {
        viewModelScope.launch {
            val normalized = value.coerceIn(
                AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MIN,
                AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MAX
            )
            persistRuntimeState(_uiState.value.copy(touchscreenLeftStickSensitivity = normalized)) {
                preferences.setTouchscreenLeftStickSensitivity(normalized)
            }
        }
    }

    fun setGamepadBindingsByPad(bindingsByPad: Map<Int, Map<String, Int>>) {
        viewModelScope.launch {
            val newState = _uiState.value.copy(gamepadBindingsByPad = bindingsByPad)
            _uiState.value = newState
            GamepadManager.applyPerGameOverrides(
                bindingsByPad = bindingsByPad,
                deadzone = null,
                leftSensitivity = null,
                rightSensitivity = null
            )
        }
    }

    fun toggleLeftInputMode() {
        viewModelScope.launch {
            val current = _uiState.value

            // Keep the DualShock: hiding the touch stick only stops stick input,
            // it must not demote the port to a digital pad (which kills rumble).
            NativeApp.setPadAnalogMode(0, true)

            // Two-state cycle: the selected stick swaps with its own dedicated D-pad,
            // which mirrors the stick position. The main D-pad stays untouched.
            val toggled = current.toTouchControlsLayoutProfile()
                .toggleStick(AppPreferences.DEFAULT_STICK_TOGGLE_TARGET)

            persistTouchControlsLayout(
                current.copy(controlLayouts = toggled.controlLayouts)
            )
        }
    }

    fun updateTouchControlOffset(controlId: String, offset: Pair<Float, Float>) {
        viewModelScope.launch {
            val current = _uiState.value
            val updatedLayouts = current.controlLayouts.toMutableMap()
            val defaults = AppPreferences.defaultOverlayControlLayouts(current.stickScale)
            val control = updatedLayouts[controlId] ?: defaults[controlId] ?: OverlayControlLayout()
            updatedLayouts[controlId] = control.copy(offset = offset)
            persistTouchControlsLayout(current.copy(controlLayouts = updatedLayouts))
        }
    }

    fun updateTouchControlOffsets(offsets: Map<String, Pair<Float, Float>>) {
        if (offsets.isEmpty()) return
        viewModelScope.launch {
            val current = _uiState.value
            val updatedLayouts = current.controlLayouts.toMutableMap()
            val defaults = AppPreferences.defaultOverlayControlLayouts(current.stickScale)
            offsets.forEach { (controlId, offset) ->
                val control = updatedLayouts[controlId] ?: defaults[controlId] ?: OverlayControlLayout()
                updatedLayouts[controlId] = control.copy(offset = offset)
            }
            persistTouchControlsLayout(current.copy(controlLayouts = updatedLayouts))
        }
    }

    fun updateTouchControlScale(controlId: String, scale: Int) {
        viewModelScope.launch {
            val current = _uiState.value
            val updatedLayouts = current.controlLayouts.toMutableMap()
            val defaults = AppPreferences.defaultOverlayControlLayouts(current.stickScale)
            val control = updatedLayouts[controlId] ?: defaults[controlId] ?: OverlayControlLayout()
            updatedLayouts[controlId] = control.copy(
                scale = scale.coerceIn(
                    AppPreferences.OVERLAY_CONTROL_SCALE_MIN,
                    AppPreferences.OVERLAY_CONTROL_SCALE_MAX
                )
            )
            persistTouchControlsLayout(current.copy(controlLayouts = updatedLayouts))
        }
    }

    fun updateTouchControlWidthScale(controlId: String, widthScale: Int) {
        viewModelScope.launch {
            val current = _uiState.value
            val updatedLayouts = current.controlLayouts.toMutableMap()
            val defaults = AppPreferences.defaultOverlayControlLayouts(current.stickScale)
            val control = updatedLayouts[controlId] ?: defaults[controlId] ?: OverlayControlLayout()
            updatedLayouts[controlId] = control.copy(widthScale = widthScale.coerceIn(100, 240))
            persistTouchControlsLayout(current.copy(controlLayouts = updatedLayouts))
        }
    }

    fun updateTouchControlOpacity(controlId: String, opacity: Int) {
        viewModelScope.launch {
            val current = _uiState.value
            val updatedLayouts = current.controlLayouts.toMutableMap()
            val defaults = AppPreferences.defaultOverlayControlLayouts(current.stickScale)
            val control = updatedLayouts[controlId] ?: defaults[controlId] ?: OverlayControlLayout()
            updatedLayouts[controlId] = control.copy(
                opacity = opacity.coerceIn(
                    AppPreferences.OVERLAY_CONTROL_OPACITY_MIN,
                    AppPreferences.OVERLAY_CONTROL_OPACITY_MAX
                )
            )
            persistTouchControlsLayout(current.copy(controlLayouts = updatedLayouts))
        }
    }

    fun updateTouchControlCombo(controlId: String, secondaryActionId: String?) {
        viewModelScope.launch {
            val current = _uiState.value
            val updatedLayouts = current.controlLayouts.toMutableMap()
            val defaults = AppPreferences.defaultOverlayControlLayouts(current.stickScale)
            val control = updatedLayouts[controlId] ?: defaults[controlId] ?: OverlayControlLayout()
            updatedLayouts[controlId] = control.copy(
                secondaryActionId = secondaryActionId
                    ?.takeIf { it in CustomTouchControl.ALLOWED_ACTION_IDS }
                    ?.takeUnless { it == overlayControlActionId(controlId) }
            )
            persistTouchControlsLayout(current.copy(controlLayouts = updatedLayouts))
        }
    }

    fun setTouchControlVisible(controlId: String, visible: Boolean) {
        viewModelScope.launch {
            val current = _uiState.value
            val updatedLayouts = current.controlLayouts.toMutableMap()
            val defaults = AppPreferences.defaultOverlayControlLayouts(current.stickScale)
            val control = updatedLayouts[controlId] ?: defaults[controlId] ?: OverlayControlLayout()
            updatedLayouts[controlId] = control.copy(visible = visible)
            persistTouchControlsLayout(current.copy(controlLayouts = updatedLayouts))
        }
    }

    fun setTouchStickSurfaceMode(controlId: String, enabled: Boolean) {
        if (controlId != "left_stick" && controlId != "right_stick") return
        viewModelScope.launch {
            val current = _uiState.value
            val updatedLayouts = current.controlLayouts.toMutableMap()
            val defaults = AppPreferences.defaultOverlayControlLayouts(current.stickScale)
            val control = updatedLayouts[controlId] ?: defaults[controlId] ?: OverlayControlLayout()
            updatedLayouts[controlId] = control.copy(surfaceOnly = enabled)
            persistTouchControlsLayout(current.copy(controlLayouts = updatedLayouts))
        }
    }

    /** Replaces the whole layout of the current scope (editor undo/redo and saved layouts). */
    fun restoreTouchControlsLayout(layouts: Map<String, OverlayControlLayout>, library: CustomTouchControlLibrary) {
        viewModelScope.launch {
            persistTouchControlsLayout(_uiState.value.copy(controlLayouts = layouts))
            val sanitized = library.sanitized()
            if (sanitized != _uiState.value.customTouchControls) setCustomTouchControls(sanitized)
        }
    }

    fun resetTouchControlsLayout() {
        viewModelScope.launch {
            resetTouchControlsLayoutForCurrentScope()
        }
    }

    fun setCustomTouchControls(library: CustomTouchControlLibrary) {
        viewModelScope.launch {
            val sanitized = library.sanitized()
            val gameKey = activePerGameKey()
            if (gameKey != null) {
                withContext(Dispatchers.IO) {
                    val existing = perGameSettingsRepository.get(gameKey)
                    perGameSettingsRepository.save(
                        existing.withCustomTouchControls(
                            gameKey = gameKey,
                            gameTitle = resolvePerGameTitle(_uiState.value),
                            gameSerial = currentGameSerial.takeIf { it.isNotBlank() },
                            library = sanitized
                        )
                    )
                }
                currentCustomTouchControlsProfile = sanitized
                _uiState.value = _uiState.value.copy(
                    customTouchControls = sanitized,
                    gameSettingsProfileActive = true
                )
            } else {
                currentCustomTouchControlsProfile = null
                preferences.setCustomTouchControls(sanitized)
                _uiState.value = _uiState.value.copy(customTouchControls = sanitized)
            }
        }
    }

    fun toggleFpsVisibility() {
        viewModelScope.launch {
            val newValue = !_uiState.value.showFps
            persistRuntimeState(_uiState.value.copy(showFps = newValue)) {
                preferences.setShowFps(newValue)
            }
        }
    }

    fun setFpsOverlayMode(mode: Int) {
        viewModelScope.launch {
            persistRuntimeState(_uiState.value.copy(fpsOverlayMode = mode)) {
                preferences.setFpsOverlayMode(mode)
            }
        }
    }

    fun setFpsOverlayCorner(corner: Int) {
        viewModelScope.launch {
            persistInterfaceSetting("fpsOverlayCorner", { it.copy(fpsOverlayCorner = corner) }) {
                preferences.setFpsOverlayCorner(corner)
            }
        }
    }

    fun setRenderer(renderer: Int) {
        viewModelScope.launch {
            if (!EmulatorBridge.setRenderer(renderer)) return@launch
            // A renderer switch recreates the core session, which drops the
            // per-game core-option overrides applied after the last launch.
            pendingPerGameCoreOptions.forEach { (key, value) -> NativeApp.applyCoreOption(key, value) }
            val newState = _uiState.value.copy(renderer = renderer)
            persistRuntimeState(newState) {
                preferences.setRenderer(renderer)
            }
            updateCrashContext()
        }
    }

    fun setUpscale(upscale: Float) {
        viewModelScope.launch {
            val normalizedUpscale = normalizeUpscale(upscale)
            val newState = _uiState.value.copy(upscale = normalizedUpscale)
            persistRuntimeState(newState) {
                preferences.setUpscaleMultiplier(normalizedUpscale)
            }
            EmulatorBridge.setUpscaleMultiplier(normalizedUpscale)
            updateCrashContext()
        }
    }

    fun setAspectRatio(value: Int) {
        viewModelScope.launch {
            persistRuntimeState(_uiState.value.copy(aspectRatio = value)) {
                preferences.setAspectRatio(value)
            }
            EmulatorBridge.setAspectRatio(value)
            updateCrashContext()
        }
    }

    fun setLocalMultiplayerMode(value: Int) {
        viewModelScope.launch {
            val normalized = value.coerceIn(
                AppPreferences.LOCAL_MULTIPLAYER_OFF,
                AppPreferences.LOCAL_MULTIPLAYER_HORIZONTAL_CROP_SWAPPED
            )
            persistRuntimeState(_uiState.value.copy(localMultiplayerMode = normalized)) {
                preferences.setLocalMultiplayerMode(normalized)
            }
            updateCrashContext()
        }
    }

    fun setDisplayCrop(value: DisplayCrop) {
        viewModelScope.launch {
            val crop = value.sanitized()
            persistRuntimeState(_uiState.value.copy(displayCrop = crop)) {
                preferences.setDisplayCrop(crop)
            }
            EmulatorBridge.setDisplayCrop(crop)
            updateCrashContext()
        }
    }

    fun setFpsOverlayScale(scale: Int) {
        viewModelScope.launch {
            persistInterfaceSetting("fpsOverlayScale", { it.copy(fpsOverlayScale = scale) }) {
                preferences.setFpsOverlayScale(scale)
            }
        }
    }

    fun setFpsOverlayMetrics(metrics: Int) {
        viewModelScope.launch {
            persistInterfaceSetting("fpsOverlayMetrics", { it.copy(fpsOverlayMetrics = metrics) }) {
                preferences.setFpsOverlayMetrics(metrics)
            }
        }
    }

    fun setEnableCheats(enabled: Boolean) {
        viewModelScope.launch {
            persistRuntimeState(_uiState.value.copy(enableCheats = enabled)) {
                preferences.setEnableCheats(enabled)
            }
            EmulatorBridge.setSetting("EmuCore", "EnableCheats", "bool", enabled.toString())
            withContext(Dispatchers.IO) {
                syncCheatsForCurrentGame()
            }
            updateCrashContext()
        }
    }

    fun setCheatEnabled(blockId: String, enabled: Boolean) {
        viewModelScope.launch(Dispatchers.IO) {
            val currentState = _uiState.value
            val gameKey = currentState.cheatsGameKey ?: return@launch
            val updatedBlocks = currentState.availableCheats.map { block ->
                if (block.id == blockId) block.copy(enabled = enabled) else block
            }
            // Only this ID is written, so toggles made in the cheat manager
            // (which share the same state file) are preserved.
            cheatRepository.setBlockEnabled(gameKey, blockId, enabled)
            persistRuntimeState(_uiState.value.copy(
                availableCheats = updatedBlocks,
                enableCheats = true
            )) {
                preferences.setEnableCheats(true)
            }
            syncCheatsForCurrentGame(gameKey)
            EmulatorBridge.setSetting("EmuCore", "EnableCheats", "bool", "true")
        }
    }

    /** Enables or disables every cheat in a group (category) at once. */
    fun setCheatGroupEnabled(blockIds: Collection<String>, enabled: Boolean) {
        if (blockIds.isEmpty()) return
        viewModelScope.launch(Dispatchers.IO) {
            val currentState = _uiState.value
            val gameKey = currentState.cheatsGameKey ?: return@launch
            val idSet = blockIds.toSet()
            val updatedBlocks = currentState.availableCheats.map { block ->
                if (block.id in idSet) block.copy(enabled = enabled) else block
            }
            cheatRepository.setBlocksEnabled(gameKey, idSet, enabled)
            persistRuntimeState(_uiState.value.copy(
                availableCheats = updatedBlocks,
                enableCheats = true
            )) {
                preferences.setEnableCheats(true)
            }
            syncCheatsForCurrentGame(gameKey)
            EmulatorBridge.setSetting("EmuCore", "EnableCheats", "bool", "true")
        }
    }

    /** Enables or disables every installed cheat at once. */
    fun setAllCheatsEnabled(enabled: Boolean) {
        viewModelScope.launch(Dispatchers.IO) {
            val currentState = _uiState.value
            val gameKey = currentState.cheatsGameKey ?: return@launch
            if (currentState.availableCheats.isEmpty()) return@launch
            val updatedBlocks = currentState.availableCheats.map { block -> block.copy(enabled = enabled) }
            cheatRepository.setBlocksEnabled(
                gameKey = gameKey,
                blockIds = currentState.availableCheats.map { it.id },
                enabled = enabled
            )
            if (enabled) {
                persistRuntimeState(_uiState.value.copy(
                    availableCheats = updatedBlocks,
                    enableCheats = true
                )) {
                    preferences.setEnableCheats(true)
                }
                EmulatorBridge.setSetting("EmuCore", "EnableCheats", "bool", "true")
            } else {
                _uiState.value = _uiState.value.copy(availableCheats = updatedBlocks)
            }
            syncCheatsForCurrentGame(gameKey)
        }
    }

    /**
     * Re-reads the installed cheats from storage so changes made in the cheat
     * manager (or a freshly installed pack) are reflected in the in-game menu.
     */
    fun refreshAvailableCheats() {
        viewModelScope.launch(Dispatchers.IO) {
            val path = currentGamePath
            val metadata = path?.takeIf { it.isNotBlank() }?.let { EmulatorBridge.getGameMetadata(it) }
            val serial = currentGameSerial.takeIf { it.isNotBlank() }
                ?: metadata?.serial?.takeIf { it.isNotBlank() }
                .orEmpty()
            val crc = currentGameCrc.takeIf { it.isNotBlank() }
                ?: metadata?.serialWithCrc.extractCrc()
                .orEmpty()
            val keys = linkedSetOf<String>()
            metadata?.let { keys.addAll(cheatLookupKeys(it)) }
            if (serial.isNotBlank() && crc.isNotBlank()) keys.add("${serial}_$crc")
            if (crc.isNotBlank()) keys.add(crc)
            if (serial.isNotBlank()) keys.add(serial)
            val config = cheatRepository.getGameConfig(
                gameKeys = keys.toList(),
                serial = serial,
                crc = crc.takeIf { it.isNotBlank() }
            ) ?: return@launch
            _uiState.value = _uiState.value.copy(
                cheatsGameKey = config.gameKey,
                availableCheats = config.blocks
            )
            if (!_uiState.value.enableCheats) return@launch
            syncCheatsForCurrentGame(config.gameKey)
        }
    }

    /**
     * Loads the preset catalog and re-resolves the effective shader selection.
     * Called when the in-game Shaders tab is opened so a shader changed in the
     * game manager (or the app-wide setting) is shown immediately.
     */
    fun refreshShaderBrowser() {
        if (shaderBrowserJob?.isActive == true || shaderPackInstallJob?.isActive == true) return
        val generation = ++shaderBrowserRefreshGeneration
        _shaderBrowser.update { it.copy(loading = true, message = null) }
        shaderBrowserJob = viewModelScope.launch(Dispatchers.IO) {
            val selection = loadShaderSelection()
            val presets = runCatching { retroArchShaderRepository.listPresets() }.getOrDefault(emptyList())
            val installed = runCatching { retroArchShaderRepository.hasInstalledPack() }.getOrDefault(false)
            _shaderBrowser.update { current ->
                if (current.busy || generation != shaderBrowserRefreshGeneration) {
                    // A pack install started while the scan was running; do not
                    // replace its progress with the pre-install catalog.
                    current.copy(loading = false, selection = selection)
                } else {
                    current.copy(
                        loading = false,
                        presets = presets,
                        installed = installed,
                        selection = selection
                    )
                }
            }
        }
    }

    private suspend fun refreshShaderBrowserSelection() {
        val selection = loadShaderSelection()
        _shaderBrowser.update { it.copy(selection = selection) }
    }

    private suspend fun loadShaderSelection(): ShaderChainSelection {
        val settings = preferences.settingsSnapshot.first()
        val profile = activePerGameKey()?.let(perGameSettingsRepository::get)
        return resolveShaderChainSelection(
            globalEnabled = settings.shaderChainEnabled,
            globalPreset = settings.shaderChainPreset,
            profile = profile
        )
    }

    /** Downloads the official RetroArch Slang shader pack from inside the game. */
    fun downloadOfficialShaderPack() {
        if (shaderPackInstallJob?.isActive == true || _shaderBrowser.value.busy) return
        ++shaderBrowserRefreshGeneration
        _shaderBrowser.update {
            it.copy(
                busy = true,
                progress = ShaderPackInstallProgress(ShaderPackInstallStage.DOWNLOADING),
                message = null
            )
        }
        shaderPackInstallJob = viewModelScope.launch(Dispatchers.IO) {
            val result = runCatching {
                retroArchShaderRepository.downloadOfficialPack { progress ->
                    _shaderBrowser.update { it.copy(progress = progress) }
                }
            }
            finishShaderPackInstall(succeeded = result.isSuccess)
        }
    }

    /** Imports a user-provided shader-pack archive while the game is running. */
    fun importShaderPack(uri: Uri) {
        if (shaderPackInstallJob?.isActive == true || _shaderBrowser.value.busy) return
        ++shaderBrowserRefreshGeneration
        _shaderBrowser.update {
            it.copy(
                busy = true,
                progress = ShaderPackInstallProgress(ShaderPackInstallStage.INSTALLING),
                message = null
            )
        }
        shaderPackInstallJob = viewModelScope.launch(Dispatchers.IO) {
            val result = runCatching { retroArchShaderRepository.importArchive(uri) }
            finishShaderPackInstall(succeeded = result.isSuccess)
        }
    }

    private suspend fun finishShaderPackInstall(succeeded: Boolean) {
        val presets = runCatching { retroArchShaderRepository.listPresets() }.getOrDefault(emptyList())
        val installed = runCatching { retroArchShaderRepository.hasInstalledPack() }.getOrDefault(false)
        val selection = loadShaderSelection()
        _shaderBrowser.update {
            it.copy(
                busy = false,
                loading = false,
                progress = null,
                presets = presets,
                installed = installed,
                selection = selection,
                message = if (succeeded) ShaderPackMessage.Installed else ShaderPackMessage.Failed
            )
        }
    }

    /**
     * Selects a preset for the running game. The write always goes to the
     * per-game profile; the app-wide shader preference stays untouched.
     */
    fun selectShaderPreset(path: String) {
        val preset = path.trim()
        applyShaderChainUpdate(
            if (preset.isEmpty()) {
                ShaderChainUpdate.GameDisabled
            } else {
                ShaderChainUpdate.gameEnabled(preset)
            }
        )
    }

    /** Restores inheritance from the app-wide shader setting for this game. */
    fun useGlobalShaderSettings() {
        applyShaderChainUpdate(ShaderChainUpdate.InheritGlobal)
    }

    /**
     * Enables or disables the shader chain for the running game. Disabling
     * writes a game-only override but keeps the game preset so enabling the
     * switch again restores it; the global preference is never edited.
     */
    fun setInGameShadersEnabled(enabled: Boolean) {
        val selection = _shaderBrowser.value.selection
        if (!enabled) {
            applyShaderChainUpdate(
                ShaderChainUpdate(
                    overrideEnabled = false,
                    preset = selection.gamePreset
                )
            )
            return
        }
        val targetPreset = when {
            selection.usesGameProfile && selection.gamePreset.isNotEmpty() -> selection.gamePreset
            selection.globalPreset.isNotEmpty() -> selection.globalPreset
            selection.gamePreset.isNotEmpty() -> selection.gamePreset
            else -> return
        }
        val inheritGlobal = selection.globalEnabled &&
            selection.globalPreset.isNotEmpty() &&
            !(selection.usesGameProfile && selection.gamePreset.isNotEmpty())
        applyShaderChainUpdate(
            if (inheritGlobal) {
                ShaderChainUpdate.InheritGlobal
            } else {
                ShaderChainUpdate.gameEnabled(targetPreset)
            }
        )
    }

    private fun applyShaderChainUpdate(update: ShaderChainUpdate) {
        viewModelScope.launch(Dispatchers.IO) {
            shaderSelectionMutex.withLock {
                runCatching {
                    val gameKey = activePerGameKey()
                    if (gameKey != null) {
                        // Inheriting the global shader does not need a profile:
                        // do not create one just for returning to the default.
                        val hasProfile = perGameSettingsRepository.get(gameKey) != null
                        if (hasProfile || update.overrideEnabled != null) {
                            persistRuntimeState(_uiState.value, shaderChainUpdate = update)
                        }
                    } else {
                        // BIOS-only sessions have no per-game profile. The
                        // app-wide value is the only scope that can persist.
                        when (update.overrideEnabled) {
                            null -> Unit
                            true -> preferences.setShaderChain(true, update.preset)
                            false -> preferences.setShaderChain(false, "")
                        }
                    }
                    // Keep the app-wide "RetroArch shaders" switch in sync with
                    // a game profile that just enabled shaders. The global
                    // preset is intentionally left untouched: enabling it for
                    // other games would change the app-wide selection. When a
                    // global preset is already chosen but switched off, leave
                    // that deliberate choice alone.
                    if (gameKey != null && update.overrideEnabled == true) {
                        val globalSettings = preferences.settingsSnapshot.first()
                        if (!globalSettings.shaderChainEnabled && globalSettings.shaderChainPreset.isBlank()) {
                            preferences.setShaderChain(enabled = true, preset = "")
                        }
                    }
                    val selection = loadShaderSelection()
                    _shaderBrowser.update { it.copy(selection = selection, message = null) }
                    EmulatorBridge.setSetting(
                        "EmuCore/GS",
                        "ShaderChainEnabled",
                        "bool",
                        selection.effectiveEnabled.toString()
                    )
                    EmulatorBridge.setSetting(
                        "EmuCore/GS",
                        "ShaderChainPreset",
                        "string",
                        selection.effectivePreset
                    )
                }.onFailure { error ->
                    Log.w(TAG, "Could not apply the in-game shader selection", error)
                }
            }
        }
    }

    fun setFrameSkip(value: Int) {
        viewModelScope.launch {
            val newState = _uiState.value.copy(frameSkip = value)
            persistRuntimeState(newState) {
                preferences.setFrameSkip(value)
            }
            EmulatorBridge.setFrameSkip(value)
            updateCrashContext()
        }
    }

    fun toggleFrameLimit() {
        setFrameLimitEnabled(!_uiState.value.frameLimitEnabled)
    }

    fun setFrameLimitEnabled(enabled: Boolean) {
        viewModelScope.launch {
            persistRuntimeState(_uiState.value.copy(frameLimitEnabled = enabled, fastForwardLatched = false)) {
                preferences.setFrameLimitEnabled(enabled)
            }
            EmulatorBridge.setFrameLimitEnabled(enabled)
            updateCrashContext()
        }
    }

    fun setTargetFps(value: Int) {
        viewModelScope.launch {
            val clamped = if (value <= 0) 0 else value.coerceIn(20, 120)
            persistRuntimeState(_uiState.value.copy(targetFps = clamped)) {
                preferences.setTargetFps(clamped)
            }
            EmulatorBridge.setTargetFps(clamped)
            updateCrashContext()
        }
    }

    fun setTextureFiltering(value: Int) {
        viewModelScope.launch {
            val newState = _uiState.value.copy(textureFiltering = value)
            persistRuntimeState(newState) {
                preferences.setTextureFiltering(value)
            }
            EmulatorBridge.setSetting("EmuCore/GS", "filter", "int", value.toString())
            updateCrashContext()
        }
    }

    fun setEnableWidescreenPatches(enabled: Boolean) {
        viewModelScope.launch {
            val newState = _uiState.value.copy(widescreenPatches = enabled)
            persistRuntimeState(newState) {
                preferences.setEnableWidescreenPatches(enabled)
            }
            EmulatorBridge.setSetting("EmuCore", "EnableWideScreenPatches", "bool", enabled.toString())
            withContext(Dispatchers.IO) { syncCheatsForCurrentGame() }
            updateCrashContext()
        }
    }

    fun setEnableIcacheEmulation(enabled: Boolean) {
        viewModelScope.launch {
            val newState = _uiState.value.copy(enableIcacheEmulation = enabled)
            persistRuntimeState(newState) {
                preferences.setEnableIcacheEmulation(enabled)
            }
            EmulatorBridge.setSetting("EmuCoreR/CPU", "enableIcacheEmulation", "bool", enabled.toString())
            updateCrashContext()
        }
    }

    fun setCdReadAhead(value: Int) {
        viewModelScope.launch {
            val clamped = value.coerceIn(0, 333000)
            val newState = _uiState.value.copy(cdReadAhead = clamped)
            persistRuntimeState(newState) {
                preferences.setCdReadAhead(clamped)
            }
            EmulatorBridge.setSetting("EmuCoreR/CPU", "cdReadAhead", "int", clamped.toString())
            updateCrashContext()
        }
    }

    fun setEnableCddaAudio(enabled: Boolean) {
        viewModelScope.launch {
            val newState = _uiState.value.copy(enableCddaAudio = enabled)
            persistRuntimeState(newState) {
                preferences.setEnableCddaAudio(enabled)
            }
            EmulatorBridge.setSetting("EmuCoreR/Audio", "enableCddaAudio", "bool", enabled.toString())
            updateCrashContext()
        }
    }

    fun setAudioVolume(value: Int) {
        viewModelScope.launch {
            val clamped = value.coerceIn(AudioDefaults.VOLUME_MIN, AudioDefaults.VOLUME_MAX)
            val newState = _uiState.value.copy(audioVolume = clamped)
            persistRuntimeState(newState) {
                preferences.setAudioVolume(clamped)
            }
            EmulatorBridge.setSetting("Audio/Output", "Volume", "int", clamped.toString())
            updateCrashContext()
        }
    }

    fun setAudioMuted(muted: Boolean) {
        viewModelScope.launch {
            val newState = _uiState.value.copy(audioMuted = muted)
            persistRuntimeState(newState) {
                preferences.setAudioMuted(muted)
            }
            EmulatorBridge.setSetting("Audio/Output", "Mute", "bool", muted.toString())
            updateCrashContext()
        }
    }

    fun setMultitapMode(value: Int) {
        viewModelScope.launch {
            val clamped = value.coerceIn(0, 3)
            val newState = _uiState.value.copy(multitapMode = clamped)
            persistRuntimeState(newState) {
                preferences.setMultitapMode(clamped)
            }
            EmulatorBridge.setSetting("EmuCoreR/Input", "multitapMode", "int", clamped.toString())
            updateCrashContext()
        }
    }

    private fun applyOverlayLayoutSnapshot(snapshot: OverlayLayoutSnapshot) {
        globalInterfaceSettings = globalInterfaceSettings.withOverlayLayoutSnapshot(snapshot).sanitized()
        val overlayState = _uiState.value.withOverlayLayoutSnapshot(snapshot)
        _uiState.value = applyInterfaceSettings(
            currentTouchControlsLayoutProfile?.let { overlayState.withTouchControlsLayout(it) } ?: overlayState
        )
    }

    private fun EmulationUiState.withOverlayLayoutSnapshot(snapshot: OverlayLayoutSnapshot): EmulationUiState {
        return copy(
            overlayScale = snapshot.overlayScale,
            overlayOpacity = snapshot.overlayOpacity,
            hideOverlayOnGamepad = snapshot.hideOverlayOnGamepad,
            dpadOffset = snapshot.dpadOffset,
            lstickOffset = snapshot.lstickOffset,
            rstickOffset = snapshot.rstickOffset,
            actionOffset = snapshot.actionOffset,
            lbtnOffset = snapshot.lbtnOffset,
            rbtnOffset = snapshot.rbtnOffset,
            centerOffset = snapshot.centerOffset,
            stickScale = snapshot.stickScale,
            leftStickSensitivity = snapshot.leftStickSensitivity,
            rightStickSensitivity = snapshot.rightStickSensitivity,
            invertLeftStick = snapshot.invertLeftStick,
            invertRightStick = snapshot.invertRightStick,
            invertLeftStickHorizontal = snapshot.invertLeftStickHorizontal,
            invertRightStickHorizontal = snapshot.invertRightStickHorizontal,
            stickSurfaceMode = snapshot.stickSurfaceMode,
            controlLayouts = snapshot.controlLayouts
        )
    }

    private fun EmulationUiState.toTouchControlsLayoutProfile(): TouchControlsLayoutProfile {
        return TouchControlsLayoutProfile(
            dpadOffset = dpadOffset,
            lstickOffset = lstickOffset,
            rstickOffset = rstickOffset,
            actionOffset = actionOffset,
            lbtnOffset = lbtnOffset,
            rbtnOffset = rbtnOffset,
            centerOffset = centerOffset,
            stickScale = stickScale,
            controlLayouts = controlLayouts
        )
    }

    private fun currentGameSubtitle(): String = buildList {
        currentGameSerial.takeIf { it.isNotBlank() }?.let(::add)
        currentGameRegionLabel.takeIf { it.isNotBlank() }?.let(::add)
        currentGameCrc.takeIf { it.isNotBlank() }?.let(::add)
    }.joinToString("  /  ")

    /** Recovers a serial from the title when the dump filename has none. */
    private fun resolveSerialFromTitle(title: String, path: String): String? {
        return Ps1TitleIndexRepository(getApplication())
            .serialForTitle(title, filenameRegionHint(path))
            ?.let(::formatDiscSerial)
    }

    private fun formatDiscSerial(serial: String): String {
        val compact = serial.uppercase().replace(Regex("[^A-Z0-9]"), "")
        return if (compact.length >= 8) "${compact.take(4)}-${compact.substring(4)}" else serial
    }

    private fun resolveRegionLabel(serial: String, path: String): String {
        return serialRegionLabel(serial) ?: filenameRegionLabel(path).orEmpty()
    }

    private fun serialRegionLabel(serial: String): String? {
        val prefix = serial.uppercase().replace(Regex("[^A-Z0-9]"), "").take(4)
        if (prefix.length < 4) return null
        return when (prefix) {
            "SCUS", "SLUS", "LSP", "SCPS", "SLPS", "SLPM", "SCPM",
            "PAPX", "PBPX", "ESPM", "PCPX" -> "NTSC"
            "SCES", "SLES", "SCED", "SLED" -> "PAL"
            else -> null
        }
    }

    private fun filenameRegionHint(path: String?): Char? = when (filenameRegionLabel(path)) {
        "NTSC" -> 'U'
        "PAL" -> 'E'
        else -> null
    }

    private fun filenameRegionLabel(path: String?): String? {
        if (path.isNullOrBlank()) return null
        val name = if (path.startsWith("content://")) {
            DocumentPathResolver.getDisplayName(getApplication(), path)
        } else {
            File(path).name
        }
        val lower = name.lowercase()
        return when {
            "usa" in lower || "(u)" in lower || "ntsc-u" in lower || "us " in lower -> "NTSC"
            "japan" in lower || "jpn" in lower || "(j)" in lower || "ntsc-j" in lower -> "NTSC"
            "europe" in lower || "eur" in lower || "(e)" in lower || "pal" in lower -> "PAL"
            else -> null
        }
    }

    private fun activePerGameKey(): String? = currentGamePath?.takeIf { it.isNotBlank() }

    private fun resolvePerGameTitle(state: EmulationUiState): String {
        return state.currentGameTitle
            .takeIf { it.isNotBlank() && it != "PlayStation BIOS" }
            ?: currentGameTitle.takeIf { it.isNotBlank() && it != "PlayStation BIOS" }
            ?: activePerGameKey()?.let { DocumentPathResolver.getDisplayName(getApplication(), it).substringBeforeLast('.') }
            ?: "Unknown Game"
    }

    private suspend fun persistGlobalTouchControlsLayout(state: EmulationUiState) {
        preferences.saveTouchControlsLayout(state.toTouchControlsLayoutProfile())
    }

    private suspend fun persistTouchControlsLayout(updatedState: EmulationUiState): EmulationUiState {
        val gameKey = activePerGameKey()
        return if (gameKey != null) {
            val layout = updatedState.toTouchControlsLayoutProfile()
            val existing = perGameSettingsRepository.get(gameKey)
            perGameSettingsRepository.save(
                existing.withTouchControlsLayout(
                    gameKey = gameKey,
                    gameTitle = resolvePerGameTitle(updatedState),
                    gameSerial = currentGameSerial.takeIf { it.isNotBlank() },
                    layout = layout
                )
            )
            currentTouchControlsLayoutProfile = layout
            val finalState = updatedState.copy(gameSettingsProfileActive = true)
            _uiState.value = finalState
            finalState
        } else {
            persistGlobalTouchControlsLayout(updatedState)
            currentTouchControlsLayoutProfile = null
            _uiState.value = updatedState
            updatedState
        }
    }

    private suspend fun resetTouchControlsLayoutForCurrentScope() {
        val gameKey = activePerGameKey()
        if (gameKey == null) {
            currentTouchControlsLayoutProfile = null
            currentCustomTouchControlsProfile = null
            preferences.resetControlsLayout()
            globalInterfaceSettings = preferences.readInterfaceSettings()
            _uiState.value = _uiState.value
                .withOverlayLayoutSnapshot(preferences.overlayLayoutSnapshot.first())
                .withInterfaceSettings(globalInterfaceSettings)
                .copy(customTouchControls = preferences.customTouchControls.first())
                .let { applyInterfaceSettings(it) }
            return
        }

        val existing = perGameSettingsRepository.get(gameKey)
        // Reset to the built-in defaults for this game; dropping the override would
        // silently inherit the customized global layout.
        val resetLayout = TouchControlsLayoutProfile()
        perGameSettingsRepository.save(
            existing.withTouchControlsLayout(
                gameKey = gameKey,
                gameTitle = resolvePerGameTitle(_uiState.value),
                gameSerial = currentGameSerial.takeIf { it.isNotBlank() },
                layout = resetLayout
            )
        )

        currentTouchControlsLayoutProfile = resetLayout
        currentCustomTouchControlsProfile = existing?.customTouchControls
        _uiState.value = _uiState.value
            .withOverlayLayoutSnapshot(preferences.overlayLayoutSnapshot.first())
            .withTouchControlsLayout(resetLayout)
            .copy(
                customTouchControls = currentCustomTouchControlsProfile
                    ?: preferences.customTouchControls.first(),
                gameSettingsProfileActive = true
            )
            .let { applyInterfaceSettings(it) }
    }

    private suspend fun persistRuntimeState(
        updatedState: EmulationUiState,
        shaderChainUpdate: ShaderChainUpdate? = null,
        persistGlobal: suspend () -> Unit = {}
    ): EmulationUiState {
        val gameKey = activePerGameKey()
        return if (gameKey != null) {
            val existingProfile = perGameSettingsRepository.get(gameKey)
            val touchControlsLayout = existingProfile?.touchControlsLayout ?: currentTouchControlsLayoutProfile
            val customTouchControls = existingProfile?.customTouchControls
                ?: currentCustomTouchControlsProfile
            val runtimeProfile = updatedState.toPerGameSettings(
                gameKey = gameKey,
                gameTitle = resolvePerGameTitle(updatedState),
                gameSerial = currentGameSerial.takeIf { it.isNotBlank() }
            )
            val visualStyleOverride = existingProfile?.touchControlVisualStyle
                ?: runtimeProfile.touchControlVisualStyle
            val pressEffectOverride = existingProfile?.touchControlPressEffect
                ?: runtimeProfile.touchControlPressEffect
            val keyboardMouseOverride = existingProfile?.keyboardMouse
                ?: runtimeProfile.keyboardMouse
            // Memory-card overrides are not part of EmulationUiState. Preserve
            // both their value and their override marker so an unrelated
            // in-game change (including a shader switch) cannot erase them.
            val memoryCardSlot1Override = existingProfile?.memoryCardSlot1
            val memoryCardSlot2Override = existingProfile?.memoryCardSlot2
            val dedicatedMemoryCardsOverride = existingProfile?.dedicatedMemoryCards.orEmpty()
            val visualOverrideKeys = buildSet {
                if (visualStyleOverride != null) add("touchControlVisualStyle")
                if (pressEffectOverride != null) add("touchControlPressEffect")
            }
            val audioOverrideKeys = existingProfile?.let { profile ->
                if (profile.providedKeys == null) {
                    PER_GAME_AUDIO_KEYS
                } else {
                    profile.providedKeys.intersect(PER_GAME_AUDIO_KEYS)
                }
            }.orEmpty()
            val providedKeys = when {
                runtimeProfile.providedKeys == null -> null
                else -> buildSet<String> {
                    addAll(runtimeProfile.providedKeys)
                    addAll(visualOverrideKeys)
                    addAll(audioOverrideKeys)
                    if (keyboardMouseOverride != null) add("keyboardMouse")
                    if (memoryCardSlot1Override != null) add("memoryCardSlot1")
                    if (memoryCardSlot2Override != null) add("memoryCardSlot2")
                    if (dedicatedMemoryCardsOverride.isNotEmpty()) add("dedicatedMemoryCards")
                    if (touchControlsLayout != null) add(PER_GAME_TOUCH_CONTROLS_LAYOUT_KEY)
                    if (customTouchControls != null) add(PER_GAME_CUSTOM_TOUCH_CONTROLS_KEY)
                    if (existingProfile?.interfaceSettings != null) add("interfaceSettings")
                }
            }
            // Shader fields are absent from EmulationUiState, so an unrelated
            // in-game change preserves the stored selection. A shader action
            // passes its new override explicitly and claims the matching keys.
            val resolvedShaderOverrideEnabled = if (shaderChainUpdate != null) {
                shaderChainUpdate.overrideEnabled
            } else {
                existingProfile?.shaderChainOverrideEnabled
            }
            val resolvedShaderPreset = if (shaderChainUpdate != null) {
                shaderChainUpdate.preset
            } else {
                existingProfile?.shaderChainPreset.orEmpty()
            }
            val finalProvidedKeys = if (shaderChainUpdate != null && providedKeys != null) {
                val shaderKeys = setOf("shaderChainOverrideEnabled", "shaderChainPreset")
                val base = providedKeys - shaderKeys
                if (shaderChainUpdate.overrideEnabled != null) base + shaderKeys else base
            } else {
                providedKeys
            }
            perGameSettingsRepository.save(
                runtimeProfile.copy(
                    touchControlsLayout = touchControlsLayout,
                    customTouchControls = customTouchControls,
                    touchControlVisualStyle = visualStyleOverride,
                    touchControlPressEffect = pressEffectOverride,
                    keyboardMouse = keyboardMouseOverride,
                    memoryCardSlot1 = memoryCardSlot1Override ?: runtimeProfile.memoryCardSlot1,
                    memoryCardSlot2 = memoryCardSlot2Override ?: runtimeProfile.memoryCardSlot2,
                    dedicatedMemoryCards = dedicatedMemoryCardsOverride.ifEmpty {
                        runtimeProfile.dedicatedMemoryCards
                    },
                    coreOptions = existingProfile?.coreOptions ?: runtimeProfile.coreOptions,
                    interfaceSettings = existingProfile?.interfaceSettings,
                    shaderChainOverrideEnabled = resolvedShaderOverrideEnabled,
                    shaderChainPreset = resolvedShaderPreset,
                    audioVolume = if ("audioVolume" in audioOverrideKeys) {
                        existingProfile?.audioVolume ?: runtimeProfile.audioVolume
                    } else {
                        runtimeProfile.audioVolume
                    },
                    audioMuted = if ("audioMuted" in audioOverrideKeys) {
                        existingProfile?.audioMuted ?: runtimeProfile.audioMuted
                    } else {
                        runtimeProfile.audioMuted
                    },
                    audioOutputLatencyMs = if ("audioOutputLatencyMs" in audioOverrideKeys) {
                        existingProfile?.audioOutputLatencyMs ?: runtimeProfile.audioOutputLatencyMs
                    } else {
                        runtimeProfile.audioOutputLatencyMs
                    },
                    audioMinimalOutputLatency = if ("audioMinimalOutputLatency" in audioOverrideKeys) {
                        existingProfile?.audioMinimalOutputLatency ?: runtimeProfile.audioMinimalOutputLatency
                    } else {
                        runtimeProfile.audioMinimalOutputLatency
                    },
                    providedKeys = finalProvidedKeys
                )
            )
            val finalState = updatedState.copy(gameSettingsProfileActive = true)
            _uiState.value = finalState
            syncNativePerformanceOverlayState(finalState)
            finalState
        } else {
            persistGlobal()
            _uiState.value = updatedState
            syncNativePerformanceOverlayState(updatedState)
            updatedState
        }
    }

    private fun syncCurrentGameProfileMetadata() {
        val gameKey = activePerGameKey() ?: return
        val profile = perGameSettingsRepository.get(gameKey) ?: return
        val resolvedTitle = resolvePerGameTitle(_uiState.value)
        val serial = currentGameSerial.takeIf { it.isNotBlank() }
        if (profile.gameTitle != resolvedTitle || profile.gameSerial != serial) {
            perGameSettingsRepository.save(
                profile.copy(
                    gameTitle = resolvedTitle,
                    gameSerial = serial
                )
            )
        }
    }

    private suspend fun loadLaunchConfig(): EmulationLaunchConfig {
        val profile = activePerGameKey()?.let(perGameSettingsRepository::get)
        val ensuredAssignments = memoryCardRepository.ensureDefaultCardsAssigned()
        val settings = preferences.settingsSnapshot.first()
        val config = EmulationLaunchConfig(
            biosPath = settings.biosPath,
            emulatorDataPath = settings.emulatorDataPath,
            memoryCardSlot1 = ensuredAssignments.slot1,
            memoryCardSlot2 = ensuredAssignments.slot2,
            renderer = settings.renderer,
            upscaleMultiplier = settings.upscaleMultiplier,
            aspectRatio = settings.aspectRatio,
            displayCrop = settings.displayCrop,
            audioVolume = settings.audioVolume,
            audioMuted = settings.audioMuted,
            audioOutputLatencyMs = settings.audioOutputLatencyMs,
            audioMinimalOutputLatency = settings.audioMinimalOutputLatency,
            enableFastBoot = settings.enableFastBoot,
            enableCheats = settings.enableCheats,
            frameSkip = settings.frameSkip,
            frameLimitEnabled = settings.frameLimitEnabled,
            targetFps = settings.targetFps,
            textureFiltering = settings.textureFiltering,
            shaderChainEnabled = settings.shaderChainEnabled,
            shaderChainPreset = settings.shaderChainPreset,
            widescreenPatches = settings.enableWidescreenPatches,
            enableIcacheEmulation = settings.enableIcacheEmulation,
            cdReadAhead = settings.cdReadAhead,
            enableCddaAudio = settings.enableCddaAudio,
            multitapMode = settings.multitapMode
        ).applyProfile(profile)
        // A per-game card that was renamed or deleted outside the manager must
        // never launch as a vanished path: fall back to the global assignment.
        val availableCardNames = withContext(Dispatchers.IO) {
            memoryCardRepository.listCards().mapTo(HashSet()) { it.name }
        }
        val validatedSlot1 = validatePerGameMemoryCardName(
            selected = config.memoryCardSlot1,
            fallback = ensuredAssignments.slot1,
            availableCards = availableCardNames
        )
        val validatedSlot2 = validatePerGameMemoryCardName(
            selected = config.memoryCardSlot2,
            fallback = ensuredAssignments.slot2,
            availableCards = availableCardNames
        ).takeUnless { it.equals(validatedSlot1, ignoreCase = true) }
        return config.copy(memoryCardSlot1 = validatedSlot1, memoryCardSlot2 = validatedSlot2)
    }

    private suspend fun loadLiveRuntimeSnapshot(): LiveRuntimeSnapshot {
        val profile = activePerGameKey()?.let(perGameSettingsRepository::get)
        val settings = preferences.settingsSnapshot.first()
        return LiveRuntimeSnapshot(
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
            multitapMode = settings.multitapMode
        ).applyProfile(profile)
    }

    private fun EmulationLaunchConfig.applyProfile(profile: PerGameSettings?): EmulationLaunchConfig {
        if (profile == null) return this
        val resolvedShaderChain = profile.resolveShaderChain(
            globalEnabled = shaderChainEnabled,
            globalPreset = shaderChainPreset
        )
        fun <T> pick(key: String, current: T, value: PerGameSettings.() -> T): T {
            val keys = profile.providedKeys
            return if (keys == null || key in keys) profile.value() else current
        }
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

    private fun LiveRuntimeSnapshot.applyProfile(profile: PerGameSettings?): LiveRuntimeSnapshot {
        if (profile == null) return this
        fun <T> pick(key: String, current: T, value: PerGameSettings.() -> T): T {
            val keys = profile.providedKeys
            return if (keys == null || key in keys) profile.value() else current
        }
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
            touchHapticsStrength = touchHapticsStrength,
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
            gamepadBindingsByPad = if (profile.providedKeys == null || "gamepadBindingsByPad" in profile.providedKeys) profile.gamepadBindingsByPad else gamepadBindingsByPad,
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
            multitapMode = pick("multitapMode", multitapMode) { multitapMode }
        )
    }

    private suspend fun EmulationUiState.toPerGameSettings(
        gameKey: String,
        gameTitle: String,
        gameSerial: String?
    ): PerGameSettings {
        val settings = preferences.settingsSnapshot.first()
        val profile = buildPerGameSettingsProfile(
            gameKey = gameKey,
            gameTitle = gameTitle,
            gameSerial = gameSerial,
            settings = settings
        )
        val providedKeys = computeProvidedKeys(settings, profile)
        return profile.copy(providedKeys = providedKeys)
    }

    private fun EmulationUiState.buildPerGameSettingsProfile(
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
            cdReadAhead = cdReadAhead
        )
    }

    private fun EmulationUiState.computeProvidedKeys(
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
        if (gamepadBindingsByPad.isNotEmpty()) add("gamepadBindingsByPad")
        if (autoSaveOnExit) add("autoSaveOnExit")
        if (autoLoadOnStart) add("autoLoadOnStart")
        if (targetFps != settings.targetFps) add("targetFps")
        if (textureFiltering != settings.textureFiltering) add("textureFiltering")
        if (profile.enableWidescreenPatches != settings.enableWidescreenPatches) add("enableWidescreenPatches")
        if (enableIcacheEmulation != settings.enableIcacheEmulation) add("enableIcacheEmulation")
        if (cdReadAhead != settings.cdReadAhead) add("cdReadAhead")
        if (enableCddaAudio != settings.enableCddaAudio) add("enableCddaAudio")
        if (multitapMode != settings.multitapMode) add("multitapMode")
    }

    private fun refreshCurrentGameCheats(
        metadata: com.sbro.emucorer.core.GameMetadata,
        cheatsEnabled: Boolean = _uiState.value.enableCheats
    ) {
        val serial = metadata.serial.orEmpty()
        val crc = metadata.serialWithCrc.extractCrc()
        val config = cheatRepository.getGameConfig(
            gameKeys = cheatLookupKeys(metadata),
            serial = serial,
            crc = crc
        )
        _uiState.value = _uiState.value.copy(
            cheatsGameKey = config?.gameKey,
            availableCheats = config?.blocks.orEmpty()
        )
        if (config != null && cheatsEnabled) {
            cheatRepository.syncActiveCheats(config.gameKey, serial, crc)
        }
    }

    /**
     * Presents a DualShock on both ports. The core keeps it in digital mode
     * until a game enables analog/rumble, and DualShock is the only controller
     * class that can drive vibration, so rumble works with touch controls and
     * gamepads alike.
     */
    private fun syncPadAnalogModeForLaunch() {
        NativeApp.setPadAnalogMode(0, true)
        NativeApp.setPadAnalogMode(1, true)
    }

    /**
     * Summarises the launch-time patch options in the app's own HUD. The core renders no
     * OSD on Android, so nothing about patches would be visible otherwise.
     */
    private fun maybeShowActivePatchNotice() {
        viewModelScope.launch {
            val enabled = runCatching { preferences.showPatchMessages.first() }.getOrDefault(false)
            if (!enabled) return@launch
            val state = _uiState.value
            val userPatchCount = withContext(Dispatchers.IO) {
                runCatching {
                    gamePatchRepository.countUserPatches(
                        serial = currentGameSerial.takeIf { it.isNotBlank() },
                        crc = currentGameCrc.takeIf { it.isNotBlank() }
                    )
                }.getOrDefault(0)
            }
            val notice = ActivePatchNotice(
                widescreen = state.widescreenPatches,
                cheats = state.enableCheats,
                userPatchCount = userPatchCount
            )
            if (!notice.hasAnything) return@launch
            _activePatchNotice.value = notice
            delay(ACTIVE_PATCH_NOTICE_DURATION_MS.milliseconds)
            if (_activePatchNotice.value == notice) {
                _activePatchNotice.value = null
            }
        }
    }

    private fun syncCheatsForCurrentGame(gameKeyOverride: String? = null) {
        val state = _uiState.value
        val serial = currentGameSerial.takeIf { it.isNotBlank() }
        val crc = currentGameCrc.takeIf { it.isNotBlank() }
        val gameKey = gameKeyOverride
            ?: state.cheatsGameKey
            ?: serial
            ?: crc
            ?: "game"
        val patchBlocks = gamePatchRepository.buildPatchBlocks(
            serial = serial,
            crc = crc,
            widescreen = state.widescreenPatches
        )
        val patchDirectives = gamePatchRepository.resolveDirectives(
            serial = serial,
            crc = crc,
            widescreen = state.widescreenPatches
        )
        if (patchDirectives.disableWidescreenHack) {
            NativeApp.applyCoreOption("ecr_GPU_WidescreenHack", "false")
        }
        if (patchDirectives.aspectRatioOverride?.equals("16:9", ignoreCase = true) == true) {
            NativeApp.applyCoreOption("ecr_Display_AspectRatio", "16:9")
        }
        cheatRepository.syncActiveCheats(
            gameKey = gameKey,
            serial = serial,
            crc = crc,
            includeCheats = state.enableCheats,
            patchBlocks = patchBlocks
        )
        val coreCheatFile = cheatRepository.activeCoreCheatFile(gameKey, serial, crc)
        if (coreCheatFile != null) {
            NativeApp.loadCheats(coreCheatFile.absolutePath)
        } else {
            NativeApp.clearCheats()
        }
    }

    private fun cheatLookupKeys(metadata: com.sbro.emucorer.core.GameMetadata): List<String> {
        val keys = linkedSetOf<String>()
        metadata.serialWithCrc?.trim()?.takeIf { it.isNotBlank() }?.let(keys::add)
        metadata.serialWithCrc.extractSerialAndCrcKey()?.let(keys::add)
        metadata.serialWithCrc.extractCrc()?.let(keys::add)
        metadata.serial?.trim()?.takeIf { it.isNotBlank() }?.let(keys::add)
        metadata.title.trim().takeIf { it.isNotBlank() }?.let(keys::add)
        return keys.toList()
    }

    /**
     * Loads (or reuses) the online cheat catalog and selects the packs that match
     * the running game. Called when the Cheats tab is opened; [forceRefresh]
     * bypasses a previous result for the same game.
     */
    fun loadCheatPacks(forceRefresh: Boolean = false) {
        val serial = currentGameSerial.trim()
        val crc = currentGameCrc.trim().uppercase(Locale.US)
        val title = currentGameTitle.trim().takeIf {
            it.isNotEmpty() &&
                !it.equals("PlayStation 2 BIOS", ignoreCase = true) &&
                !it.equals("PlayStation BIOS", ignoreCase = true)
        }
        val identityKey = "$serial|$crc|${title.orEmpty()}"
        val snapshot = _cheatPackBrowser.value
        if (cheatPackCatalogJob?.isActive == true || cheatPackInstallJob?.isActive == true) return
        val alreadyLoaded = snapshot.identityKey == identityKey &&
            (snapshot.phase == CheatPackBrowserPhase.Content || snapshot.phase == CheatPackBrowserPhase.Empty)
        if (!forceRefresh && alreadyLoaded) return
        if (serial.isEmpty() && crc.isEmpty() && title == null) {
            _cheatPackBrowser.value = CheatPackBrowserState(
                phase = CheatPackBrowserPhase.Empty,
                identityKey = identityKey
            )
            return
        }
        _cheatPackBrowser.value = snapshot.beginCatalogLoad(identityKey, serial, crc)
        val gameKey = resolveCheatPackGameKey(serial, crc)
        cheatPackCatalogJob = viewModelScope.launch(Dispatchers.IO) {
            // "Installed" badges must survive a game/app restart, so read the
            // packs recorded on disk instead of relying on session memory.
            val persistedInstalledIds = gameKey
                ?.let { key ->
                    runCatching { cheatRepository.getInstalledCheatPackIds(key) }
                        .getOrDefault(emptySet())
                }
                .orEmpty()
            val remote = runCatching {
                remoteContentCatalogRepository.loadCheatCatalog(forceRefresh)
            }.getOrNull()
            val entries = remote?.entries.orEmpty()
            val selection = if (entries.isEmpty()) {
                null
            } else {
                runCatching {
                    selectInGameCheatPacks(
                        entries = entries,
                        serial = serial,
                        crc = crc,
                        gameTitle = title.orEmpty()
                    )
                }.getOrNull()
            }
            _cheatPackBrowser.update { current ->
                if (current.identityKey != identityKey) {
                    current
                } else {
                    current.applyCatalogSelection(selection).copy(
                        installedPackIds = current.installedPackIds + persistedInstalledIds
                    )
                }
            }
        }
    }

    /**
     * Downloads and installs a catalog pack for the running game. Existing user
     * cheats are merged, enabled blocks are preserved, and only the newly added
     * blocks start disabled, exactly like the cheat manager.
     */
    fun installCheatPack(pack: RemoteCheatPack) {
        if (cheatPackInstallJob?.isActive == true) return
        val serial = currentGameSerial.trim()
        val crc = currentGameCrc.trim().uppercase(Locale.US)
        val gameKey = resolveCheatPackGameKey(serial, crc)
        if (gameKey == null) {
            _cheatPackBrowser.update { it.failPackInstall(pack.id) }
            return
        }
        _cheatPackBrowser.update { it.startPackInstall(pack.id) }
        cheatPackInstallJob = viewModelScope.launch(Dispatchers.IO) {
            val installedBlocks = runCatching {
                val contents = remoteContentCatalogRepository.downloadCheatText(pack)
                cheatRepository.importCheatFile(
                    gameKey = gameKey,
                    contents = contents,
                    enableAllByDefault = false,
                    mergeWithExisting = true,
                    installedPack = InstalledCheatPack(
                        id = pack.id,
                        title = pack.title,
                        crc = pack.crc,
                        blockCount = pack.blockCount
                    )
                )
            }.getOrDefault(0)
            if (installedBlocks <= 0) {
                _cheatPackBrowser.update { it.failPackInstall(pack.id) }
                return@launch
            }
            finishCheatPackInstall(packId = pack.id)
        }
    }

    /**
     * Installs a user-selected PNACH file for the running game. Mirrors the cheat
     * manager: the file replaces the current one for this game and the newly
     * imported blocks start disabled.
     */
    fun importCheatPackText(contents: String, fallbackName: String?) {
        if (cheatPackInstallJob?.isActive == true) return
        val gameKey = resolveCheatPackGameKey(
            serial = currentGameSerial,
            crc = currentGameCrc,
            fallbackName = fallbackName
        ) ?: "cheat_${System.currentTimeMillis()}"
        _cheatPackBrowser.update { it.startImport() }
        cheatPackInstallJob = viewModelScope.launch(Dispatchers.IO) {
            val importedBlocks = if (contents.isBlank()) {
                0
            } else {
                runCatching {
                    cheatRepository.importCheatFile(
                        gameKey = gameKey,
                        contents = contents,
                        enableAllByDefault = false
                    )
                }.getOrDefault(0)
            }
            if (importedBlocks <= 0) {
                _cheatPackBrowser.update { it.failImport() }
                return@launch
            }
            finishCheatPackInstall(packId = null)
        }
    }

    private suspend fun finishCheatPackInstall(packId: String?) {
        _cheatPackBrowser.update { it.finishInstall(packId) }
        runCatching {
            persistRuntimeState(_uiState.value.copy(enableCheats = true)) {
                preferences.setEnableCheats(true)
            }
            EmulatorBridge.setSetting("EmuCore", "EnableCheats", "bool", "true")
        }.onFailure { Log.w(TAG, "Could not enable cheats after installing a pack", it) }
        refreshAvailableCheats()
    }

    fun setSlot(slot: Int) {
        _uiState.value = _uiState.value.copy(currentSlot = normalizeManualSaveSlot(slot))
        refreshSaveStateMetadata()
    }

    private fun normalizeSaveSlot(slot: Int): Int = slot.coerceIn(AUTO_SAVE_SLOT, 10)

    private fun normalizeManualSaveSlot(slot: Int): Int = slot.coerceIn(1, 10)

    fun setAutoSaveEnabled(enabled: Boolean) {
        viewModelScope.launch {
            persistInterfaceSetting("autoSaveEnabled", { it.copy(autoSaveEnabled = enabled) }) {
                preferences.setAutoSaveEnabled(enabled)
            }
        }
    }

    fun setAutoSaveIntervalMinutes(value: Int) {
        viewModelScope.launch {
            persistInterfaceSetting("autoSaveIntervalMinutes", { it.copy(autoSaveIntervalMinutes = value.coerceIn(1, 999)) }) {
                preferences.setAutoSaveIntervalMinutes(value)
            }
        }
    }

    fun setAutoSaveOnExit(enabled: Boolean) {
        viewModelScope.launch(Dispatchers.IO) {
            val updated = _uiState.value.copy(autoSaveOnExit = enabled)
            persistRuntimeState(updated)
        }
    }

    fun setAutoLoadOnStart(enabled: Boolean) {
        viewModelScope.launch(Dispatchers.IO) {
            val updated = _uiState.value.copy(autoLoadOnStart = enabled)
            persistRuntimeState(updated)
        }
    }

    private fun refreshSaveStateMetadata() {
        val path = currentGamePath
        if (path.isNullOrBlank()) {
            savePreviewJob?.cancel()
            _uiState.value = _uiState.value.copy(
                currentSlotLastModified = 0L,
                currentSlotPreviewPath = null,
                autoSaveLastModified = 0L,
                autoSavePreviewPath = null
            )
            return
        }

        val currentSlotFile = resolveSaveStateFile(path, _uiState.value.currentSlot)
            ?.takeIf { it.exists() }
        val autoSaveFile = resolveSaveStateFile(path, AUTO_SAVE_SLOT)
            ?.takeIf { it.exists() }
        _uiState.value = _uiState.value.copy(
            currentSlotLastModified = currentSlotFile?.lastModified() ?: 0L,
            autoSaveLastModified = autoSaveFile?.lastModified() ?: 0L
        )
        refreshSaveStatePreviews(currentSlotFile, autoSaveFile)
    }

    private fun refreshSaveStatePreviews(currentSlotFile: File?, autoSaveFile: File?) {
        savePreviewJob?.cancel()
        savePreviewJob = viewModelScope.launch(Dispatchers.IO) {
            val currentPreview = currentSlotFile?.let { file ->
                runCatching { saveStateRepository.getPreviewImagePath(file) }.getOrNull()
            }
            ensureActive()
            val autoSavePreview = autoSaveFile?.let { file ->
                runCatching { saveStateRepository.getPreviewImagePath(file) }.getOrNull()
            }
            ensureActive()
            _uiState.value = _uiState.value.copy(
                currentSlotPreviewPath = currentPreview,
                autoSavePreviewPath = autoSavePreview
            )
        }
    }

    /** Every manual slot with its time and picture, for the second display's save gallery. */
    internal suspend fun companionSaveSlots(): List<CompanionSaveSlot> = withContext(Dispatchers.IO) {
        val path = currentGamePath ?: return@withContext emptyList()
        (1..10).map { slot ->
            val file = resolveSaveStateFile(path, slot)?.takeIf { it.exists() }
            CompanionSaveSlot(
                slot = slot,
                modified = file?.lastModified() ?: 0L,
                previewPath = file?.let { runCatching { saveStateRepository.getPreviewImagePath(it) }.getOrNull() }
            )
        }
    }

    private fun saveStateLastModified(gamePath: String, slot: Int): Long {
        val file = resolveSaveStateFile(gamePath, slot) ?: return 0L
        return file.takeIf { it.exists() }?.lastModified() ?: 0L
    }

    private suspend fun waitForSaveStateUpdate(gamePath: String, slot: Int, previousModified: Long): Boolean {
        val statePath = runCatching { NativeApp.getCurrentSaveStatePath(slot) }.getOrNull()
            ?.takeIf { it.isNotBlank() }
            ?: runCatching { NativeApp.getSaveStatePathForFile(gamePath, slot) }.getOrNull()
            ?: return false
        val fallbackFile = File(statePath)
        repeat(40) {
            val file = resolveSaveStateFile(gamePath, slot) ?: fallbackFile
            val modified = file.takeIf { it.exists() }?.lastModified() ?: 0L
            if (modified > 0L && modified != previousModified) {
                return true
            }
            delay(250.milliseconds)
        }
        return (resolveSaveStateFile(gamePath, slot) ?: fallbackFile).exists()
    }

    private fun resolveSaveStateFile(gamePath: String, slot: Int): File? {
        // The identity path is what the native writer actually uses; fall back
        // to the caller's path and finally to a serial-named scan.
        val identityFile = runCatching { NativeApp.getCurrentSaveStatePath(slot) }
            .getOrNull()
            ?.takeIf { it.isNotBlank() }
            ?.let(::File)
        if (identityFile?.exists() == true) return identityFile
        val nativeFile = runCatching { NativeApp.getSaveStatePathForFile(gamePath, slot) }
            .getOrNull()
            ?.takeIf { it.isNotBlank() }
            ?.let(::File)
        if (nativeFile?.exists() == true) return nativeFile
        return findSaveStateFileForCurrentGame(slot) ?: nativeFile
    }

    private fun findSaveStateFileForCurrentGame(slot: Int): File? {
        val targetSerial = currentGameSerial.normalizeSaveSerialKey() ?: return null
        val matches = EmulatorStorage.saveStatesDir(getApplication(), preferences.getEmulatorDataPathSync())
            .listFiles()
            .orEmpty()
            .mapNotNull { file ->
                if (!file.isFile) return@mapNotNull null
                val parsed = SAVE_STATE_FILE_REGEX.matchEntire(file.name) ?: return@mapNotNull null
                val fileSlot = parsed.groupValues[2].toIntOrNull() ?: return@mapNotNull null
                if (fileSlot != slot) return@mapNotNull null
                val fileSerial = parsed.groupValues[1].normalizeSaveSerialKey() ?: return@mapNotNull null
                if (fileSerial != targetSerial) return@mapNotNull null
                file
            }
        if (matches.isEmpty()) return null
        return matches.maxByOrNull { it.lastModified() }
    }

    fun quickSave() {
        val slot = _uiState.value.currentSlot
        viewModelScope.launch(Dispatchers.IO) {
            val path = currentGamePath
            val previousModified = path?.let { saveStateLastModified(it, slot) } ?: 0L
            _uiState.value = _uiState.value.copy(
                isActionInProgress = true,
                actionLabel = "saving"
            )
            val scheduled = lifecycleMutex.withLock {
                if (isShuttingDown) {
                    false
                } else {
                    try {
                        EmulatorBridge.saveState(slot)
                    } catch (_: Exception) { false }
                }
            }
            val success = scheduled && path != null && waitForSaveStateUpdate(path, slot, previousModified)
            _uiState.value = _uiState.value.copy(
                isActionInProgress = false,
                actionLabel = null,
                toastMessage = if (success) "saved" else "save_failed"
            )
            AppAnalytics.logSaveStateAction(action = "save", automatic = false, success = success)
            // Refresh even on failure: whatever is on disk is the truth, and a
            // silent failure used to leave the slot looking empty.
            refreshSaveStateMetadata()
            delay(2000.milliseconds)
            _uiState.value = _uiState.value.copy(toastMessage = null)
        }
    }

    fun quickLoad() {
        val slot = _uiState.value.currentSlot
        viewModelScope.launch(Dispatchers.IO) {
            _uiState.value = _uiState.value.copy(
                isActionInProgress = true,
                actionLabel = "loading"
            )
            val success = lifecycleMutex.withLock {
                if (isShuttingDown) {
                    false
                } else {
                    try {
                        EmulatorBridge.loadState(slot)
                    } catch (_: Exception) { false }
                }
            }
            AppAnalytics.logSaveStateAction(action = "load", automatic = false, success = success)
            _uiState.value = _uiState.value.copy(
                isActionInProgress = false,
                actionLabel = null,
                toastMessage = if (success) "loaded" else null
            )
            delay(2000.milliseconds)
            _uiState.value = _uiState.value.copy(toastMessage = null)
        }
    }

    fun loadAutoSave() {
        viewModelScope.launch(Dispatchers.IO) {
            _uiState.value = _uiState.value.copy(
                isActionInProgress = true,
                actionLabel = "loading"
            )
            val success = lifecycleMutex.withLock {
                if (isShuttingDown) {
                    false
                } else {
                    try {
                        EmulatorBridge.loadState(AUTO_SAVE_SLOT)
                    } catch (_: Exception) { false }
                }
            }
            AppAnalytics.logSaveStateAction(action = "load", automatic = true, success = success)
            _uiState.value = _uiState.value.copy(
                isActionInProgress = false,
                actionLabel = null,
                toastMessage = if (success) "loaded" else null
            )
            delay(2000.milliseconds)
            _uiState.value = _uiState.value.copy(toastMessage = null)
        }
    }

    private suspend fun tryAutoLoadOnStart(): Boolean {
        val path = currentGamePath ?: return false
        if (!_uiState.value.autoLoadOnStart || saveStateLastModified(path, AUTO_SAVE_SLOT) <= 0L) {
            return false
        }
        _uiState.value = _uiState.value.copy(
            isActionInProgress = true,
            actionLabel = "loading",
            statusMessage = "status_loading_state"
        )
        val success = lifecycleMutex.withLock {
            if (isShuttingDown || !_uiState.value.isRunning) {
                false
            } else {
                try {
                    EmulatorBridge.loadState(AUTO_SAVE_SLOT)
                } catch (_: Exception) {
                    false
                }
            }
        }
        AppAnalytics.logSaveStateAction(action = "load", automatic = true, success = success)
        _uiState.value = _uiState.value.copy(
            isActionInProgress = false,
            actionLabel = null,
            statusMessage = if (success) "status_running" else null,
            toastMessage = if (success) "loaded" else "load_failed"
        )
        refreshSaveStateMetadata()
        delay(2000.milliseconds)
        if (_uiState.value.statusMessage == "status_running") {
            _uiState.value = _uiState.value.copy(statusMessage = null)
        }
        if (_uiState.value.toastMessage == "loaded" || _uiState.value.toastMessage == "load_failed") {
            _uiState.value = _uiState.value.copy(toastMessage = null)
        }
        return success
    }

    fun stopEmulation(onExit: (() -> Unit)? = null) {
        cancelPendingStart = true
        if (_uiState.value.fastForwardLatched) setFastForwardHeld(false)
        pausedForBackground = false
        viewModelScope.launch(Dispatchers.IO) {
            if (_uiState.value.shouldAutoSaveOnExit(currentGamePath, EmulatorBridge.runtimeFailure.value)) {
                saveAutoSaveSlot(
                    allowWhileMenu = true,
                    allowPaused = true,
                    showActionProgress = true
                )
            }
            cachePendingPlayTime()
            performShutdown()
            syncCachedPlayTimeInBackground()
            if (onExit != null) {
                withContext(Dispatchers.Main) {
                    onExit.invoke()
                }
            }
        }
    }

    fun onHostBackgrounded() {
        // Process death in the background must not lose the minute since the last heartbeat.
        playTimeSessionTracker.flush(_uiState.value.activePlayTimeMs)
        viewModelScope.launch(Dispatchers.IO) {
            lifecycleMutex.withLock {
                val state = _uiState.value
                if (!state.isRunning || state.isStarting || state.isPaused || state.showMenu || isShuttingDown) {
                    return@withLock
                }
                try {
                    EmulatorBridge.pause()
                    pausedForBackground = true
                    _uiState.value = state.copy(isPaused = true)
                    DiscordIntegration.setPaused(true)
                    syncPendingPlayTime(forceCloud = false)
                    updateCrashContext(launchState = "paused")
                } catch (_: Exception) { }
            }
        }
    }

    fun onHostForegrounded() {
        viewModelScope.launch(Dispatchers.IO) {
            lifecycleMutex.withLock {
                val state = _uiState.value
                if (!pausedForBackground ||
                    !state.isRunning ||
                    state.isStarting ||
                    !state.isPaused ||
                    state.showMenu ||
                    isShuttingDown
                ) {
                    return@withLock
                }
                try {
                    EmulatorBridge.resume()
                    pausedForBackground = false
                    _uiState.value = state.copy(isPaused = false)
                    DiscordIntegration.setPaused(false)
                    updateCrashContext(launchState = "running")
                } catch (_: Exception) { }
            }
        }
    }

    private suspend fun performShutdown() {
        lifecycleMutex.withLock {
            if (!_uiState.value.isRunning && !_uiState.value.isStarting &&
                !EmulatorBridge.isVmActive() && EmulatorBridge.runtimeFailure.value == null) return
            if (isShuttingDown) return
            val analyticsState = _uiState.value
            val completedRunningSession = analyticsState.isRunning
            isShuttingDown = true
            pausedForBackground = false
            playTimeSessionTracker.finish(analyticsState.activePlayTimeMs)
            try {
                try {
                    EmulatorBridge.resetKeyStatus()
                } catch (_: Exception) { }
                try {
                    GamepadManager.clearPerGameOverrides()
                } catch (_: Exception) { }
                try {
                    _keyboardMouseOverride.value = null
                    KeyboardMouseManager.setPerGameOverride(null)
                } catch (_: Exception) { }
                try {
                    EmulatorBridge.shutdown()
                    var waitTime = 0
                    while (EmulatorBridge.isVmActive() && waitTime < 2000) {
                        delay(50.milliseconds)
                        waitTime += 50
                    }
                    DocumentPathResolver.releasePreparedLaunchHandles()
                } catch (_: Exception) { }
                _uiState.value = _uiState.value.copy(
                    isRunning = false,
                    isStarting = false,
                    isPaused = false,
                    showMenu = false,
                    isActionInProgress = false,
                    actionLabel = null,
                    fps = "0",
                    performanceOverlayText = "",
                    speedPercent = 100f,
                    statusMessage = null
                )
                syncNativePerformanceOverlayState(_uiState.value)
                clearCrashContext()
                RetroAchievementsRepository.get(getApplication()).onGameStopped()
                if (completedRunningSession) {
                    AppAnalytics.logEmulationEnded(
                        activePlayTimeMs = analyticsState.activePlayTimeMs,
                        renderer = analyticsState.renderer
                    )
                }
            } finally {
                isShuttingDown = false
            }
        }
    }

    private fun updateCrashContext(
        launchState: String? = null,
        launchPath: String? = null
    ) {
        val state = _uiState.value
        NativeApp.setCrashContextString("emu_launch_state", launchState ?: when {
            state.isStarting -> "starting"
            state.isPaused -> "paused"
            state.isRunning -> "running"
            else -> "idle"
        })
        NativeApp.setCrashContextString("emu_game_title", currentGameTitle)
        NativeApp.setCrashContextString("emu_game_serial", currentGameSerial)
        NativeApp.setCrashContextString("emu_game_source", currentGameSource)
        NativeApp.setCrashContextString("emu_game_path_hint", launchPath?.let { File(it).name }.orEmpty())
        NativeApp.setCrashContextInt("emu_renderer", state.renderer)
        NativeApp.setCrashContextString("emu_renderer_name", when (state.renderer) {
            12 -> "OpenGL"
            13 -> "Software"
            14 -> "Vulkan"
            else -> "Unknown(${state.renderer})"
        })
        NativeApp.setCrashContextString("emu_upscale", state.upscale.toString())
        NativeApp.setCrashContextInt("emu_aspect_ratio", state.aspectRatio)
        NativeApp.setCrashContextInt("emu_local_multiplayer_mode", state.localMultiplayerMode)
        NativeApp.setCrashContextInt("emu_crop_left", state.displayCrop.left)
        NativeApp.setCrashContextInt("emu_crop_top", state.displayCrop.top)
        NativeApp.setCrashContextInt("emu_crop_right", state.displayCrop.right)
        NativeApp.setCrashContextInt("emu_crop_bottom", state.displayCrop.bottom)
        NativeApp.setCrashContextBool("emu_enable_cheats", state.enableCheats)
        NativeApp.setCrashContextInt("emu_frame_skip", state.frameSkip)
        NativeApp.setCrashContextBool("emu_frame_limit_enabled", state.frameLimitEnabled)
        NativeApp.setCrashContextInt("emu_target_fps", state.targetFps)
        NativeApp.setCrashContextInt("emu_texture_filtering", state.textureFiltering)
        NativeApp.setCrashContextString("emu_device_model", Build.MODEL.orEmpty())
        NativeApp.setCrashContextString("emu_soc_model", if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) Build.SOC_MODEL else "")
        NativeApp.setCrashContextBool("emu_running", state.isRunning)
        NativeApp.setCrashContextBool("emu_paused", state.isPaused)
    }

    private fun clearCrashContext() {
        DiscordIntegration.clearGame()
        currentGameTitle = ""
        currentGamePath = null
        currentTouchControlsLayoutProfile = null
        currentCustomTouchControlsProfile = null
        // The game's interface overrides end with it: fall back to the app-wide values.
        setInterfaceSettingsProfile(null)
        currentGameSerial = ""
        currentGameCoverArtPath = null
        currentGameCrc = ""
        _uiState.value = applyInterfaceSettings(
            _uiState.value.copy(
                currentGameTitle = "",
                currentGameSubtitle = "",
                currentGameCoverPath = null,
                gameSettingsProfileActive = false
            )
        )
        currentGameSource = ""
        refreshKeyboardMouseOverride()
        NativeApp.setCrashContextString("emu_launch_state", "idle")
        NativeApp.setCrashContextString("emu_game_title", "")
        NativeApp.setCrashContextString("emu_game_serial", "")
        NativeApp.setCrashContextString("emu_game_source", "")
        NativeApp.setCrashContextString("emu_game_path_hint", "")
        NativeApp.setCrashContextBool("emu_running", false)
        NativeApp.setCrashContextBool("emu_paused", false)
    }

    fun onPadInput(padIndex: Int, keyCode: Int, range: Int = 0, pressed: Boolean) {
        try {
            EmulatorBridge.setPadButton(padIndex, keyCode, range, pressed)
        } catch (_: Exception) { }
    }

    override fun onCleared() {
        playTimeSessionTracker.finish(_uiState.value.activePlayTimeMs)
        DiscordIntegration.clearGame()
        androidGamePerformance.update(AndroidGamePhase.Idle)
        NativeApp.setPerformanceMetricsEnabled(visible = false, detailed = false)
        val _ = runCatching {
            kotlinx.coroutines.runBlocking(Dispatchers.IO) {
                cachePendingPlayTime()
            }
        }
        if (_uiState.value.isRunning) {
            EmulatorBridge.resetKeyStatus()
            val _ = runCatching {
                kotlinx.coroutines.runBlocking(Dispatchers.IO) {
                    EmulatorBridge.shutdown()
                }
            }
        }
    }
}

private fun String?.extractCrc(): String? {
    val raw = this?.trim().orEmpty()
    if (raw.isBlank()) return null
    val parenthesized = raw.substringAfter('(', "").substringBefore(')').trim()
    if (parenthesized.matches(Regex("[0-9A-Fa-f]{8}"))) return parenthesized.uppercase()
    return Regex("([0-9A-Fa-f]{8})(?!.*[0-9A-Fa-f]{8})")
        .find(raw)
        ?.groupValues
        ?.getOrNull(1)
        ?.uppercase()
}

private fun String?.extractSerialAndCrcKey(): String? {
    val raw = this?.trim().orEmpty()
    if (raw.isBlank()) return null
    val crc = raw.extractCrc()
    val serial = raw.substringBefore('(')
        .replace(Regex("_[0-9A-Fa-f]{8}$"), "")
        .trim()
    return if (serial.isNotBlank() && !crc.isNullOrBlank()) "${serial}_$crc" else null
}

private fun String?.normalizeSaveSerialKey(): String? {
    if (this.isNullOrBlank()) return null
    val cleanSerial = trim().uppercase(Locale.ROOT)
    val splitRegex = Regex("([A-Z]{4})[^A-Z0-9]*([0-9]{3})[^A-Z0-9]*([0-9]{2})")
    val compactRegex = Regex("([A-Z]{4})[^A-Z0-9]*([0-9]{5})")
    splitRegex.find(cleanSerial)?.let { match ->
        return "${match.groupValues[1]}-${match.groupValues[2]}${match.groupValues[3]}"
    }
    compactRegex.find(cleanSerial)?.let { match ->
        return "${match.groupValues[1]}-${match.groupValues[2]}"
    }
    return cleanSerial.replace(Regex("[^A-Z0-9_-]"), "").takeIf { it.isNotBlank() }
}
