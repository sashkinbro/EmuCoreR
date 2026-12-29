// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import android.app.Application
import android.content.Intent
import android.net.Uri
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.util.Log
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.sbro.emucorer.EmuCoreRApp
import com.sbro.emucorer.core.AndroidGamePerformance
import com.sbro.emucorer.core.AndroidGamePhase
import com.sbro.emucorer.core.AppAnalytics
import com.sbro.emucorer.core.BiosValidator
import com.sbro.emucorer.core.CrashLogger
import com.sbro.emucorer.core.CoreRuntime
import com.sbro.emucorer.core.DocumentPathResolver
import com.sbro.emucorer.core.EmulatorBridge
import com.sbro.emucorer.core.EmulatorStorage
import com.sbro.emucorer.core.GamepadManager
import com.sbro.emucorer.core.GpuHardwareProfiles
import com.sbro.emucorer.core.KeyboardMouseManager
import com.sbro.emucorer.core.MobileSocNameMapper
import com.sbro.emucorer.core.NativeApp
import com.sbro.emucorer.core.SetupValidator
import com.sbro.emucorer.core.resolveAndroidGamePhase
import com.sbro.emucorer.data.ActivePatchNotice
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.AppPreferences.Companion.FPS_OVERLAY_MODE_SIMPLE
import com.sbro.emucorer.data.InputRemapRepository
import com.sbro.emucorer.data.KeyboardMouseSettings
import com.sbro.emucorer.data.MemoryCardRepository
import com.sbro.emucorer.data.PerGameSettingsRepository
import com.sbro.emucorer.data.RetroAchievementsRepository
import com.sbro.emucorer.data.validatePerGameMemoryCardName
import com.sbro.emucorer.discord.DiscordIntegration
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharingStarted
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.combine
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.flow.drop
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.flow.map
import kotlinx.coroutines.flow.stateIn
import kotlinx.coroutines.flow.getAndUpdate
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import java.io.File
import kotlin.time.Duration.Companion.milliseconds
import com.sbro.emucorer.core.MotionKind
import com.sbro.emucorer.core.motionDelay

/**
 * A game session: its start and end, pause and menu, saved states. The settings, the cheats, the
 * shaders, the saved slots and the time played have classes of their own.
 */
class EmulationViewModel(application: Application) : AndroidViewModel(application) {
    private val preferences = AppPreferences(application)
    private val profiles = PerGameSettingsRepository(application)
    private val androidGamePerformance = AndroidGamePerformance(application)

    private val _uiState = MutableStateFlow(EmulationUiState())
    // A fatal error of the core wins over whatever a start or a save still running would show.
    val uiState: StateFlow<EmulationUiState> = combine(_uiState, EmulatorBridge.runtimeFailure) { state, failure ->
        state.withRuntimeFailure(failure)
    }.stateIn(
        viewModelScope,
        SharingStarted.Eagerly,
        _uiState.value.withRuntimeFailure(EmulatorBridge.runtimeFailure.value)
    )

    private val _performance = MutableStateFlow(PerformanceReadout())
    internal val performance: StateFlow<PerformanceReadout> = _performance.asStateFlow()
    val performanceHeader: String by lazy { buildPerformanceOverlayHeader(application) }

    private val _activePatchNotice = MutableStateFlow<ActivePatchNotice?>(null)
    val activePatchNotice: StateFlow<ActivePatchNotice?> = _activePatchNotice.asStateFlow()

    @Volatile
    private var game = PlayedGame()

    private val keeper = SessionSettingsKeeper(
        context = application,
        preferences = preferences,
        profiles = profiles,
        state = _uiState,
        game = { game },
        writer = (application as EmuCoreRApp).applicationScope
    )
    val keyboardMouseOverride: StateFlow<KeyboardMouseSettings?> = keeper.keyboardMouse
    internal val settings = EmulationSettings(
        scope = viewModelScope,
        state = _uiState,
        keeper = keeper,
        game = { game },
        syncCheats = {
            withContext(Dispatchers.IO) { cheats.sync() }
            if (hardcore) sayHardcoreLimits()
        },
        onSessionReplaced = { RetroAchievementsRepository.get(application).onSessionReplaced() }
    )
    internal val cheats: EmulationCheats = EmulationCheats(
        context = application,
        scope = viewModelScope,
        game = { game },
        settings = { _uiState.value },
        enableCheats = settings::enableCheats,
        allowed = { !hardcore }
    )
    internal val shaders = EmulationShaders(
        context = application,
        preferences = preferences,
        scope = viewModelScope,
        hasGame = { game.key != null },
        profile = { game.key?.let(profiles::get) },
        saveToProfile = keeper::saveShaders
    )
    private val saves = EmulationSaveSlots(application, preferences, viewModelScope) { game }
    internal val saveSlots: StateFlow<SaveSlots> = saves.state
    private val playTime = EmulationPlayTime(application, viewModelScope) { game }
    val activePlayTimeMs: StateFlow<Long> = playTime.activeMs

