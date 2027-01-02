// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import com.sbro.emucorer.data.HomeSwipes
import kotlinx.coroutines.flow.Flow
import android.app.Activity
import android.app.Application
import android.net.Uri
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.sbro.emucorer.BuildConfig
import com.sbro.emucorer.core.AndroidTouchHaptics
import com.sbro.emucorer.core.AnimationSpeeds
import com.sbro.emucorer.core.MotionKind
import com.sbro.emucorer.core.AudioDefaults
import com.sbro.emucorer.core.AppUpdateRelease
import com.sbro.emucorer.core.AppUpdateRepository
import com.sbro.emucorer.core.EmulatorBridge
import com.sbro.emucorer.core.EmulatorDataLocation
import com.sbro.emucorer.core.EmulatorStorage
import com.sbro.emucorer.core.GpuHardwareProfiles
import com.sbro.emucorer.core.RendererDefaults
import com.sbro.emucorer.core.GamepadManager
import com.sbro.emucorer.core.ProProductOffer
import com.sbro.emucorer.core.ProPurchaseManager
import com.sbro.emucorer.core.ProPurchaseState
import com.sbro.emucorer.core.ProPurchaseTier
import com.sbro.emucorer.core.NativeApp
import com.sbro.emucorer.core.StorageAccess
import com.sbro.emucorer.core.TvInterfaceMode
import com.sbro.emucorer.core.UPSCALE_DEFAULT
import com.sbro.emucorer.core.normalizeUpscale
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.DisplayCrop
import com.sbro.emucorer.data.AppFontChoice
import com.sbro.emucorer.data.HomeBackgroundRepository
import com.sbro.emucorer.data.HomeBackgroundPreset
import com.sbro.emucorer.data.HomeBackgroundType
import com.sbro.emucorer.data.EmulationSideArtwork
import com.sbro.emucorer.data.EmulationSideArtworkRepository
import com.sbro.emucorer.data.RetroArchShaderPreset
import com.sbro.emucorer.data.RetroArchShaderRepository
import com.sbro.emucorer.data.PatchDatabaseDownloader
import com.sbro.emucorer.data.PatchDatabaseInstallProgress
import com.sbro.emucorer.data.PatchDatabaseInstallStage
import com.sbro.emucorer.data.ShaderPackInstallProgress
import com.sbro.emucorer.data.ShaderPackInstallStage
import com.sbro.emucorer.data.TouchControlVisualStyle
import com.sbro.emucorer.data.TouchControlPressEffect
import com.sbro.emucorer.data.GameMenuLayoutStyle
import com.sbro.emucorer.data.DrawerVisualStyle
import com.sbro.emucorer.data.DefaultDrawerItemOrder
import com.sbro.emucorer.data.DrawerGroupId
import com.sbro.emucorer.data.DrawerItemId
import com.sbro.emucorer.data.GameMenuTabId
import com.sbro.emucorer.data.GameMenuSectionId
import com.sbro.emucorer.data.DefaultGameMenuTabOrder
import com.sbro.emucorer.data.DefaultGameMenuSectionOrder
import com.sbro.emucorer.data.AppPreferences.Companion.FPS_OVERLAY_MODE_DETAILED
import com.sbro.emucorer.data.CustomGameCoverRepository
import com.sbro.emucorer.data.GamepadStickTuning
import com.sbro.emucorer.data.CoverArtRepository
import com.sbro.emucorer.data.CoverCacheClearResult
import com.sbro.emucorer.data.CustomFontRepository
import com.sbro.emucorer.data.CustomThemeConfig
import com.sbro.emucorer.data.CustomThemeLibrary
import com.sbro.emucorer.data.CustomTouchControlLibrary
import com.sbro.emucorer.data.SettingsSnapshot
import com.sbro.emucorer.data.UiSoundKind
import com.sbro.emucorer.data.UiSoundRepository
import com.sbro.emucorer.data.UiSoundSettings
import com.sbro.emucorer.data.PerformanceOverlayMetrics
import com.sbro.emucorer.ui.common.clearCoverImageMemoryCache
import com.sbro.emucorer.ui.theme.ThemeMode
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharingStarted
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.stateIn
import kotlinx.coroutines.withContext
import kotlin.time.Duration.Companion.milliseconds
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.flow.map
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch

data class SettingsUiState(
    val isLoaded: Boolean = false,
    val showMediatekCompatibilityNotice: Boolean = false,
    val themeMode: ThemeMode = ThemeMode.SYSTEM,
    val customTheme: CustomThemeConfig = CustomThemeConfig.Default,
    val customThemeLibrary: CustomThemeLibrary = CustomThemeLibrary.Empty,
    val customTouchControls: CustomTouchControlLibrary = CustomTouchControlLibrary.Empty,
    val appFontChoice: AppFontChoice = AppFontChoice.SYSTEM,
    val appFontScale: Float = AppPreferences.DEFAULT_APP_FONT_SCALE,
    val interfaceScale: Float = AppPreferences.DEFAULT_INTERFACE_SCALE,
    val animationSpeeds: AnimationSpeeds = AnimationSpeeds(),
    val customFontName: String? = null,
    val uiSounds: UiSoundSettings = UiSoundSettings(),
    val homeGridScale: Float = AppPreferences.DEFAULT_HOME_GRID_SCALE,
    val homeBackgroundType: HomeBackgroundType = HomeBackgroundType.NONE,
    val homeBackgroundPreset: HomeBackgroundPreset = HomeBackgroundPreset.OLYMPUS,
    val homeBackgroundRevision: Int = 0,
    val homeBackgroundDim: Int = AppPreferences.DEFAULT_HOME_BACKGROUND_DIM,
    val emulationSideArtwork: EmulationSideArtwork = EmulationSideArtwork.NONE,
    val emulationSideArtworkRevision: Int = 0,
    val emulationSideArtworkDim: Int = AppPreferences.DEFAULT_EMULATION_SIDE_ARTWORK_DIM,
    val isSideArtworkImporting: Boolean = false,
    val shaderChainEnabled: Boolean = false,
    val shaderChainPreset: String = "",
    val shaderPresets: List<RetroArchShaderPreset> = emptyList(),
    val isShaderPackInstalled: Boolean = false,
    val isShaderPackBusy: Boolean = false,
    val shaderPackProgress: ShaderPackInstallProgress? = null,
    val shaderPackMessageResId: Int? = null,
    val patchDatabaseUseOfficial: Boolean = true,
    val patchDatabaseCustomUrl: String? = null,
    val installedPatchCount: Int = 0,
    val isPatchDatabaseBusy: Boolean = false,
    val patchDatabaseProgress: PatchDatabaseInstallProgress? = null,
    val patchDatabaseMessageResId: Int? = null,
    val patchDatabaseMessageCount: Int? = null,
    val touchControlVisualStyle: TouchControlVisualStyle = TouchControlVisualStyle.CLASSIC,
    val touchControlPressEffect: TouchControlPressEffect = TouchControlPressEffect.GROW,
    val gameMenuLayoutStyle: GameMenuLayoutStyle = GameMenuLayoutStyle.SIDEBAR,
    val drawerVisualStyle: DrawerVisualStyle = DrawerVisualStyle.CLASSIC,
    val hiddenDrawerItems: Set<DrawerItemId> = emptySet(),
    val drawerItemOrder: List<DrawerItemId> = DefaultDrawerItemOrder,
    val gameMenuTabOrder: List<GameMenuTabId> = DefaultGameMenuTabOrder,
    val hiddenGameMenuTabs: Set<GameMenuTabId> = emptySet(),
    val gameMenuSectionOrder: List<GameMenuSectionId> = DefaultGameMenuSectionOrder,
    val hiddenGameMenuSections: Set<GameMenuSectionId> = emptySet(),
    val isBackgroundImporting: Boolean = false,
    val customizationMessageResId: Int? = null,
    val proState: ProPurchaseState = ProPurchaseState(),
    val languageTag: String? = null,
    val tvInterfaceMode: TvInterfaceMode = TvInterfaceMode.AUTO,
    val renderer: Int = RendererDefaults.defaultForHardware(),
    val upscaleMultiplier: Float = UPSCALE_DEFAULT,
    val aspectRatio: Int = 1,
    val displayCrop: DisplayCrop = DisplayCrop.None,
    val audioVolume: Int = AudioDefaults.VOLUME_DEFAULT,
    val audioMuted: Boolean = false,
    val audioOutputLatencyMs: Int = AudioDefaults.OUTPUT_LATENCY_MS_DEFAULT,
    val audioMinimalOutputLatency: Boolean = AudioDefaults.MINIMAL_OUTPUT_LATENCY_DEFAULT,
    val padVibration: Boolean = true,
    val padVibrationStrength: Int = AppPreferences.DEFAULT_PAD_VIBRATION_STRENGTH,
    val padVibrationFallback: Boolean = true,
    val showFps: Boolean = true,
    val fpsOverlayMode: Int = FPS_OVERLAY_MODE_DETAILED,
    val fpsOverlayCorner: Int = AppPreferences.FPS_OVERLAY_CORNER_TOP_RIGHT,
    val fpsOverlayScale: Int = AppPreferences.DEFAULT_FPS_OVERLAY_SCALE,
    val fpsOverlayMetrics: Int = PerformanceOverlayMetrics.DEFAULT,
    val confirmSaveLoadActions: Boolean = true,
    val backButtonExitsGame: Boolean = false,
    val keepScreenOn: Boolean = true,
    val respectDisplayCutout: Boolean = false,
    val showRecentGames: Boolean = true,
    val showHomeSearch: Boolean = false,
    val preferEnglishGameTitles: Boolean = false,
    val biosPath: String? = null,
    val gamePaths: List<String> = emptyList(),
    val emulatorDataPath: String? = null,
    val sdCardDataPath: String? = null,
    val coverDownloadBaseUrl: String? = null,
    val coverArtStyle: Int = AppPreferences.COVER_ART_STYLE_DEFAULT,
    val appVersion: String = BuildConfig.VERSION_NAME,
    val coreName: String = "unknown",
    val coreVersion: String = "unknown",
    val enableFastBoot: Boolean = true,
    val frameSkip: Int = 0,
    val textureFiltering: Int = 0,
    val enableWidescreenPatches: Boolean = false,
    // Overlay
    val overlayScale: Int = 100,
    val overlayOpacity: Int = AppPreferences.DEFAULT_OVERLAY_OPACITY,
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
    val leftStickSensitivity: Int = AppPreferences.DEFAULT_STICK_SENSITIVITY,
    val rightStickSensitivity: Int = AppPreferences.DEFAULT_STICK_SENSITIVITY,
    val invertLeftStick: Boolean = false,
    val invertRightStick: Boolean = false,
    val invertLeftStickHorizontal: Boolean = false,
    val invertRightStickHorizontal: Boolean = false,
    // Gamepad
    val enableAutoGamepad: Boolean = true,
    val preferExternalGamepadPlayerOne: Boolean = AppPreferences.DEFAULT_PREFER_EXTERNAL_GAMEPAD_PLAYER_ONE,
    val hideOverlayOnGamepad: Boolean = true,
    val gamepadSticks: GamepadStickTuning = GamepadStickTuning(),
    val gamepadRightStickUpToR2: Boolean = false,
    val gamepadRightStickDownToL2: Boolean = false,
    val gamepadButtonHaptics: Boolean = false,
    val gamepadBindingsByPad: Map<Int, Map<String, Int>> = emptyMap(),
    val appUpdate: AppUpdateUiState = AppUpdateUiState(),
    val frameLimitEnabled: Boolean = true,
    val targetFps: Int = 0,
    val enableIcacheEmulation: Boolean = false,
    val enableCddaAudio: Boolean = true,
    val multitapMode: Int = 0
) {
    // Derived views over proState. They keep the huge SettingsUiState data class below the
    // dex limit of 255 method parameters for the generated copy$default method.
    val gamepadStickDeadzone: Int get() = gamepadSticks.stickDeadzone
    val gamepadLeftStickSensitivity: Int get() = gamepadSticks.leftStickSensitivity
    val gamepadRightStickSensitivity: Int get() = gamepadSticks.rightStickSensitivity
    val gamepadLeftStickNegativeDeadzone: Int get() = gamepadSticks.leftStickNegativeDeadzone
    val gamepadRightStickNegativeDeadzone: Int get() = gamepadSticks.rightStickNegativeDeadzone
    val gamepadLeftStickAntiDeadzone: Int get() = gamepadSticks.leftStickAntiDeadzone
    val gamepadRightStickAntiDeadzone: Int get() = gamepadSticks.rightStickAntiDeadzone
    val gamepadLeftStickCurve: Int get() = gamepadSticks.leftStickCurve
    val gamepadRightStickCurve: Int get() = gamepadSticks.rightStickCurve
    val isProUnlocked: Boolean get() = proState.isProUnlocked
    val proPrice: String? get() = proState.productPrice
    val proProducts: List<ProProductOffer> get() = proState.products
    val ownedProProductIds: Set<String> get() = proState.ownedProductIds
    val isProPurchaseStatusVerified: Boolean get() = proState.isPurchaseStatusVerified
    val isProProductLoading: Boolean get() = proState.isProductLoading
    val isProPurchaseInProgress: Boolean get() = proState.isPurchaseInProgress
    val proPurchaseMessageResId: Int? get() = proState.messageResId
}

data class AppUpdateUiState(
    val releaseHistory: List<AppUpdateRelease> = emptyList(),
    val historyLoading: Boolean = false,
    val historyErrorMessage: String? = null
)

private const val FOUND_SETTINGS_KEPT = 8

class SettingsViewModel(application: Application) : AndroidViewModel(application) {

    private val preferences = AppPreferences(application)
    private val customFontRepository = CustomFontRepository(application)
    private val uiSoundRepository = UiSoundRepository(application)
    private val homeBackgroundRepository = HomeBackgroundRepository(application)
    private val emulationSideArtworkRepository = EmulationSideArtworkRepository(application)
    private val retroArchShaderRepository = RetroArchShaderRepository(application)
    private val patchDatabaseDownloader = PatchDatabaseDownloader(application)
    private val appUpdateRepository = AppUpdateRepository(application)
    private val proPurchaseManager = ProPurchaseManager.getInstance(application)
    private val _uiState = MutableStateFlow(SettingsUiState())
    val uiState: StateFlow<SettingsUiState> = _uiState.asStateFlow()
    val showPatchMessages: StateFlow<Boolean> = preferences.showPatchMessages
        .stateIn(viewModelScope, SharingStarted.WhileSubscribed(5_000), false)
    val memoryCardNotificationsEnabled: StateFlow<Boolean> = preferences.memoryCardNotifications
        .stateIn(viewModelScope, SharingStarted.WhileSubscribed(5_000), false)
    val floatingQuickActionsEnabled: StateFlow<Boolean> = preferences.floatingQuickActionsEnabled
        .stateIn(viewModelScope, SharingStarted.WhileSubscribed(5_000), false)
    /** Null until read: the screen waits for it, so that it never opens in one look and turns into the other. */
    val settingsLook: StateFlow<SettingsLook?> = preferences.settingsLook.map { SettingsLook.of(it) }
        .stateIn(viewModelScope, SharingStarted.Eagerly, null)

    fun setSettingsLook(look: SettingsLook) = viewModelScope.launch { preferences.setSettingsLook(look.preferenceValue) }

    val settingsFound: StateFlow<List<String>> = preferences.settingsFound
        .stateIn(viewModelScope, SharingStarted.WhileSubscribed(5_000), emptyList())

    /** Remembers an option opened from the search; [ref] is SettingsSearchEntry.ref. */
    fun rememberFoundSetting(ref: String) = viewModelScope.launch {
        preferences.setSettingsFound((listOf(ref) + preferences.settingsFound.first().minus(ref)).take(FOUND_SETTINGS_KEPT))
    }

    fun forgetFoundSettings() = viewModelScope.launch { preferences.setSettingsFound(emptyList()) }

    val orientationLock: StateFlow<Int> = preferences.orientationLock
        .stateIn(viewModelScope, SharingStarted.WhileSubscribed(5_000), AppPreferences.ORIENTATION_LOCK_AUTO)
    val homeSwipes: StateFlow<HomeSwipes> = preferences.homeSwipes
        .stateIn(viewModelScope, SharingStarted.WhileSubscribed(5_000), HomeSwipes())
    val emulationAllowsBothOrientations: StateFlow<Boolean> = preferences.emulationAllowsBothOrientations
        .stateIn(viewModelScope, SharingStarted.WhileSubscribed(5_000), false)
    private var mediatekCompatibilityNoticeChecked = false

    init {
        initializeAboutInfo()
        refreshShaderPresets()
        refreshPatchDatabaseState()
        viewModelScope.launch {
            preferences.interfaceScale.collect { scale -> _uiState.update { it.copy(interfaceScale = scale) } }
        }
        viewModelScope.launch {
            preferences.animationSpeeds.collect { speeds -> _uiState.update { it.copy(animationSpeeds = speeds) } }
        }
        viewModelScope.launch {
            preferences.settingsSnapshot.collect { snapshot ->
                applySettingsSnapshot(snapshot)
            }
        }
        refreshEmulatorDataLocations()
        viewModelScope.launch {
            proPurchaseManager.state.collect { proState ->
                _uiState.update { currentUiState -> currentUiState.copy(proState = proState) }
            }
        }
    }