    /**
     * The game counts for hardcore achievements, so there are no saved states, cheats or slow speeds.
     * From the start on it is what the player chose, and then what the server says about the game.
     */
    @Volatile
    private var hardcore = false

    /** One start, end, save or load of the core at a time. */
    private val lifecycleMutex = Mutex()
    @Volatile
    private var isShuttingDown = false
    @Volatile
    private var cancelPendingStart = false
    @Volatile
    private var hostVisible = true
    @Volatile
    private var pausedForBackground = false
    @Volatile
    private var autoSaving = false
    private var lastAutoSaveMs = 0L
    private var resumeJob: Job? = null
    private var toastJob: Job? = null
    @Volatile
    private var menuExitMs = 0
    private val companionNeedsPerformance = MutableStateFlow(false)

    init {
        viewModelScope.launch {
            preferences.migrateOverlayLayoutIfNeeded()
            keeper.followPreferences()
        }
        follow(preferences.gameMenuMotion.map { it.exit.durationMs }) { menuExitMs = it }
        follow(uiState.map { resolveAndroidGamePhase(it.isStarting, it.isRunning, it.isPaused, it.showMenu) }) {
            androidGamePerformance.update(it)
        }
        // The second display reads only the frame rate and the speed, so it never asks for the
        // detailed numbers, which cost more.
        follow(combine(_uiState, companionNeedsPerformance) { state, companion ->
            (state.showFps || companion) to (state.showFps && state.fpsOverlayMode != FPS_OVERLAY_MODE_SIMPLE)
        }) { (visible, detailed) -> NativeApp.setPerformanceMetricsEnabled(visible = visible, detailed = detailed) }
        // The last numbers must not stay behind the message about the failure.
        follow(EmulatorBridge.runtimeFailure) { if (it != null) _performance.value = PerformanceReadout(fps = "0") }
        follow(_uiState.map(EmulationUiState::gamepadFeel)) { it.apply() }
        follow(_uiState.map(EmulationUiState::gamepadTuning)) { tuning ->
            if (tuning != null) tuning.apply() else GamepadManager.clearPerGameOverrides()
        }
        follow(preferences.patchDatabaseRevision.distinctUntilChanged().drop(1)) {
            if (_uiState.value.isRunning) withContext(Dispatchers.IO) { cheats.sync() }
        }
        viewModelScope.launch {
            while (isActive) {
                delay(1_000.milliseconds)
                readPerformance()
                countPlayTime()
                followHardcore()
            }
        }
    }

    private fun <T> follow(flow: Flow<T>, action: suspend (T) -> Unit) {
        viewModelScope.launch { flow.distinctUntilChanged().collect { action(it) } }
    }

    // region Every second

    internal fun setCompanionPerformanceRequested(requested: Boolean) {
        companionNeedsPerformance.value = requested
    }

    private val cpuName = MobileSocNameMapper.currentDeviceName()
    private val gpuName = GpuHardwareProfiles.gpuDisplayName()

    private suspend fun readPerformance() {
        val state = _uiState.value
        if (!state.isRunning || state.isPaused || isShuttingDown || EmulatorBridge.runtimeFailure.value != null) return
        if (!state.showFps && !companionNeedsPerformance.value) return
        val readout = withContext(Dispatchers.IO) {
            NativeApp.getPerformanceMetricsSnapshot()?.let { parsePerformanceSnapshot(it, cpuName, gpuName) }
        }
        if (readout != null) _performance.value = readout
    }

    private suspend fun followHardcore() {
        if (!sessionGoesOn() || _uiState.value.isStarting) return
        val state = NativeApp.achievementsHardcoreState()
        if (state < 0 || (state != 0) == hardcore) return
        applyHardcore(state != 0)
        withContext(Dispatchers.IO) { cheats.sync() }
        if (hardcore) sayHardcoreLimits()
    }

    private fun applyHardcore(on: Boolean) {
        hardcore = on
        CoreRuntime.slowSpeedsAllowed = !on
    }

    private fun sayHardcoreLimits() {
        val state = _uiState.value
        if (state.enableCheats || state.targetFps in 1 until 50) showToast("hardcore_limits")
    }