    private fun initializeAboutInfo() {
        val application = getApplication<Application>()
        val appVersion = runCatching {
            application.packageManager.getPackageInfo(application.packageName, 0).versionName
        }.getOrNull()?.takeIf { it.isNotBlank() } ?: BuildConfig.VERSION_NAME
        _uiState.update { currentUiState -> currentUiState.copy(
            appVersion = appVersion,
            coreName = CORE_NAME,
            coreVersion = CORE_VERSION
        ) }
    }

    internal fun applySettingsSnapshot(snapshot: SettingsSnapshot) {
        _uiState.update { currentUiState -> currentUiState.copy(
            isLoaded = true,
            themeMode = snapshot.themeMode,
            customTheme = snapshot.customTheme,
            customThemeLibrary = snapshot.customThemeLibrary,
            customTouchControls = snapshot.customTouchControls,
            appFontChoice = snapshot.appFontChoice,
            appFontScale = snapshot.appFontScale,
            customFontName = snapshot.customFontName,
            uiSounds = snapshot.uiSounds,
            homeGridScale = snapshot.homeGridScale,
            homeBackgroundType = snapshot.homeBackgroundType,
            homeBackgroundPreset = snapshot.homeBackgroundPreset,
            homeBackgroundRevision = snapshot.homeBackgroundRevision,
            homeBackgroundDim = snapshot.homeBackgroundDim,
            emulationSideArtwork = snapshot.emulationSideArtwork,
            emulationSideArtworkRevision = snapshot.emulationSideArtworkRevision,
            emulationSideArtworkDim = snapshot.emulationSideArtworkDim,
            shaderChainEnabled = snapshot.shaderChainEnabled,
            shaderChainPreset = snapshot.shaderChainPreset,
            touchControlVisualStyle = snapshot.touchControlVisualStyle,
            touchControlPressEffect = snapshot.touchControlPressEffect,
            gameMenuLayoutStyle = snapshot.gameMenuLayoutStyle,
            drawerVisualStyle = snapshot.drawerVisualStyle,
            hiddenDrawerItems = snapshot.hiddenDrawerItems,
            drawerItemOrder = snapshot.drawerItemOrder,
            gameMenuTabOrder = snapshot.gameMenuTabOrder,
            hiddenGameMenuTabs = snapshot.hiddenGameMenuTabs,
            gameMenuSectionOrder = snapshot.gameMenuSectionOrder,
            hiddenGameMenuSections = snapshot.hiddenGameMenuSections,
            languageTag = snapshot.languageTag,
            tvInterfaceMode = snapshot.tvInterfaceMode,
            renderer = snapshot.renderer,
            upscaleMultiplier = snapshot.upscaleMultiplier,
            aspectRatio = snapshot.aspectRatio,
            displayCrop = snapshot.displayCrop,
            audioVolume = snapshot.audioVolume,
            audioMuted = snapshot.audioMuted,
            audioOutputLatencyMs = snapshot.audioOutputLatencyMs,
            audioMinimalOutputLatency = snapshot.audioMinimalOutputLatency,
            padVibration = snapshot.padVibration,
            padVibrationStrength = snapshot.padVibrationStrength,
            padVibrationFallback = snapshot.padVibrationFallback,
            showFps = snapshot.showFps,
            fpsOverlayMode = snapshot.fpsOverlayMode,
            fpsOverlayCorner = snapshot.fpsOverlayCorner,
            fpsOverlayScale = snapshot.fpsOverlayScale,
            fpsOverlayMetrics = snapshot.fpsOverlayMetrics,
            confirmSaveLoadActions = snapshot.confirmSaveLoadActions,
            backButtonExitsGame = snapshot.backButtonExitsGame,
            keepScreenOn = snapshot.keepScreenOn,
            respectDisplayCutout = snapshot.respectDisplayCutout,
            showRecentGames = snapshot.showRecentGames,
            showHomeSearch = snapshot.showHomeSearch,
            preferEnglishGameTitles = snapshot.preferEnglishGameTitles,
            biosPath = snapshot.biosPath,
            gamePaths = snapshot.gamePaths,
            emulatorDataPath = snapshot.emulatorDataPath,
            coverDownloadBaseUrl = snapshot.coverDownloadBaseUrl,
            coverArtStyle = snapshot.coverArtStyle,
            enableFastBoot = snapshot.enableFastBoot,
            frameSkip = snapshot.frameSkip,
            textureFiltering = snapshot.textureFiltering,
            enableWidescreenPatches = snapshot.enableWidescreenPatches,
            patchDatabaseUseOfficial = snapshot.patchDatabaseUseOfficial,
            patchDatabaseCustomUrl = snapshot.patchDatabaseCustomUrl,
            overlayScale = snapshot.overlayScale,
            overlayOpacity = snapshot.overlayOpacity,
            racingMode = snapshot.racingMode,
            stickyButtons = snapshot.stickyButtons,
            touchscreenRightStick = snapshot.touchscreenRightStick,
            touchscreenRightStickSensitivity = snapshot.touchscreenRightStickSensitivity,
            touchscreenLeftStick = snapshot.touchscreenLeftStick,
            touchscreenLeftStickSensitivity = snapshot.touchscreenLeftStickSensitivity,
            touchHaptics = snapshot.touchHaptics,
            touchHapticsPreset = snapshot.touchHapticsPreset,
            touchHapticsStrength = snapshot.touchHapticsStrength,
            gyroMode = snapshot.gyroMode,
            gyroSensitivity = snapshot.gyroSensitivity,
            gyroSmoothing = snapshot.gyroSmoothing,
            gyroInvertX = snapshot.gyroInvertX,
            gyroInvertY = snapshot.gyroInvertY,
            leftStickSensitivity = snapshot.leftStickSensitivity,
            rightStickSensitivity = snapshot.rightStickSensitivity,
            invertLeftStick = snapshot.invertLeftStick,
            invertRightStick = snapshot.invertRightStick,
            invertLeftStickHorizontal = snapshot.invertLeftStickHorizontal,
            invertRightStickHorizontal = snapshot.invertRightStickHorizontal,
            enableAutoGamepad = snapshot.enableAutoGamepad,
            preferExternalGamepadPlayerOne = snapshot.preferExternalGamepadPlayerOne,
            hideOverlayOnGamepad = snapshot.hideOverlayOnGamepad,
            gamepadSticks = GamepadStickTuning(
                stickDeadzone = snapshot.gamepadStickDeadzone,
                leftStickSensitivity = snapshot.gamepadLeftStickSensitivity,
                rightStickSensitivity = snapshot.gamepadRightStickSensitivity,
                leftStickNegativeDeadzone = snapshot.gamepadLeftStickNegativeDeadzone,
                rightStickNegativeDeadzone = snapshot.gamepadRightStickNegativeDeadzone,
                leftStickAntiDeadzone = snapshot.gamepadLeftStickAntiDeadzone,
                rightStickAntiDeadzone = snapshot.gamepadRightStickAntiDeadzone,
                leftStickCurve = snapshot.gamepadLeftStickCurve,
                rightStickCurve = snapshot.gamepadRightStickCurve
            ),
            gamepadRightStickUpToR2 = snapshot.gamepadRightStickUpToR2,
            gamepadRightStickDownToL2 = snapshot.gamepadRightStickDownToL2,
            gamepadButtonHaptics = snapshot.gamepadButtonHaptics,
            gamepadBindingsByPad = snapshot.gamepadBindingsByPad,
            frameLimitEnabled = snapshot.frameLimitEnabled,
            targetFps = snapshot.targetFps,
            enableIcacheEmulation = snapshot.enableIcacheEmulation,
            enableCddaAudio = snapshot.enableCddaAudio,
            multitapMode = snapshot.multitapMode
        ) }
    }

    /**
     * Safety net for the settings destination: never leave the user on the loading
     * spinner if a concurrent writer lost the first snapshot emission.
     */
    fun ensureSettingsLoaded() {
        if (_uiState.value.isLoaded) return
        viewModelScope.launch {
            runCatching { preferences.settingsSnapshot.first() }
                .onSuccess(::applySettingsSnapshot)
        }
    }

    fun checkMediatekCompatibilityNotice() {
        if (mediatekCompatibilityNoticeChecked) return
        mediatekCompatibilityNoticeChecked = true
        if (!GpuHardwareProfiles.isMediaTekHardware()) return

        viewModelScope.launch {
            if (!preferences.mediatekSettingsNoticeShown.first()) {
                _uiState.update { currentUiState -> currentUiState.copy(showMediatekCompatibilityNotice = true) }
            }
        }
    }

    fun dismissMediatekCompatibilityNotice() {
        _uiState.update { currentUiState -> currentUiState.copy(showMediatekCompatibilityNotice = false) }
        viewModelScope.launch {
            preferences.markMediatekSettingsNoticeShown()
        }
    }

    fun purchasePro(
        activity: Activity,
        tier: ProPurchaseTier = ProPurchaseTier.BASE,
        source: String = "other"
    ) {
        proPurchaseManager.purchase(activity, tier, source)
    }

    fun restoreProPurchases() { proPurchaseManager.restorePurchases(showMessage = true) }

    fun clearProPurchaseMessage() { proPurchaseManager.clearMessage() }

    fun setThemeMode(mode: ThemeMode) = viewModelScope.launch {
        preferences.setThemeMode(mode)
        if (mode == ThemeMode.NEON) {
            preferences.setTouchControlVisualStyle(TouchControlVisualStyle.MODERN)
        }
    }
    val themePackageId: Flow<String?> = preferences.themePackageId

    fun applyThemePackage(id: String, requiresPro: Boolean) = viewModelScope.launch {
        preferences.applyThemePackage(id, requiresPro)
    }

    fun saveCustomThemeLibrary(library: CustomThemeLibrary, activate: Boolean) {
        if (!_uiState.value.isProUnlocked) return

        val safeLibrary = library.sanitized()
        val activeConfig = safeLibrary.activeTheme()?.config
        _uiState.update { state ->
            state.copy(
                themeMode = when {
                    activate && activeConfig != null -> ThemeMode.CUSTOM
                    state.themeMode == ThemeMode.CUSTOM && activeConfig == null -> ThemeMode.SYSTEM
                    else -> state.themeMode
                },
                customTheme = activeConfig ?: CustomThemeConfig.Default,
                customThemeLibrary = safeLibrary
            )
        }
        viewModelScope.launch {
            preferences.setCustomThemeLibrary(safeLibrary, activate)
        }
    }

    fun saveCustomTouchControls(library: CustomTouchControlLibrary) {
        if (!_uiState.value.isProUnlocked) return

        val safeLibrary = library.sanitized()
        _uiState.update { currentUiState -> currentUiState.copy(customTouchControls = safeLibrary) }
        viewModelScope.launch {
            preferences.setCustomTouchControls(safeLibrary)
        }
    }
    fun setAppFontChoice(choice: AppFontChoice) = viewModelScope.launch {
        if (choice == AppFontChoice.CUSTOM && customFontRepository.installedFile() == null) return@launch
        preferences.setAppFontChoice(choice)
    }

    fun installCustomFont(uri: Uri) = viewModelScope.launch {
        _uiState.update { currentUiState -> currentUiState.copy(customizationMessageResId = null) }
        val result = customFontRepository.install(uri)
        result.getOrNull()?.let { installed ->
            preferences.setCustomFontInstalled(installed.displayName)
        }
        _uiState.update { currentUiState -> currentUiState.copy(
            customizationMessageResId = if (result.isSuccess) {
                com.sbro.emucorer.R.string.settings_customization_custom_font_applied
            } else {
                com.sbro.emucorer.R.string.settings_customization_custom_font_failed
            }
        ) }
    }

    fun setUiSoundEnabled(kind: UiSoundKind, enabled: Boolean) = viewModelScope.launch {
        preferences.setUiSoundEnabled(kind, enabled)
    }

    fun setUiSoundVolume(kind: UiSoundKind, volume: Int) = viewModelScope.launch {
        preferences.setUiSoundVolume(kind, volume)
    }

    fun selectUiSoundPreset(kind: UiSoundKind, presetId: String) = viewModelScope.launch(Dispatchers.IO) {
        // A built-in preset replaces any imported file, so the private copy is deleted.
        preferences.setUiSoundPreset(kind, presetId)
        uiSoundRepository.clear(kind)
    }

    fun installUiSound(kind: UiSoundKind, uri: Uri) = viewModelScope.launch {
        _uiState.update { it.copy(customizationMessageResId = null) }
        val result = uiSoundRepository.install(kind, uri)
        result.getOrNull()?.let { installed ->
            preferences.setUiSoundCustomInstalled(kind, installed.displayName)
        }
        _uiState.update { it.copy(
            customizationMessageResId = if (result.isSuccess) {
                com.sbro.emucorer.R.string.settings_customization_sound_applied
            } else {
                com.sbro.emucorer.R.string.settings_customization_sound_failed
            }
        ) }
    }

    fun clearCustomFont() = viewModelScope.launch(Dispatchers.IO) {
        customFontRepository.clear()
        preferences.clearCustomFont()
        _uiState.update { currentUiState -> currentUiState.copy(
            customizationMessageResId = com.sbro.emucorer.R.string.settings_customization_custom_font_removed
        ) }
    }

    /** A ready-made speed takes the separate ones along; they are for those who want them different afterwards. */
    fun setAnimationSpeed(scale: Float) = viewModelScope.launch {
        preferences.setAnimationSpeeds(AnimationSpeeds(all = scale))
    }

    fun setAnimationSpeed(kind: MotionKind, scale: Float) = viewModelScope.launch {
        preferences.setAnimationSpeeds(_uiState.value.animationSpeeds.with(kind, scale))
    }

    fun setInterfaceScale(scale: Float) = viewModelScope.launch {
        preferences.setInterfaceScale(scale)
    }

    fun setAppFontScale(scale: Float) = viewModelScope.launch {
        preferences.setAppFontScale(scale)
    }

    fun setHomeGridScale(scale: Float) = viewModelScope.launch {
        preferences.setHomeGridScale(scale)
    }

    fun setHomeBackgroundDim(dim: Int) = viewModelScope.launch {
        preferences.setHomeBackgroundDim(dim)
    }

    fun setEmulationSideArtworkDim(dim: Int) = viewModelScope.launch {
        preferences.setEmulationSideArtworkDim(dim)
    }

    /** Picking a built-in style takes off a Hub skin, which would cover it. */
    fun setTouchControlVisualStyle(style: TouchControlVisualStyle) = viewModelScope.launch {
        preferences.setTouchControlVisualStyle(style)
        preferences.setTouchControlSkinPack(null)
    }

    fun setGameMenuLayoutStyle(style: GameMenuLayoutStyle) = viewModelScope.launch {
        preferences.setGameMenuLayoutStyle(style)
    }

    fun setDrawerVisualStyle(style: DrawerVisualStyle) = viewModelScope.launch {
        preferences.setDrawerVisualStyle(style)
    }

    /** Changes places with the item before or after it in its part of the drawer. */
    fun moveDrawerItem(item: DrawerItemId, direction: Int) = viewModelScope.launch {
        val order = _uiState.value.drawerItemOrder
        val group = DrawerGroupId.entries.first { item in it.items }.ordered(order)
        val other = group.getOrNull(group.indexOf(item) + direction) ?: return@launch
        preferences.setDrawerItemOrder(order.map { if (it == item) other else if (it == other) item else it })
    }

    fun setDrawerItemVisible(item: DrawerItemId, visible: Boolean) = viewModelScope.launch {
        if (item.required) return@launch
        val hidden = _uiState.value.hiddenDrawerItems.toMutableSet()
        if (visible) hidden.remove(item) else hidden.add(item)
        preferences.setHiddenDrawerItems(hidden)
    }

    fun setGameMenuTabVisible(tab: GameMenuTabId, visible: Boolean) = viewModelScope.launch {
        if (tab == GameMenuTabId.SESSION) return@launch
        val hidden = _uiState.value.hiddenGameMenuTabs.toMutableSet()
        if (visible) hidden.remove(tab) else hidden.add(tab)
        preferences.setHiddenGameMenuTabs(hidden)
    }

    fun moveGameMenuTab(tab: GameMenuTabId, direction: Int) = viewModelScope.launch {
        val order = _uiState.value.gameMenuTabOrder.toMutableList()
        val from = order.indexOf(tab)
        val to = (from + direction).coerceIn(0, order.lastIndex)
        if (from >= 0 && from != to) {
            order.removeAt(from)
            order.add(to, tab)
            preferences.setGameMenuTabOrder(order)
        }
    }

    fun setGameMenuSectionVisible(section: GameMenuSectionId, visible: Boolean) = viewModelScope.launch {
        val hidden = _uiState.value.hiddenGameMenuSections.toMutableSet()
        if (visible) hidden.remove(section) else hidden.add(section)
        preferences.setHiddenGameMenuSections(hidden)
    }