    private fun countPlayTime() {
        val state = _uiState.value
        val playing = state.isRunning && !state.isStarting && !state.isPaused && !state.showMenu &&
            !isShuttingDown && EmulatorBridge.runtimeFailure.value == null
        if (!playing) return
        val played = playTime.tick()
        if (!state.autoSaveEnabled) {
            // The interval starts when automatic saves are turned on.
            lastAutoSaveMs = played
            return
        }
        val interval = state.autoSaveIntervalMinutes.coerceIn(1, 999) * 60_000L
        if (state.isActionInProgress || autoSaving || played - lastAutoSaveMs < interval) return
        lastAutoSaveMs = played
        viewModelScope.launch(Dispatchers.IO) { saveAutomatically { it.isRunning && !it.isPaused && !it.showMenu } }
    }

    // endregion

    // region Start

    private class Launch(
        val path: String?,
        val slot: Int?,
        val bios: Boolean,
        val smokeProbe: Boolean,
        val autotest: Boolean,
        val renderer: Int?
    ) {
        val analyticsType: String = when {
            smokeProbe -> "smoke_test"
            autotest -> "autotest"
            bios -> "bios"
            else -> "game"
        }
        val isGame: Boolean get() = !bios && !autotest
    }

    fun startEmulation(
        path: String?,
        slotToLoad: Int? = null,
        bootToBios: Boolean = false,
        bootSmokeProbe: Boolean = false,
        autotestMode: Boolean = false,
        rendererOverride: Int? = null
    ) {
        Log.i(TAG, "startEmulation requested path=$path bootBios=$bootToBios bootSmoke=$bootSmokeProbe autotest=$autotestMode")
        if (_uiState.value.isStarting) {
            Log.w(TAG, "startEmulation skipped because another start is in progress")
            return
        }
        val launch = Launch(
            path = path?.takeIf(String::isNotBlank),
            slot = slotToLoad?.coerceIn(AUTO_SAVE_SLOT, LAST_SAVE_SLOT)?.takeIf { !bootToBios && !bootSmokeProbe },
            bios = bootToBios,
            smokeProbe = bootSmokeProbe,
            autotest = autotestMode,
            renderer = rendererOverride
        )
        cancelPendingStart = false
        pausedForBackground = false
        // Time of the game before this one is stored under its own name.
        if (playTime.hasUnstored) runBlocking(Dispatchers.IO) { playTime.store() }
        playTime.reset()
        lastAutoSaveMs = 0L
        saves.clear()
        beginGame(launch)
        viewModelScope.launch(Dispatchers.IO) { start(launch) }
    }

    private fun beginGame(launch: Launch) {
        game = PlayedGame(path = launch.path.takeIf { !launch.bios })
        keeper.begin(if (launch.isGame) game.key?.let(profiles::get) else null)
    }

    /** A game is running or on its way, also for a screen that comes back after the activity was recreated. */
    val hasGame: Boolean get() = _uiState.value.let { it.isRunning || it.isStarting }

    private suspend fun start(launch: Launch) {
        showStatus("status_preparing")
        if (_uiState.value.isRunning || EmulatorBridge.hasValidVm()) {
            performShutdown()
            delay(300.milliseconds)
            beginGame(launch)
            showStatus("status_preparing")
        }
        val launchPath = lifecycleMutex.withLock {
            if (isShuttingDown || cancelPendingStart) null else prepare(launch)
        } ?: return
        if (cancelPendingStart) {
            _uiState.update { it.copy(isRunning = false, isStarting = false, statusMessage = null) }
            return
        }

        val started = try {
            EmulatorBridge.startEmulation(launchPath, saveStateIdentityPath = game.path, allowBiosBoot = launch.bios)
        } catch (error: CancellationException) {
            throw error
        } catch (error: Exception) {
            Log.e(TAG, "EmulatorBridge.startEmulation failed", error)
            false
        }
        Log.i(TAG, "EmulatorBridge.startEmulation returned $started path=$launchPath")
        EmulationCrashContext.update(_uiState.value, game, if (started) "running" else "launch_failed", launch.path)
        if (!started) {
            AppAnalytics.logEmulationStartFailed(launch.analyticsType, "native_start")
            // The menu may be open, or the app in the background: it failed all the same.
            if (!cancelPendingStart && !isShuttingDown) {
                pausedForBackground = false
                _uiState.update { it.copy(isRunning = false, isPaused = false, showMenu = false, statusMessage = null) }
                showToast("launch_failed")
            }
            return
        }
        if (cancelPendingStart) {
            // The player left while the core was starting, and the end may have found nothing to end yet.
            performShutdown()
            return
        }
        AppAnalytics.logEmulationStarted(
            launchType = launch.analyticsType,
            renderer = _uiState.value.renderer,
            upscaleMultiplier = _uiState.value.upscale,
            saveStateLoad = launch.slot != null
        )
        val achievements = RetroAchievementsRepository.get(getApplication())
        applyHardcore(launch.isGame && achievements.hardcoreWanted())
        achievements.onGameStarted(launchPath)
        cheats.sync()
        // A DualShock stays digital until the game asks for more, and only it can vibrate.
        EmulatorBridge.setPadAnalogMode(0, true)
        EmulatorBridge.setPadAnalogMode(1, true)
        if (launch.isGame && !launch.smokeProbe) viewModelScope.launch { showPatchNotice() }
        // The menu was opened or the app was left while the core was not there yet to be paused.
        if (_uiState.value.isPaused) EmulatorBridge.pause()
        if (!hostVisible) lifecycleMutex.withLock { if (!hostVisible) pauseInBackground() }
        loadAfterStart(launch.slot)
    }