    fun moveGameMenuSection(section: GameMenuSectionId, direction: Int) = viewModelScope.launch {
        val order = _uiState.value.gameMenuSectionOrder.toMutableList()
        val sameTab = order.filter { it.tab == section.tab }
        val fromWithinTab = sameTab.indexOf(section)
        val toWithinTab = (fromWithinTab + direction).coerceIn(0, sameTab.lastIndex)
        if (fromWithinTab < 0 || fromWithinTab == toWithinTab) return@launch

        val reorderedTab = sameTab.toMutableList().apply {
            removeAt(fromWithinTab)
            add(toWithinTab, section)
        }
        var nextIndex = 0
        val normalized = order.map { current ->
            if (current.tab == section.tab) reorderedTab[nextIndex++] else current
        }
        preferences.setGameMenuSectionOrder(normalized)
    }

    fun resetGameMenuCustomization() = viewModelScope.launch {
        preferences.setGameMenuLayoutStyle(GameMenuLayoutStyle.SIDEBAR)
        preferences.setGameMenuTabOrder(DefaultGameMenuTabOrder)
        preferences.setHiddenGameMenuTabs(emptySet())
        preferences.setGameMenuSectionOrder(DefaultGameMenuSectionOrder)
        preferences.setHiddenGameMenuSections(emptySet())
    }

    fun setTouchControlPressEffect(effect: TouchControlPressEffect) = viewModelScope.launch {
        preferences.setTouchControlPressEffect(effect)
    }

    fun installHomeBackground(uri: Uri) = viewModelScope.launch {
        _uiState.update { currentUiState -> currentUiState.copy(
            isBackgroundImporting = true,
            customizationMessageResId = null
        ) }
        val result = homeBackgroundRepository.install(uri)
        result.getOrNull()?.let { preferences.setHomeBackgroundType(it) }
        _uiState.update { currentUiState -> currentUiState.copy(
            isBackgroundImporting = false,
            customizationMessageResId = if (result.isSuccess) {
                com.sbro.emucorer.R.string.settings_customization_background_applied
            } else {
                com.sbro.emucorer.R.string.settings_customization_background_failed
            }
        ) }
    }

    fun setHomeBackgroundPreset(preset: HomeBackgroundPreset) = viewModelScope.launch {
        preferences.setHomeBackgroundPreset(preset)
    }

    fun clearHomeBackground() = viewModelScope.launch(Dispatchers.IO) {
        homeBackgroundRepository.clear()
        preferences.setHomeBackgroundType(HomeBackgroundType.NONE)
        _uiState.update { currentUiState -> currentUiState.copy(
            customizationMessageResId = com.sbro.emucorer.R.string.settings_customization_background_removed
        ) }
    }

    fun setEmulationSideArtwork(artwork: EmulationSideArtwork) = viewModelScope.launch {
        if (artwork != EmulationSideArtwork.CUSTOM || emulationSideArtworkRepository.existingCustomFile() != null) {
            preferences.setEmulationSideArtwork(artwork)
        }
    }

    fun installEmulationSideArtwork(uri: Uri) = viewModelScope.launch {
        _uiState.update { currentUiState -> currentUiState.copy(
            isSideArtworkImporting = true,
            customizationMessageResId = null
        ) }
        val result = emulationSideArtworkRepository.install(uri)
        if (result.isSuccess) {
            preferences.setEmulationSideArtwork(EmulationSideArtwork.CUSTOM)
        }
        _uiState.update { currentUiState -> currentUiState.copy(
            isSideArtworkImporting = false,
            customizationMessageResId = if (result.isSuccess) {
                com.sbro.emucorer.R.string.settings_customization_side_artwork_applied
            } else {
                com.sbro.emucorer.R.string.settings_customization_side_artwork_failed
            }
        ) }
    }

    fun clearCustomEmulationSideArtwork() = viewModelScope.launch(Dispatchers.IO) {
        emulationSideArtworkRepository.clear()
        preferences.setEmulationSideArtwork(EmulationSideArtwork.NONE)
        _uiState.update { currentUiState -> currentUiState.copy(
            customizationMessageResId = com.sbro.emucorer.R.string.settings_customization_side_artwork_removed
        ) }
    }

    fun refreshShaderPresets() = viewModelScope.launch(Dispatchers.IO) {
        val presets = retroArchShaderRepository.listPresets()
        val installed = retroArchShaderRepository.hasInstalledPack()
        _uiState.update { currentUiState -> currentUiState.copy(
            shaderPresets = presets,
            isShaderPackInstalled = installed
        ) }
    }

    fun setShaderChainEnabled(enabled: Boolean) = viewModelScope.launch {
        val preset = _uiState.value.shaderChainPreset
        preferences.setShaderChain(enabled, preset)
        EmulatorBridge.setSetting("EmuCore/GS", "ShaderChainPreset", preset)
        EmulatorBridge.setSetting("EmuCore/GS", "ShaderChainEnabled", enabled.toString())
    }

    fun setShaderChainPreset(path: String) = viewModelScope.launch {
        val enabled = path.isNotBlank() && _uiState.value.shaderChainEnabled
        preferences.setShaderChain(enabled, path)
        EmulatorBridge.setSetting("EmuCore/GS", "ShaderChainPreset", path)
        EmulatorBridge.setSetting("EmuCore/GS", "ShaderChainEnabled", enabled.toString())
    }

    suspend fun removeShaderPresets(paths: Set<String>): Boolean {
        if (_uiState.value.isShaderPackBusy) return false
        _uiState.update { currentUiState -> currentUiState.copy(isShaderPackBusy = true) }
        var removalCommitted = false
        val removed = com.sbro.emucorer.data.RemovedShaderPresetPaths(paths)
        val activePreset = _uiState.value.shaderChainPreset
        return try {
            withContext(Dispatchers.IO) {
                val _ = retroArchShaderRepository.removePresets(paths).getOrThrow()
                removalCommitted = true
                com.sbro.emucorer.data.ShaderPresetSelectionCleanup.clearRemovedSelections(
                    preferences, com.sbro.emucorer.data.PerGameSettingsRepository(getApplication()), paths
                )
            }
            true
        } catch (error: kotlinx.coroutines.CancellationException) {
            throw error
        } catch (_: Exception) {
            false
        } finally {
            try {
                if (removalCommitted) withContext(kotlinx.coroutines.NonCancellable) {
                    // A committed tombstone must clear the live selection even if persistence failed.
                    val runtimePreset = withContext(Dispatchers.IO) {
                        EmulatorBridge.getSetting("EmuCore/GS", "ShaderChainPreset")
                    }
                    if (removed.contains(runtimePreset)) {
                        val _ = runCatching {
                            EmulatorBridge.setSetting("EmuCore/GS", "ShaderChainEnabled", "false")
                            EmulatorBridge.setSetting("EmuCore/GS", "ShaderChainPreset", "")
                        }
                    }
                    val remaining = runCatching {
                        withContext(Dispatchers.IO) { retroArchShaderRepository.listPresets() }
                    }.getOrElse { _uiState.value.shaderPresets.filterNot { removed.contains(it.absolutePath) } }
                    val installed = runCatching {
                        withContext(Dispatchers.IO) { retroArchShaderRepository.hasInstalledPack() }
                    }.getOrDefault(_uiState.value.isShaderPackInstalled)
                    _uiState.update { currentUiState -> currentUiState.copy(
                        shaderPresets = remaining,
                        isShaderPackInstalled = installed,
                        shaderChainEnabled = if (removed.contains(activePreset)) false else currentUiState.shaderChainEnabled,
                        shaderChainPreset = if (removed.contains(activePreset)) "" else currentUiState.shaderChainPreset
                    ) }
                }
            } finally {
                _uiState.update { currentUiState -> currentUiState.copy(isShaderPackBusy = false) }
            }
        }
    }

    fun downloadOfficialShaderPack() {
        installShaderPack(
            initialProgress = ShaderPackInstallProgress(ShaderPackInstallStage.DOWNLOADING)
        ) { onProgress ->
            retroArchShaderRepository.downloadOfficialPack(onProgress)
        }
    }

    fun importShaderPack(uri: Uri) = installShaderPack(
        initialProgress = ShaderPackInstallProgress(ShaderPackInstallStage.INSTALLING)
    ) {
        retroArchShaderRepository.importArchive(uri)
    }

    private fun installShaderPack(
        initialProgress: ShaderPackInstallProgress,
        block: ((ShaderPackInstallProgress) -> Unit) -> Result<Int>
    ) = viewModelScope.launch(Dispatchers.IO) {
        if (_uiState.value.isShaderPackBusy) return@launch
        _uiState.update { currentUiState -> currentUiState.copy(
            isShaderPackBusy = true,
            shaderPackProgress = initialProgress,
            shaderPackMessageResId = null
        ) }
        val result = block { progress ->
            _uiState.update { currentUiState -> currentUiState.copy(shaderPackProgress = progress) }
        }
        val presets = retroArchShaderRepository.listPresets()
        val installed = retroArchShaderRepository.hasInstalledPack()
        _uiState.update { currentUiState -> currentUiState.copy(
            isShaderPackBusy = false,
            shaderPackProgress = null,
            shaderPresets = presets,
            isShaderPackInstalled = installed,
            shaderPackMessageResId = if (result.isSuccess) {
                com.sbro.emucorer.R.string.settings_shader_pack_installed
            } else {
                com.sbro.emucorer.R.string.settings_shader_pack_failed
            }
        ) }
    }

    fun clearShaderPackMessage() {
        _uiState.update { currentUiState -> currentUiState.copy(shaderPackMessageResId = null) }
    }

    fun refreshPatchDatabaseState() = viewModelScope.launch(Dispatchers.IO) {
        val installedCount = patchDatabaseDownloader.installedPatchCount()
        _uiState.update { currentUiState -> currentUiState.copy(
            installedPatchCount = installedCount
        ) }
    }

    fun downloadPatchDatabase() = viewModelScope.launch(Dispatchers.IO) {
        if (_uiState.value.isPatchDatabaseBusy) return@launch
        if (!patchDatabaseDownloader.hasConfiguredSource()) {
            _uiState.update { currentUiState -> currentUiState.copy(
                patchDatabaseMessageResId = com.sbro.emucorer.R.string.settings_patches_source_missing,
                patchDatabaseMessageCount = null
            ) }
            return@launch
        }
        _uiState.update { currentUiState -> currentUiState.copy(
            isPatchDatabaseBusy = true,
            patchDatabaseProgress = PatchDatabaseInstallProgress(PatchDatabaseInstallStage.DOWNLOADING),
            patchDatabaseMessageResId = null,
            patchDatabaseMessageCount = null
        ) }
        val result = patchDatabaseDownloader.download { progress ->
            _uiState.update { currentUiState -> currentUiState.copy(patchDatabaseProgress = progress) }
        }
        val installedCount = patchDatabaseDownloader.installedPatchCount()
        _uiState.update { currentUiState -> currentUiState.copy(
            isPatchDatabaseBusy = false,
            patchDatabaseProgress = null,
            installedPatchCount = installedCount,
            patchDatabaseMessageResId = if (result.isSuccess) {
                com.sbro.emucorer.R.string.settings_patches_download_success
            } else {
                com.sbro.emucorer.R.string.settings_patches_download_failed
            },
            patchDatabaseMessageCount = installedCount.takeIf { result.isSuccess }
        ) }
        if (result.isSuccess) {
            preferences.bumpPatchDatabaseRevision()
            EmulatorBridge.reloadPatches()
        }
    }

    fun clearPatchDatabaseMessage() {
        _uiState.update { currentUiState -> currentUiState.copy(
            patchDatabaseMessageResId = null,
            patchDatabaseMessageCount = null
        ) }
    }

    fun setPatchDatabaseUseOfficial(enabled: Boolean) = viewModelScope.launch {
        preferences.setPatchDatabaseUseOfficial(enabled)
    }

    fun setPatchDatabaseCustomUrl(url: String?) = viewModelScope.launch {
        preferences.setPatchDatabaseCustomUrl(url)
    }

    fun resetCustomization() = viewModelScope.launch(Dispatchers.IO) {
        homeBackgroundRepository.clear()
        emulationSideArtworkRepository.clear()
        customFontRepository.clear()
        uiSoundRepository.clearAll()
        preferences.resetUiSounds()
        preferences.setHomeBackgroundType(HomeBackgroundType.NONE)
        preferences.setHomeBackgroundDim(AppPreferences.DEFAULT_HOME_BACKGROUND_DIM)
        preferences.setEmulationSideArtwork(EmulationSideArtwork.NONE)
        preferences.setEmulationSideArtworkDim(AppPreferences.DEFAULT_EMULATION_SIDE_ARTWORK_DIM)
        preferences.setHomeGridScale(AppPreferences.DEFAULT_HOME_GRID_SCALE)
        preferences.setAppFontChoice(AppFontChoice.SYSTEM)
        preferences.clearCustomFont()
        preferences.setAppFontScale(AppPreferences.DEFAULT_APP_FONT_SCALE)
        preferences.setInterfaceScale(AppPreferences.DEFAULT_INTERFACE_SCALE)
        preferences.setAnimationSpeeds(AnimationSpeeds())
        preferences.setTouchControlVisualStyle(TouchControlVisualStyle.CLASSIC)
        preferences.setTouchControlSkinPack(null)
        preferences.setTouchControlPressEffect(TouchControlPressEffect.GROW)
        preferences.setDrawerVisualStyle(DrawerVisualStyle.CLASSIC)
        preferences.setHiddenDrawerItems(emptySet())
        preferences.setDrawerItemOrder(DefaultDrawerItemOrder)
        preferences.setCustomTheme(CustomThemeConfig.Default)
        _uiState.update { currentUiState -> currentUiState.copy(
            customizationMessageResId = com.sbro.emucorer.R.string.settings_customization_reset_done
        ) }
    }

    fun clearCustomizationMessage() {
        _uiState.update { currentUiState -> currentUiState.copy(customizationMessageResId = null) }
    }
    fun setLanguage(tag: String?) { viewModelScope.launch { preferences.setLanguageTag(tag) } }

    fun setRenderer(value: Int) {
        viewModelScope.launch {
            if (!EmulatorBridge.setRenderer(value)) return@launch
            preferences.setRenderer(value)
        }
    }

    fun loadAppReleaseHistory(force: Boolean) {
        if (_uiState.value.appUpdate.historyLoading) return
        viewModelScope.launch(Dispatchers.IO) {
            _uiState.update { currentUiState -> currentUiState.copy(
                appUpdate = currentUiState.appUpdate.copy(
                    historyLoading = true,
                    historyErrorMessage = null
                )
            ) }
            runCatching {
                appUpdateRepository.loadReleaseHistory(force)
            }.onSuccess { releases ->
                _uiState.update { currentUiState -> currentUiState.copy(
                    appUpdate = currentUiState.appUpdate.copy(
                        releaseHistory = releases,
                        historyLoading = false,
                        historyErrorMessage = null
                    )
                ) }
            }.onFailure { error ->
                val errorMsg = if (error is com.sbro.emucorer.core.RateLimitException) {
                    val minutes = ((error.resetTimestampMs - System.currentTimeMillis()) / 60000).coerceAtLeast(1)
                    getApplication<Application>().getString(com.sbro.emucorer.R.string.settings_updates_rate_limit_error, minutes)
                } else {
                    error.message ?: "Could not load release history"
                }

                _uiState.update { currentUiState -> currentUiState.copy(
                    appUpdate = currentUiState.appUpdate.copy(
                        historyLoading = false,
                        historyErrorMessage = errorMsg
                    )
                ) }
            }
        }
    }
    fun setUpscaleMultiplier(value: Float) {
        viewModelScope.launch {
            val normalizedValue = normalizeUpscale(value)
            preferences.setUpscaleMultiplier(normalizedValue)
            EmulatorBridge.setUpscaleMultiplier(normalizedValue)
        }
    }

    fun setAspectRatio(value: Int) {
        viewModelScope.launch {
            preferences.setAspectRatio(value)
            EmulatorBridge.setAspectRatio(value)
        }
    }

    fun setDisplayCrop(value: DisplayCrop) {
        viewModelScope.launch {
            val crop = value.sanitized()
            preferences.setDisplayCrop(crop)
            EmulatorBridge.setDisplayCrop(crop)
        }
    }

    fun setPadVibration(enabled: Boolean) {
        viewModelScope.launch {
            preferences.setPadVibration(enabled)
            EmulatorBridge.setPadVibration(enabled)
        }
    }

    fun setPadVibrationStrength(value: Int) {
        viewModelScope.launch {
            preferences.setPadVibrationStrength(value)
        }
    }

    fun setPadVibrationFallback(enabled: Boolean) {
        viewModelScope.launch {
            preferences.setPadVibrationFallback(enabled)
        }
    }

    fun testPadVibration(
        strengthPercent: Int = _uiState.value.padVibrationStrength,
        durationMs: Long = 260L
    ) {
        GamepadManager.ensureInitialized(getApplication())
        GamepadManager.testPadVibration(
            padIndex = 0,
            strengthPercent = strengthPercent,
            durationMs = durationMs
        )
    }

    fun setGamepadBinding(padIndex: Int, actionId: String, keyCode: Int) {
        viewModelScope.launch {
            preferences.setGamepadBinding(padIndex, actionId, keyCode)
        }
    }