    /** Everything before the core starts. Returns what it has to open, or null if that can't be done. */
    private suspend fun prepare(launch: Launch): String? {
        _uiState.update { it.copy(isStarting = true, statusMessage = "status_checking_bios") }
        if (!withContext(Dispatchers.IO) { EmulatorStorage.isAvailable(preferences.getEmulatorDataPathSync()) }) {
            return failStart(launch, "storage_missing", "storage_missing")
        }
        val config = loadLaunchConfig(ownProfile = launch.isGame)
        val renderer = launch.renderer ?: config.renderer
        Log.i(TAG, "Launch config loaded bios=${config.biosPath} renderer=$renderer override=${launch.renderer != null}")
        if (!launch.autotest && !hasUsableBios(config.biosPath)) return failStart(launch, "bios_missing", "bios_missing")

        showStatus("status_applying_config")
        delay(200.milliseconds)
        EmulatorBridge.dropSessionCoreOptions()
        applyLaunchConfig(config, renderer)
        shaders.refreshSelection()
        showStatus("status_loading_game")
        delay(200.milliseconds)

        val launchPath = resolveLaunchPath(launch)
        if (launchPath == null || (!launch.bios && launchPath.isBlank())) {
            return failStart(launch, "path_unavailable", "launch_path_error")
        }
        Log.i(TAG, "Prepared launch path=$launchPath originalPath=${launch.path} bootBios=${launch.bios}")
        // Button remaps follow the game: its own profile, or the global one.
        runCatching { InputRemapRepository(getApplication()).activateGame(game.key.takeIf { launch.isGame }) }
            .onFailure { Log.w(TAG, "Could not load the button remaps", it) }

        identifyGame(launch, launchPath, config.enableCheats)
        keeper.load(ownProfile = launch.isGame)
        // Before the core starts: it reads the region, the size of the memory and others only then.
        EmulatorBridge.applyCoreOptions(_uiState.value.perGameCoreOptions)
        _uiState.update { it.copy(isRunning = true, isStarting = false, statusMessage = "status_starting_core") }
        EmulationCrashContext.update(_uiState.value, game, "starting", launch.path)
        saves.refresh(_uiState.value.currentSlot)
        if (launch.isGame && !launch.smokeProbe && launch.path != null) {
            preferences.markGameLaunched(
                path = launch.path,
                title = game.title.ifBlank {
                    DocumentPathResolver.getDisplayName(getApplication(), launch.path).substringBeforeLast('.')
                },
                serial = game.serialOrNull
            )
        }
        return launchPath
    }

    private fun failStart(launch: Launch, reason: String, toast: String): String? {
        AppAnalytics.logEmulationStartFailed(launch.analyticsType, reason)
        _uiState.update { it.copy(isStarting = false, statusMessage = null) }
        showToast(toast)
        return null
    }

    private fun hasUsableBios(biosPath: String?): Boolean {
        val directory = DocumentPathResolver.prepareBiosDirectory(getApplication(), biosPath)
            ?: biosPath?.let(DocumentPathResolver::resolveDirectoryPath)
        return !directory.isNullOrBlank() && File(directory).exists() &&
            BiosValidator.hasUsableBiosFiles(getApplication(), biosPath)
    }

    private fun resolveLaunchPath(launch: Launch): String? {
        if (launch.bios) return ""
        val path = launch.path ?: return null
        return try {
            val isElf = path.startsWith("content://") &&
                DocumentPathResolver.getDisplayName(getApplication(), path).substringAfterLast('.', "").equals("elf", ignoreCase = true)
            if (isElf) DocumentPathResolver.prepareElfLaunchPath(getApplication(), path)
            else DocumentPathResolver.prepareGameLaunchPath(getApplication(), path)
        } catch (error: Exception) {
            // Document providers fail in many ways; that must not take the app down.
            Log.e(TAG, "Unable to prepare the launch path for $path", error)
            CrashLogger.logError(TAG, "Unable to prepare the launch path", error)
            null
        }
    }