    fun clearGamepadBinding(padIndex: Int, actionId: String) {
        viewModelScope.launch {
            preferences.clearGamepadBinding(padIndex, actionId)
        }
    }

    fun resetGamepadBindingsForPad(padIndex: Int) {
        viewModelScope.launch {
            preferences.resetGamepadBindingsForPad(padIndex)
        }
    }

    fun setGamepadDeviceAssignment(padIndex: Int, deviceKey: String?) {
        viewModelScope.launch { preferences.setGamepadDeviceAssignment(padIndex, deviceKey) }
    }

    fun setGamepadDeviceIgnored(deviceKey: String, ignored: Boolean) {
        viewModelScope.launch { preferences.setGamepadDeviceIgnored(deviceKey, ignored) }
    }

    fun resetGamepadDeviceAssignments() {
        viewModelScope.launch { preferences.resetGamepadDeviceAssignments() }
    }

    fun resetAllSettings() {
        viewModelScope.launch {
            preferences.resetAllSettings()
        }
    }

    fun setShowFps(enabled: Boolean) { viewModelScope.launch { preferences.setShowFps(enabled) } }

    fun setShowPatchMessages(enabled: Boolean) {
        viewModelScope.launch {
            preferences.setShowPatchMessages(enabled)
        }
    }

    fun setAudioVolume(value: Int) {
        viewModelScope.launch {
            val normalized = AudioDefaults.coerceVolume(value)
            preferences.setAudioVolume(normalized)
            EmulatorBridge.setSetting("Audio/Output", "Volume", normalized.toString())
        }
    }

    fun setAudioMuted(muted: Boolean) {
        viewModelScope.launch {
            preferences.setAudioMuted(muted)
            EmulatorBridge.setSetting("Audio/Output", "Mute", muted.toString())
        }
    }

    fun setAudioOutputLatencyMs(value: Int) {
        viewModelScope.launch {
            val normalized = AudioDefaults.coerceOutputLatencyMs(value)
            preferences.setAudioOutputLatencyMs(normalized)
            EmulatorBridge.setSetting("Audio/Output", "AudioOutputLatencyMs", normalized.toString())
        }
    }

    fun setAudioMinimalOutputLatency(enabled: Boolean) {
        viewModelScope.launch {
            preferences.setAudioMinimalOutputLatency(enabled)
            EmulatorBridge.setSetting("Audio/Output", "MinimalOutputLatency", enabled.toString())
        }
    }

    fun setFpsOverlayMode(mode: Int) { viewModelScope.launch { preferences.setFpsOverlayMode(mode) } }
    fun setFpsOverlayCorner(corner: Int) { viewModelScope.launch { preferences.setFpsOverlayCorner(corner) } }
    fun setFpsOverlayScale(scale: Int) { viewModelScope.launch { preferences.setFpsOverlayScale(scale) } }
    fun setFpsOverlayMetrics(metrics: Int) { viewModelScope.launch { preferences.setFpsOverlayMetrics(metrics) } }
    fun setConfirmSaveLoadActions(enabled: Boolean) { viewModelScope.launch { preferences.setConfirmSaveLoadActions(enabled) } }

    fun setMemoryCardNotifications(enabled: Boolean) {
        viewModelScope.launch { preferences.setMemoryCardNotifications(enabled) }
    }
    fun setFloatingQuickActionsEnabled(enabled: Boolean) {
        viewModelScope.launch { preferences.setFloatingQuickActionsEnabled(enabled) }
    }

    fun setOrientationLock(value: Int) {
        viewModelScope.launch { preferences.setOrientationLock(value) }
    }
    fun setHomeSwipes(swipes: HomeSwipes) {
        viewModelScope.launch { preferences.setHomeSwipes(swipes) }
    }

    fun setEmulationAllowsBothOrientations(enabled: Boolean) {
        viewModelScope.launch { preferences.setEmulationAllowsBothOrientations(enabled) }
    }
    fun setBackButtonExitsGame(enabled: Boolean) { viewModelScope.launch { preferences.setBackButtonExitsGame(enabled) } }
    fun setKeepScreenOn(enabled: Boolean) { viewModelScope.launch { preferences.setKeepScreenOn(enabled) } }

    fun setRespectDisplayCutout(enabled: Boolean) {
        viewModelScope.launch { preferences.setRespectDisplayCutout(enabled) }
    }
    fun setTvInterfaceMode(mode: TvInterfaceMode) {
        viewModelScope.launch { preferences.setTvInterfaceMode(mode) }
    }
    fun setRacingMode(enabled: Boolean) { viewModelScope.launch { preferences.setRacingMode(enabled) } }
    fun setStickyButtons(buttons: Set<String>) {
        viewModelScope.launch { preferences.setStickyButtons(buttons) }
    }
    fun setTouchHaptics(enabled: Boolean) { viewModelScope.launch { preferences.setTouchHaptics(enabled) } }
    fun setTouchscreenRightStick(enabled: Boolean) { viewModelScope.launch { preferences.setTouchscreenRightStick(enabled) } }
    fun setTouchscreenRightStickSensitivity(value: Int) {
        viewModelScope.launch { preferences.setTouchscreenRightStickSensitivity(value) }
    }
    fun setTouchscreenLeftStick(enabled: Boolean) { viewModelScope.launch { preferences.setTouchscreenLeftStick(enabled) } }
    fun setTouchscreenLeftStickSensitivity(value: Int) {
        viewModelScope.launch { preferences.setTouchscreenLeftStickSensitivity(value) }
    }
    fun setTouchHapticsPreset(value: Int) { viewModelScope.launch { preferences.setTouchHapticsPreset(value) } }
    fun setTouchHapticsStrength(value: Int) { viewModelScope.launch { preferences.setTouchHapticsStrength(value) } }
    fun setGyroMode(value: Int) { viewModelScope.launch { preferences.setGyroMode(value) } }
    fun setGyroSensitivity(value: Int) { viewModelScope.launch { preferences.setGyroSensitivity(value) } }
    fun setGyroSmoothing(value: Int) { viewModelScope.launch { preferences.setGyroSmoothing(value) } }
    fun setGyroInvertX(value: Boolean) { viewModelScope.launch { preferences.setGyroInvertX(value) } }
    fun setGyroInvertY(value: Boolean) { viewModelScope.launch { preferences.setGyroInvertY(value) } }
    fun testTouchHaptics(
        strengthPercent: Int = _uiState.value.touchHapticsStrength,
        preset: Int = _uiState.value.touchHapticsPreset
    ) {
        viewModelScope.launch {
            AndroidTouchHaptics.playButton(
                context = getApplication(),
                strengthPercent = strengthPercent,
                preset = preset,
                phase = AndroidTouchHaptics.ButtonPhase.PRESS
            )
            delay(85.milliseconds)
            AndroidTouchHaptics.playButton(
                context = getApplication(),
                strengthPercent = strengthPercent,
                preset = preset,
                phase = AndroidTouchHaptics.ButtonPhase.RELEASE
            )
        }
    }
    fun setShowRecentGames(enabled: Boolean) { viewModelScope.launch { preferences.setShowRecentGames(enabled) } }
    fun setShowHomeSearch(enabled: Boolean) { viewModelScope.launch { preferences.setShowHomeSearch(enabled) } }
    fun setPreferEnglishGameTitles(enabled: Boolean) {
        viewModelScope.launch {
            preferences.setPreferEnglishGameTitles(enabled)
        }
    }

    fun setEnableFastBoot(enabled: Boolean) {
        viewModelScope.launch {
            preferences.setEnableFastBoot(enabled)
            EmulatorBridge.setSetting("EmuCore", "EnableFastBoot", enabled.toString())
        }
    }

    fun setFrameSkip(value: Int) {
        viewModelScope.launch {
            preferences.setFrameSkip(value)
            EmulatorBridge.setFrameSkip(value)
        }
    }

    fun setFrameLimitEnabled(enabled: Boolean) {
        viewModelScope.launch {
            preferences.setFrameLimitEnabled(enabled)
            EmulatorBridge.setFrameLimitEnabled(enabled)
        }
    }

    fun setTargetFps(value: Int) {
        viewModelScope.launch {
            preferences.setTargetFps(if (value <= 0) 0 else value)
            EmulatorBridge.setTargetFps(value)
        }
    }

    fun setEnableWidescreenPatches(enabled: Boolean) {
        viewModelScope.launch {
            preferences.setEnableWidescreenPatches(enabled)
            EmulatorBridge.setSetting("EmuCore", "EnableWideScreenPatches", enabled.toString())
            NativeApp.reloadPatches()
        }
    }

    fun setEnableIcacheEmulation(enabled: Boolean) {
        viewModelScope.launch {
            preferences.setEnableIcacheEmulation(enabled)
        }
    }