    private suspend fun identifyGame(launch: Launch, launchPath: String, cheatsEnabled: Boolean) {
        when {
            launch.bios -> game = PlayedGame(title = BIOS_TITLE, source = "bios_only")
            launch.autotest -> game = PlayedGame(
                path = launch.path,
                title = File(launch.path.orEmpty()).nameWithoutExtension.ifBlank { "Autotest ELF" },
                source = "autotest_elf"
            )
            else -> {
                val path = launch.path.orEmpty()
                val metadata = EmulatorBridge.getGameMetadata(path)
                game = describeGame(getApplication(), path, metadata, isFile = launchPath.startsWith("/"))
                if (!launch.smokeProbe) playTime.track(fallbackPath = path)
                cheats.load(metadata, cheatsEnabled)
                keeper.rememberName(game)
                if (!launch.smokeProbe) DiscordIntegration.setPlaying(title = game.title, serial = game.serialOrNull)
            }
        }
        if (!launch.isGame) cheats.clear()
        val played = game
        _uiState.update {
            it.copy(currentGameTitle = played.title, currentGameSubtitle = played.subtitle, currentGameCoverPath = played.coverPath)
        }
    }

    private suspend fun loadLaunchConfig(ownProfile: Boolean): EmulationLaunchConfig {
        keeper.awaitSaved()
        val cards = MemoryCardRepository(getApplication(), preferences)
        val assigned = cards.ensureDefaultCardsAssigned()
        val config = preferences.settingsSnapshot.first()
            .toLaunchConfig(assigned.slot1, assigned.slot2)
            .applyProfile(if (ownProfile) game.key?.let(profiles::get) else null)
        // A card of the game that was renamed or deleted elsewhere must not start as a missing file.
        val available = cards.listCards().mapTo(HashSet()) { it.name }
        val slot1 = validatePerGameMemoryCardName(config.memoryCardSlot1, assigned.slot1, available)
        val slot2 = validatePerGameMemoryCardName(config.memoryCardSlot2, assigned.slot2, available)
            .takeUnless { it.equals(slot1, ignoreCase = true) }
        return config.copy(memoryCardSlot1 = slot1, memoryCardSlot2 = slot2)
    }