    fun setEnableCddaAudio(enabled: Boolean) {
        viewModelScope.launch {
            preferences.setEnableCddaAudio(enabled)
        }
    }

    fun setMultitapMode(value: Int) {
        viewModelScope.launch {
            preferences.setMultitapMode(value)
        }
    }

    // Overlay
    fun setOverlayScale(value: Int) { viewModelScope.launch { preferences.setOverlayScale(value) } }
    fun setOverlayOpacity(value: Int) { viewModelScope.launch { preferences.setOverlayOpacity(value) } }
    fun setLeftStickSensitivity(value: Int) { viewModelScope.launch { preferences.setLeftStickSensitivity(value) } }
    fun setRightStickSensitivity(value: Int) { viewModelScope.launch { preferences.setRightStickSensitivity(value) } }
    fun setInvertLeftStick(enabled: Boolean) { viewModelScope.launch { preferences.setInvertLeftStick(enabled) } }
    fun setInvertRightStick(enabled: Boolean) { viewModelScope.launch { preferences.setInvertRightStick(enabled) } }
    fun setInvertLeftStickHorizontal(enabled: Boolean) { viewModelScope.launch { preferences.setInvertLeftStickHorizontal(enabled) } }
    fun setInvertRightStickHorizontal(enabled: Boolean) { viewModelScope.launch { preferences.setInvertRightStickHorizontal(enabled) } }

    // Gamepad
    fun setEnableAutoGamepad(enabled: Boolean) { viewModelScope.launch { preferences.setEnableAutoGamepad(enabled) } }
    fun setPreferExternalGamepadPlayerOne(enabled: Boolean) { viewModelScope.launch { preferences.setPreferExternalGamepadPlayerOne(enabled) } }
    fun setHideOverlayOnGamepad(enabled: Boolean) { viewModelScope.launch { preferences.setHideOverlayOnGamepad(enabled) } }
    fun setGamepadStickDeadzone(value: Int) { viewModelScope.launch { preferences.setGamepadStickDeadzone(value) } }
    fun setGamepadLeftStickSensitivity(value: Int) { viewModelScope.launch { preferences.setGamepadLeftStickSensitivity(value) } }
    fun setGamepadRightStickSensitivity(value: Int) { viewModelScope.launch { preferences.setGamepadRightStickSensitivity(value) } }
    fun setGamepadLeftStickNegativeDeadzone(value: Int) { viewModelScope.launch { preferences.setGamepadLeftStickNegativeDeadzone(value) } }
    fun setGamepadRightStickNegativeDeadzone(value: Int) { viewModelScope.launch { preferences.setGamepadRightStickNegativeDeadzone(value) } }
    fun setGamepadLeftStickAntiDeadzone(value: Int) { viewModelScope.launch { preferences.setGamepadLeftStickAntiDeadzone(value) } }
    fun setGamepadRightStickAntiDeadzone(value: Int) { viewModelScope.launch { preferences.setGamepadRightStickAntiDeadzone(value) } }
    fun setGamepadLeftStickCurve(value: Int) { viewModelScope.launch { preferences.setGamepadLeftStickCurve(value) } }
    fun setGamepadRightStickCurve(value: Int) { viewModelScope.launch { preferences.setGamepadRightStickCurve(value) } }
    fun setGamepadRightStickUpToR2(enabled: Boolean) { viewModelScope.launch { preferences.setGamepadRightStickUpToR2(enabled) } }
    fun setGamepadRightStickDownToL2(enabled: Boolean) { viewModelScope.launch { preferences.setGamepadRightStickDownToL2(enabled) } }
    fun setGamepadButtonHaptics(enabled: Boolean) { viewModelScope.launch { preferences.setGamepadButtonHaptics(enabled) } }
    fun setBiosPath(uri: Uri) {
        val application = getApplication<Application>()
        viewModelScope.launch(Dispatchers.IO) {
            val previousPath = preferences.biosPath.first()
            StorageAccess.takePersistableReadPermission(application, uri)
            preferences.setBiosPath(uri.toString())
            if (previousPath != uri.toString()) {
                StorageAccess.releasePersistedPermission(application, previousPath)
            }
            EmulatorBridge.applyRuntimeConfig(
                biosPath = uri.toString(),
                emulatorDataPath = _uiState.value.emulatorDataPath,
                memoryCardSlot1 = preferences.memoryCardSlot1.first(),
                memoryCardSlot2 = preferences.memoryCardSlot2.first(),
                renderer = _uiState.value.renderer,
                upscaleMultiplier = _uiState.value.upscaleMultiplier,
                aspectRatio = _uiState.value.aspectRatio,
                displayCrop = _uiState.value.displayCrop,
                audioVolume = _uiState.value.audioVolume,
                audioMuted = _uiState.value.audioMuted,
                audioOutputLatencyMs = _uiState.value.audioOutputLatencyMs,
                audioMinimalOutputLatency = _uiState.value.audioMinimalOutputLatency,
                enableFastBoot = _uiState.value.enableFastBoot,
                frameLimitEnabled = _uiState.value.frameLimitEnabled,
                targetFps = _uiState.value.targetFps,
                textureFiltering = _uiState.value.textureFiltering,
                shaderChainEnabled = _uiState.value.shaderChainEnabled,
                shaderChainPreset = _uiState.value.shaderChainPreset,
                widescreenPatches = _uiState.value.enableWidescreenPatches,
                enableIcacheEmulation = _uiState.value.enableIcacheEmulation,
                enableCddaAudio = _uiState.value.enableCddaAudio,
                multitapMode = _uiState.value.multitapMode
            )
        }
    }

    fun setGamePath(uri: Uri) {
        val application = getApplication<Application>()
        viewModelScope.launch(Dispatchers.IO) {
            StorageAccess.takePersistableReadPermission(application, uri)
            val rawPath = uri.toString()
            preferences.addGamePath(rawPath)
        }
    }

    fun removeGamePath(path: String) {
        viewModelScope.launch(Dispatchers.IO) {
            preferences.removeGamePath(path)
            StorageAccess.releasePersistedPermission(getApplication(), path)
        }
    }

    fun setEmulatorDataLocation(location: EmulatorDataLocation) {
        val application = getApplication<Application>()
        viewModelScope.launch(Dispatchers.IO) {
            val preparedRoot = EmulatorStorage.prepareStandardDataRoot(application, location)
            if (preparedRoot == null) {
                withContext(Dispatchers.Main) {
                    android.widget.Toast.makeText(
                        application,
                        com.sbro.emucorer.R.string.emulator_data_location_error,
                        android.widget.Toast.LENGTH_LONG
                    ).show()
                }
                refreshEmulatorDataLocations()
                return@launch
            }
            preferences.setEmulatorDataPath(preparedRoot.preferencePath)
            NativeApp.reloadDataRoot(preparedRoot.preferencePath ?: "")
        }
    }

    fun refreshEmulatorDataLocations() {
        viewModelScope.launch(Dispatchers.IO) {
            val sdCardDataPath = EmulatorStorage.sdCardRoot(getApplication())?.absolutePath
            withContext(Dispatchers.Main) {
                _uiState.update { currentUiState -> currentUiState.copy(sdCardDataPath = sdCardDataPath) }
            }
        }
    }

    fun setCoverDownloadBaseUrl(url: String?) {
        viewModelScope.launch {
            preferences.setCoverDownloadBaseUrl(url)
            withContext(Dispatchers.IO) { CoverArtRepository(getApplication()).clearCache() }
            clearCoverImageMemoryCache()
        }
    }

    fun setCoverArtStyle(style: Int) {
        viewModelScope.launch {
            preferences.setCoverArtStyle(style)
            withContext(Dispatchers.IO) { CoverArtRepository(getApplication()).clearCache() }
            clearCoverImageMemoryCache()
        }
    }

    fun clearCoverCache(onComplete: (CoverCacheClearResult) -> Unit) {
        viewModelScope.launch(Dispatchers.IO) {
            val result = CoverArtRepository(getApplication()).clearAllTemporaryImageCaches()
            clearCoverImageMemoryCache()
            preferences.notifyCoverCacheCleared()
            withContext(Dispatchers.Main) {
                onComplete(result)
            }
        }
    }

    fun resetCustomCovers(onComplete: (Boolean) -> Unit) {
        viewModelScope.launch(Dispatchers.IO) {
            val result = CustomGameCoverRepository(getApplication()).resetAllCustomCovers()
            clearCoverImageMemoryCache()
            preferences.notifyCustomCoversReset()
            withContext(Dispatchers.Main) { onComplete(result) }
        }
    }

    private companion object {
        const val CORE_NAME = "ECR"
        const val CORE_VERSION = "1.1.2"
    }
}