    private suspend fun applyLaunchConfig(config: EmulationLaunchConfig, renderer: Int) {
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
            enableCddaAudio = config.enableCddaAudio,
            multitapMode = config.multitapMode
        )
    }

    /** The state the game was started with, or the automatic one if the game wants it. */
    private suspend fun loadAfterStart(slot: Int?) {
        var attempts = 0
        while (sessionGoesOn() && !EmulatorBridge.hasValidVm() && attempts++ < 60) delay(250.milliseconds)
        if (!sessionGoesOn()) return
        val automatic = slot == null
        val wanted = slot
            ?: AUTO_SAVE_SLOT.takeIf { _uiState.value.autoLoadOnStart && saves.lastModified(AUTO_SAVE_SLOT) > 0L }
        if (wanted != null && hardcore) {
            // A game without achievements may go on from a saved state; the server is asked right now.
            var asked = 0
            while (sessionGoesOn() && NativeApp.achievementsHardcoreState() !in 0..1 && asked++ < 60) delay(250.milliseconds)
            if (sessionGoesOn()) followHardcore()
        }
        val loaded = wanted == null || run {
            if (automatic) showStatus("status_loading_state") else delay(500.milliseconds)
            sessionGoesOn() && load(wanted, automatic, announce = false)
        }
        if (!sessionGoesOn()) return
        _uiState.update { it.copy(statusMessage = if (loaded && EmulatorBridge.hasValidVm()) "status_running" else null) }
        delay(2_000.milliseconds)
        _uiState.update { if (it.statusMessage == "status_running") it.copy(statusMessage = null) else it }
    }

    private fun sessionGoesOn(): Boolean = _uiState.value.isRunning && !isShuttingDown && !cancelPendingStart

    /** The core draws no messages on Android, so the app itself says which patches are on. */
    private suspend fun showPatchNotice() {
        if (!preferences.showPatchMessages.first()) return
        val state = _uiState.value
        val notice = ActivePatchNotice(
            widescreen = state.widescreenPatches,
            cheats = state.enableCheats,
            userPatchCount = cheats.activePatchCount
        )
        if (!notice.hasAnything) return
        _activePatchNotice.value = notice
        delay(PATCH_NOTICE_MS.milliseconds)
        _activePatchNotice.compareAndSet(notice, null)
    }

    // endregion

    // region Messages

    private fun showStatus(message: String?) = _uiState.update { it.copy(statusMessage = message) }

    @Synchronized
    private fun showToast(message: String, millis: Long = 2_500L) {
        toastJob?.cancel()
        _uiState.update { it.copy(toastMessage = message) }
        toastJob = viewModelScope.launch {
            delay(millis.milliseconds)
            _uiState.update { if (it.toastMessage == message) it.copy(toastMessage = null) else it }
        }
    }

    /**
     * One save or load at a time. The buttons keep their look meanwhile, so a second press ends here; [label] names
     * the one button that shows the progress.
     */
    private fun beginStateAction(label: String): Boolean {
        val before = _uiState.getAndUpdate {
            if (it.isActionInProgress) it else it.copy(isActionInProgress = true, actionLabel = label)
        }
        return !before.isActionInProgress
    }

    private suspend fun <T> showingAction(label: String, action: suspend () -> T): T {
        _uiState.update { it.copy(isActionInProgress = true, actionLabel = label) }
        try {
            return action()
        } finally {
            _uiState.update { it.copy(isActionInProgress = false, actionLabel = null) }
        }
    }

    // endregion

    // region Pause and menu

    fun toggleMenu() {
        if (_uiState.value.showMenu) {
            closeMenu()
            return
        }
        setRewinding(false)
        // The menu first; everything else must not hold up its first frame.
        _uiState.update { it.copy(showMenu = true, isPaused = true) }
        pausedForBackground = false
        resumeJob?.cancel()
        viewModelScope.launch(Dispatchers.IO) { EmulatorBridge.pause() }
        EmulatorBridge.resetKeyStatus()
        saves.refresh(_uiState.value.currentSlot)
        onPauseChanged(true)
    }

    private fun closeMenu() {
        pausedForBackground = false
        _uiState.update { it.copy(showMenu = false, isPaused = false) }
        // The closing animation and the controls coming back get the first frames for themselves.
        resumeCore(afterMs = menuExitMs.toLong())
        onPauseChanged(false)
    }

    /** From the quick dock (a toggle) or a gamepad button (while held). */
    fun setRewinding(on: Boolean) {
        val state = _uiState.value
        if (state.rewinding == on || (on && (!state.isRunning || state.isPaused || state.showMenu))) return
        if (on && hardcore) {
            showToast("hardcore_no_load", 3_000L)
            return
        }
        if (!NativeApp.setRewinding(on) && on) {
            showToast("rewind_off", 3_000L)
            return
        }
        // It has a speed of its own.
        if (on) settings.setFastForward(false)
        _uiState.update { it.copy(rewinding = on) }
    }

    /** What the walkthroughs of the running game are kept under: its serial, so that they stay when the file moves. */
    fun guideKey(gamePath: String?): String = game.serialOrNull
        ?: gamePath.orEmpty().substringAfterLast('/').ifBlank { game.title }

    fun togglePause() {
        val state = _uiState.value
        if (state.showMenu) {
            closeMenu()
            return
        }
        pausedForBackground = false
        setRewinding(false)
        _uiState.update { it.copy(isPaused = !state.isPaused) }
        if (state.isPaused) {
            resumeCore()
        } else {
            resumeJob?.cancel()
            viewModelScope.launch(Dispatchers.IO) { EmulatorBridge.pause() }
        }
        onPauseChanged(!state.isPaused)
    }

    private fun resumeCore(afterMs: Long = 0L) {
        resumeJob?.cancel()
        resumeJob = viewModelScope.launch {
            motionDelay(MotionKind.GAME_MENU, afterMs)
            EmulatorBridge.resume()
        }
    }

    private fun onPauseChanged(paused: Boolean) {
        DiscordIntegration.setPaused(paused)
        EmulationCrashContext.update(_uiState.value, game, if (paused) "paused" else "running")
    }

    fun onHostBackgrounded() {
        hostVisible = false
        // The app may be killed now: don't lose the time since the last heartbeat.
        playTime.flushLog()
        viewModelScope.launch(Dispatchers.IO) {
            lifecycleMutex.withLock { if (!hostVisible) pauseInBackground() }
        }
    }

    private suspend fun pauseInBackground() {
        val state = _uiState.value
        if (!state.isRunning || state.isStarting || state.isPaused || state.showMenu || isShuttingDown) return
        resumeJob?.cancel()
        setRewinding(false)
        EmulatorBridge.pause()
        pausedForBackground = true
        _uiState.update { it.copy(isPaused = true) }
        onPauseChanged(true)
        playTime.sync()
    }

    fun onHostForegrounded() {
        hostVisible = true
        viewModelScope.launch(Dispatchers.IO) {
            lifecycleMutex.withLock {
                val state = _uiState.value
                if (!hostVisible || !pausedForBackground || !state.isRunning || !state.isPaused || state.showMenu ||
                    state.isStarting || isShuttingDown
                ) return@withLock
                EmulatorBridge.resume()
                pausedForBackground = false
                _uiState.update { it.copy(isPaused = false) }
                onPauseChanged(false)
            }
        }
    }

    // endregion

    // region Saved states and discs

    fun setSlot(slot: Int) {
        val chosen = slot.coerceIn(1, LAST_SAVE_SLOT)
        _uiState.update { it.copy(currentSlot = chosen) }
        saves.refresh(chosen)
    }

    internal suspend fun companionSaveSlots(): List<CompanionSaveSlot> = saves.all()

    fun quickSave() {
        val slot = _uiState.value.currentSlot
        if (!beginStateAction("saving")) return
        viewModelScope.launch(Dispatchers.IO) {
            val saved = showingAction("saving") { save(slot) { true } }
            AppAnalytics.logSaveStateAction(action = "save", automatic = false, success = saved)
            showToast(if (saved) "saved" else "save_failed", 2_000L)
        }
    }

    private suspend fun saveAutomatically(allowed: (EmulationUiState) -> Boolean) {
        autoSaving = true
        try {
            val saved = save(AUTO_SAVE_SLOT, allowed)
            AppAnalytics.logSaveStateAction(action = "save", automatic = true, success = saved)
        } finally {
            autoSaving = false
        }
    }

    private suspend fun save(slot: Int, allowed: (EmulationUiState) -> Boolean): Boolean {
        val previous = saves.lastModified(slot)
        val accepted = lifecycleMutex.withLock {
            !isShuttingDown && game.path != null && allowed(_uiState.value) && EmulatorBridge.saveState(slot)
        }
        val saved = accepted && saves.awaitWrite(slot, previous)
        // After a failure too: what is on the disk is the truth.
        saves.refresh(_uiState.value.currentSlot)
        return saved
    }

    fun quickLoad() = loadFromMenu(_uiState.value.currentSlot, automatic = false)

    fun loadAutoSave() = loadFromMenu(AUTO_SAVE_SLOT, automatic = true)

    private fun loadFromMenu(slot: Int, automatic: Boolean) {
        viewModelScope.launch(Dispatchers.IO) { load(slot, automatic) }
    }

    private suspend fun load(slot: Int, automatic: Boolean, announce: Boolean = true): Boolean {
        if (hardcore) {
            showToast("hardcore_no_load", 3_000L)
            return false
        }
        val label = if (slot == AUTO_SAVE_SLOT) "loading_auto" else "loading"
        if (!beginStateAction(label)) return false
        val loaded = showingAction(label) {
            lifecycleMutex.withLock {
                val done = !isShuttingDown && _uiState.value.isRunning && EmulatorBridge.loadState(slot)
                if (done) continueLoadedGame()
                done
            }
        }
        AppAnalytics.logSaveStateAction(action = "load", automatic = automatic, success = loaded)
        if (announce || !loaded) showToast(if (loaded) "loaded" else "load_failed", 2_000L)
        return loaded
    }

    /** The core runs on after loading, so the menu and the pause end with it, unless nobody is looking. */
    private suspend fun continueLoadedGame() {
        resumeJob?.cancel()
        // Asked once. When the app comes or goes right now, its own handler waits for this lock and then
        // finds a state it can act on.
        val watched = hostVisible
        pausedForBackground = !watched
        if (!watched) EmulatorBridge.pause()
        _uiState.update { it.copy(showMenu = false, isPaused = !watched) }
        onPauseChanged(!watched)
    }

    fun swapDisc(uri: Uri) {
        viewModelScope.launch(Dispatchers.IO) {
            val context = getApplication<Application>()
            val name = DocumentPathResolver.getDisplayName(context, uri.toString())
            val readable = runCatching {
                context.contentResolver.openFileDescriptor(uri, "r")?.use { it.statSize != 0L } ?: false
            }.getOrDefault(false)
            if (!SetupValidator.isSupportedDiscImageName(name) || !readable) {
                showToast("disc_swap_invalid")
                return@launch
            }
            // Some providers give no lasting permission; the disc still works for this session.
            runCatching { context.contentResolver.takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION) }
                .onFailure { Log.i(TAG, "No lasting permission for the new disc") }
            val swapped = showingAction("swapping_disc") {
                lifecycleMutex.withLock {
                    val done = !isShuttingDown && _uiState.value.isRunning && EmulatorBridge.changeDisc(uri.toString())
                    // The game goes on in any case: with the new disc it has to see the tray close,
                    // and a disc that was refused leaves the old one in.
                    EmulatorBridge.resume()
                    continueLoadedGame()
                    done
                }
            }
            showToast(if (swapped) "disc_swap_success" else "disc_swap_failed", 3_000L)
        }
    }

    // endregion

    // region End

    fun stopEmulation(onExit: (() -> Unit)? = null) {
        cancelPendingStart = true
        settings.setFastForward(false)
        setRewinding(false)
        pausedForBackground = false
        resumeJob?.cancel()
        viewModelScope.launch(Dispatchers.IO) {
            if (_uiState.value.shouldAutoSaveOnExit(game.path, EmulatorBridge.runtimeFailure.value)) {
                showingAction("exiting") { saveAutomatically { it.isRunning } }
            }
            playTime.store()
            performShutdown()
            playTime.uploadInBackground()
            if (onExit != null) withContext(Dispatchers.Main) { onExit() }
        }
    }

    private suspend fun performShutdown() {
        keeper.awaitSaved()
        // Also when the screen is destroyed meanwhile: a session that ended halfway would leave the
        // achievements and the crash reports with a game that is gone.
        withContext(NonCancellable) { lifecycleMutex.withLock { endSession() } }
    }

    private suspend fun endSession() {
        val state = _uiState.value
        val nothingToEnd = !state.isRunning && !state.isStarting && !EmulatorBridge.isVmActive() &&
            EmulatorBridge.runtimeFailure.value == null
        if (nothingToEnd || isShuttingDown) return
        isShuttingDown = true
        pausedForBackground = false
        playTime.finish()
        try {
            EmulatorBridge.resetKeyStatus()
            try {
                EmulatorBridge.shutdown()
                var waited = 0
                while (EmulatorBridge.isVmActive() && waited < 2_000) {
                    delay(50.milliseconds)
                    waited += 50
                }
                DocumentPathResolver.releasePreparedLaunchHandles()
            } catch (error: Exception) {
                Log.w(TAG, "The core did not end cleanly", error)
            }
            endGame()
            RetroAchievementsRepository.get(getApplication()).onGameStopped()
            if (state.isRunning) {
                AppAnalytics.logEmulationEnded(activePlayTimeMs = playTime.activeMs.value, renderer = state.renderer)
            }
        } finally {
            isShuttingDown = false
        }
    }

    private suspend fun endGame() {
        DiscordIntegration.clearGame()
        applyHardcore(false)
        game = PlayedGame()
        cheats.clear()
        _performance.value = PerformanceReadout(fps = "0")
        _uiState.update {
            it.copy(
                isRunning = false,
                isStarting = false,
                isPaused = false,
                showMenu = false,
                isActionInProgress = false,
                actionLabel = null,
                statusMessage = null,
                currentGameTitle = "",
                currentGameSubtitle = "",
                currentGameCoverPath = null
            )
        }
        keeper.end()
        EmulationCrashContext.clear()
    }

    override fun onCleared() {
        playTime.finish()
        keeper.close()
        DiscordIntegration.clearGame()
        androidGamePerformance.update(AndroidGamePhase.Idle)
        NativeApp.setPerformanceMetricsEnabled(visible = false, detailed = false)
        GamepadManager.clearPerGameOverrides()
        KeyboardMouseManager.setPerGameOverride(null)
        runBlocking(Dispatchers.IO) {
            playTime.store()
            if (_uiState.value.isRunning) {
                EmulatorBridge.resetKeyStatus()
                try {
                    EmulatorBridge.shutdown()
                } catch (error: Exception) {
                    Log.w(TAG, "The core did not end cleanly", error)
                }
                RetroAchievementsRepository.get(getApplication()).onGameStopped()
                EmulationCrashContext.clear()
            }
        }
    }

    // endregion

    private val inputHandler = Handler(Looper.getMainLooper())
    private val minimumPress = MinimumPressFilter(
        clock = SystemClock::uptimeMillis,
        postDelayed = { delay, release -> inputHandler.postDelayed(release, delay) },
        removeCallbacks = inputHandler::removeCallbacks,
        send = EmulatorBridge::setPadButton
    )

    /** What the controls on the screen press. */
    fun onPadInput(padIndex: Int, keyCode: Int, range: Int = 0, pressed: Boolean) =
        minimumPress.input(padIndex, keyCode, range, pressed)

    private companion object {
        const val TAG = "EmulationViewModel"
        const val PATCH_NOTICE_MS = 7_000L
    }
}
