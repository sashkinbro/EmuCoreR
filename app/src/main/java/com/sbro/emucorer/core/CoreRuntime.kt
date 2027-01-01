// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later
package com.sbro.emucorer.core

import android.content.Context
import android.graphics.Rect
import android.net.Uri
import android.os.Debug
import android.os.ParcelFileDescriptor
import android.system.Os
import android.util.Log
import android.view.Surface
import com.sbro.emucorer.BuildConfig
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.LEGACY_MEMORY_CARD_CORE_OPTION_KEYS
import com.sbro.emucorer.data.RetroArchShaderEffects
import java.io.File
import java.util.Locale
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.ConcurrentLinkedQueue
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicIntegerArray
import java.util.concurrent.locks.LockSupport
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.thread
import kotlin.concurrent.withLock
import kotlin.math.abs
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.runBlocking

/**
 * Process-wide owner of the native libecr session.
 *
 * The bundled ECR core is a libecr singleton; [sessionLock] serialises
 * every call that touches it. The Kotlin layer keeps the same per-frame PCM and
 * pad contract as before, so the rest of the app is unchanged.
 */
internal object CoreRuntime {
    private val ARCHIVE_EXTENSIONS = setOf("zip", "7z", "rar")
    private const val TAG = "CoreRuntime"
    private const val DEFAULT_FRAME_WIDTH = 320
    private const val AUDIO_CHECK_FRAMES = 120
    private const val SURFACE_DETACH_WAIT_MS = 1500L
    private const val DEFAULT_FRAME_HEIGHT = 240
    private const val SAVE_STATE_MAGIC = 0x54534345
    private const val SAVE_STATE_VERSION = 1
    private const val SAVE_STATE_HEADER_BYTES = 8

    val bridge: NativeCoreBridge by lazy { NativeCoreBridge() }
    val settings = ConcurrentHashMap<String, String>()
    private val _failure = MutableStateFlow<RuntimeFailure?>(null)
    val failure = _failure.asStateFlow()

    private val lifecycleLock = ReentrantLock()
    // Fair, or without a frame limit the frame worker would take it again before anybody who waits for it.
    private val sessionLock = ReentrantLock(true)
    private var context: Context? = null
    @Volatile private var session = 0L
    @Volatile private var worker: Thread? = null
    @Volatile private var audioOutput: NativeAudioOutput? = null

    private var systemDirectory = ""
    private var saveDirectory = ""
    private var coreAssetsDirectory = ""

    @Volatile private var running = false
    @Volatile private var paused = false
    // What was asked for last. A game that is being started or loaded is paused for a while without anybody asking.
    @Volatile private var pauseWanted = false
    @Volatile private var rewinding = false
    private val pauseLock = Any()
    @Volatile private var surface: Surface? = null
    /** Another one after each start of the core, also when the same game goes on with another renderer. */
    @Volatile var sessionNumber = 0
        private set
    /** The core still has a surface that Android has taken away. */
    @Volatile private var surfaceLeft = false
    /** See [reserveSurface]. Guarded by [sessionLock]. */
    private var surfaceReserved = false
    @Volatile private var surfaceWidth = 0
    @Volatile private var surfaceHeight = 0
    @Volatile private var renderedFirstFrame = false
    @Volatile private var sessionStartedAtNanos = 0L
    // Read by the frame worker for every frame, see updateSetting().
    @Volatile private var frameLimitEnabled = true
    @Volatile private var manualFrameRate = 0
    /** For hardcore achievements the game never runs slower than the console. */
    @Volatile var slowSpeedsAllowed = true
    @Volatile private var requestedRenderer = RendererDefaults.defaultForHardware()
    /** What was requested when the session began. */
    @Volatile private var runningRenderer = requestedRenderer
    @Volatile private var activeCoreRenderer = RendererDefaults.toCoreRenderer(requestedRenderer)
    @Volatile private var currentGamePath: String? = null
    @Volatile private var currentBiosOnly = false
    @Volatile private var performanceMetricsEnabled = false
    @Volatile private var detailedPerformanceMetrics = false
    @Volatile private var performanceSample: PerformanceSample? = null
    private var discDescriptor: ParcelFileDescriptor? = null
    private var discLink: File? = null
    private var discArchive: String? = null

    /** The disc in the drive under the name the core has for it, which is not always a file. */
    @Volatile
    var discPath: String? = null
        private set

    private val pendingPadButtons = AtomicIntegerArray(IntArray(2) { -1 })
    private val pendingPadAnalog = AtomicIntegerArray(IntArray(2) { 0x80808080.toInt() })

    private class FrameTask(
        val block: () -> Boolean,
        val completed: CountDownLatch
    ) {
        @Volatile var result: Boolean = false
    }

    private val frameTasks = ConcurrentLinkedQueue<FrameTask>()

    /**
     * Runs [block] on the frame worker thread.
     *
     * Serialization must happen there because the OpenGL ES renderer owns its
     * EGL context on that thread: calling [NativeCoreBridge.saveState] /
     * [NativeCoreBridge.loadState] from any other thread silently skips the GL
     * VRAM readback/upload and produces corrupted save states.
     */
    private fun runOnFrameThread(block: () -> Boolean): Boolean {
        val activeWorker = worker
        if (activeWorker == null || !activeWorker.isAlive || activeWorker === Thread.currentThread()) {
            return block()
        }
        val task = FrameTask(block, CountDownLatch(1))
        frameTasks.add(task)
        LockSupport.unpark(activeWorker)
        var callerInterrupted = false
        try {
            try {
                if (!task.completed.await(30, TimeUnit.SECONDS)) {
                    Log.w(TAG, "Timed out waiting for the frame worker to run a state operation")
                    if (frameTasks.remove(task)) return false
                }
            } catch (_: InterruptedException) {
                callerInterrupted = true
                if (frameTasks.remove(task)) return false
            }
            // Once the worker owns the task, its native mutation must finish
            // before the caller can report a result or release its resources.
            while (task.completed.count != 0L) {
                try {
                    task.completed.await()
                } catch (_: InterruptedException) {
                    callerInterrupted = true
                }
            }
            return task.result
        } finally {
            if (callerInterrupted) Thread.currentThread().interrupt()
        }
    }

    private fun drainFrameTasks() {
        while (true) {
            val task = frameTasks.poll() ?: return
            task.result = try {
                task.block()
            } catch (error: Throwable) {
                Log.e(TAG, "Frame-thread state operation failed", error)
                false
            }
            task.completed.countDown()
        }
    }

    fun initialize(context: Context) {
        this.context = context.applicationContext
        val legacyRoot = File(context.filesDir, "swanstation")
        val root = File(context.filesDir, "ecr")
        migrateLegacyCoreDirectory(legacyRoot, root)
        systemDirectory = File(root, "system").apply { mkdirs() }.absolutePath
        val memoryCardsDirectory = EmulatorStorage.memoryCardsDir(
            context.applicationContext,
            AppPreferences(context.applicationContext).getEmulatorDataPathSync()
        )
        migrateLegacyMemoryCards(File(root, "save"), memoryCardsDirectory)
        migrateLegacyMemoryCards(File(legacyRoot, "save"), memoryCardsDirectory)
        saveDirectory = memoryCardsDirectory.absolutePath
        coreAssetsDirectory = File(root, "assets").apply { mkdirs() }.absolutePath
        EcrOptions.initialize(context.applicationContext)
        // Memory-card types are derived from the assigned card files by the
        // bridge now; stale values persisted by earlier versions (including the
        // in-memory "Libretro" default) must never reach the core.
        LEGACY_MEMORY_CARD_CORE_OPTION_KEYS.forEach { key -> EcrOptions.remove(key) }
        runBlocking { AppPreferences(context.applicationContext).adoptWidescreenCoreOption() }
        runCatching {
            bridge.nativeInit(systemDirectory, saveDirectory, coreAssetsDirectory)
            bridge.apiVersion()
        }.onFailure { Log.e(TAG, "Unable to initialise libecr frontend", it) }
    }

    private fun migrateLegacyCoreDirectory(legacyRoot: File, targetRoot: File) {
        if (!legacyRoot.isDirectory) return
        if (!targetRoot.exists() && legacyRoot.renameTo(targetRoot)) return
        targetRoot.mkdirs()
        legacyRoot.walkTopDown().forEach { entry ->
            val rel = entry.relativeTo(legacyRoot).path
            if (rel.isEmpty()) return@forEach
            val dest = File(targetRoot, rel)
            if (entry.isDirectory) {
                dest.mkdirs()
            } else if (!dest.exists()) {
                val _ = runCatching {
                    dest.parentFile?.mkdirs()
                    entry.copyTo(dest, overwrite = false)
                }
            }
        }
    }

    fun setSaveDirectory(path: String) {
        if (path.isBlank() || path == saveDirectory) return
        saveDirectory = path
        val _ = runCatching { bridge.nativeSetSaveDirectory(path) }
    }

    private fun migrateLegacyMemoryCards(legacyDirectory: File, targetDirectory: File) {
        if (legacyDirectory.absolutePath == targetDirectory.absolutePath) return
        if (!legacyDirectory.isDirectory) return
        val legacyCards = legacyDirectory.listFiles()
            ?.filter { it.isFile && it.name.endsWith(".mcd", ignoreCase = true) }
            .orEmpty()
        if (legacyCards.isEmpty()) return
        targetDirectory.mkdirs()
        for (card in legacyCards) {
            val target = File(targetDirectory, card.name)
            if (target.exists()) continue
            val migrated = runCatching {
                card.copyTo(target, overwrite = false)
                true
            }.getOrDefault(false)
            if (migrated) { val _ = runCatching { card.delete() } }
        }
    }

    fun isRunning(): Boolean = running && failure.value == null && sessionLock.withLock { session != 0L }
    fun hasSession(): Boolean = sessionLock.withLock { session != 0L }

    fun setPerformanceMetricsEnabled(visible: Boolean, detailed: Boolean) {
        performanceMetricsEnabled = visible
        detailedPerformanceMetrics = visible && detailed
        if (!visible) performanceSample = null
    }

    /** The last second as text. Reads the load of the GPU from the system: not for the main or the emulation thread. */
    fun performanceMetricsSnapshot(): String? {
        val sample = performanceSample ?: return null
        return sample.text(gpuLoadPercent = if (sample.details != null) GpuLoadReader.loadPercent() else null)
    }

    fun setAudioGain(volume: Int, muted: Boolean) {
        val normalized = volume.coerceIn(AudioDefaults.VOLUME_MIN, AudioDefaults.VOLUME_MAX) /
            AudioDefaults.VOLUME_MAX.toFloat()
        bridge.setAudioGain(if (muted) 0f else normalized)
    }

    fun start(gamePath: String, biosOnly: Boolean): Boolean = lifecycleLock.withLock {
        pauseWanted = false
        startSession(gamePath, biosOnly)
    }

    /**
     * Restarts the running session on [renderer] while preserving the emulated
     * state. The core only accepts a renderer change on boot, so the in-game
     * selector is served by a serialize -> restart -> unserialize cycle.
     * False if the game doesn't run on [renderer] now, which mostly means that it goes on with the old one.
     */
    fun restartWithRenderer(renderer: Int): Boolean = lifecycleLock.withLock lock@{
        val normalized = RendererDefaults.normalizeAndroidRenderer(renderer)
        val gamePath = currentGamePath
        if (!isRunning() || gamePath == null) {
            requestedRenderer = normalized
            return@lock true
        }
        // Not requestedRenderer: the setting has been changed by now.
        val previousRenderer = runningRenderer
        val biosOnly = currentBiosOnly
        val stateFile = File(checkNotNull(context).cacheDir, "renderer-switch.rstate")
        val statePath = stateFile.absolutePath
        val stateSaved = runOnFrameThread {
            sessionLock.withLock {
                session != 0L && bridge.saveState(session, statePath) == 0
            }
        }
        Log.i(TAG, "Renderer restart renderer=" +
            RendererDefaults.coreRendererName(RendererDefaults.toCoreRenderer(normalized)) +
            " stateSaved=$stateSaved")
        // The game would begin anew: no space left on the device, for example.
        if (!stateSaved) {
            stateFile.delete()
            requestedRenderer = previousRenderer
            return@lock false
        }
        val restored = listOf(normalized, previousRenderer).distinct().any { candidate ->
            requestedRenderer = candidate
            shutdownSession()
            val name = RendererDefaults.coreRendererName(RendererDefaults.toCoreRenderer(candidate))
            if (!startSession(gamePath, biosOnly, startPaused = true)) {
                Log.w(TAG, "Renderer restart failed with $name")
                return@any false
            }
            // Vulkan that doesn't work here is replaced by OpenGL, which isn't what the player has chosen now.
            if (candidate != previousRenderer && activeCoreRenderer != RendererDefaults.toCoreRenderer(candidate)) {
                Log.w(TAG, "$name isn't available")
                return@any false
            }
            runOnFrameThread {
                sessionLock.withLock {
                    session != 0L && bridge.loadState(session, statePath) == 0
                }
            }.also { if (!it) Log.w(TAG, "Unable to restore state with $name") }
        }
        if (!restored) {
            // Better no game than one that begins anew. What was played is kept as the automatic save.
            shutdownSession()
            val kept = NativeApp.getCurrentSaveStatePath(AUTO_SAVE_SLOT)?.let { path ->
                val target = File(path)
                target.parentFile?.mkdirs()
                writeSaveStateFile(stateFile, target)
            } == true
            stateFile.delete()
            reportFailure("The game could not go on after the change of the renderer (automatic save: $kept)")
            return@lock false
        }
        stateFile.delete()
        applyWantedPause()
        requestedRenderer == normalized
    }

    private fun startSession(gamePath: String, biosOnly: Boolean, startPaused: Boolean = false): Boolean {
        val startupStartedAtNanos = System.nanoTime()
        CrashLogger.stage("session start", "biosOnly=$biosOnly")
        if (!biosOnly && !isSupportedDiscPath(gamePath)) {
            Log.e(TAG, "Unsupported PS1 image: $gamePath")
            CrashLogger.logError(TAG, "Unsupported PS1 image: ${File(gamePath).name}")
            return false
        }
        val biosPath = resolveConfiguredBiosPath()
            ?: run {
                Log.e(TAG, "Cannot start: a valid PS1 BIOS was not configured")
                CrashLogger.logError(TAG, "Cannot start: a valid PS1 BIOS was not configured")
                return false
            }
        val stagedBios = stageBios(biosPath) ?: return false
        val requestedCore = RendererDefaults.toCoreRenderer(requestedRenderer)
        // A Vulkan request is attempted first; if the device cannot provide a
        // Vulkan swapchain the session transparently falls back to OpenGL ES.
        val candidates = if (requestedCore == RendererDefaults.CORE_VULKAN)
            listOf(RendererDefaults.CORE_VULKAN, RendererDefaults.CORE_OPENGL)
        else listOf(requestedCore)

        shutdownSession()
        // May copy a whole disc, and the surface can go away meanwhile, so this is not under the session lock.
        CrashLogger.stage("prepare disc")
        val disc = if (biosOnly) null else prepareDisc(gamePath) ?: run {
            CrashLogger.logError(TAG, "Unable to open ${File(gamePath).name}")
            return false
        }
        // The native audio ring is shared between sessions; clear it so the new
        // AAudio stream does not replay the tail of the previous game.
        bridge.resetAudioQueue()
        var coreRenderer = candidates.first()
        var created = false
        for (candidate in candidates) {
            CrashLogger.stage("create session", RendererDefaults.coreRendererName(candidate))
            if (createSessionLocked(disc, stagedBios, candidate)) {
                coreRenderer = candidate
                created = true
                break
            }
            if (candidate != candidates.last()) {
                Log.w(TAG, "${RendererDefaults.coreRendererName(candidate)} renderer unavailable; " +
                    "falling back to ${RendererDefaults.coreRendererName(candidates.last())}")
                CrashLogger.stage(
                    "renderer unavailable",
                    "${RendererDefaults.coreRendererName(candidate)} -> " +
                        RendererDefaults.coreRendererName(candidates.last())
                )
            }
        }
        if (!created) {
            disc?.close()
            CrashLogger.logError(
                TAG,
                "Emulator session could not be created with any renderer " +
                    "(requested=${RendererDefaults.coreRendererName(requestedCore)}, " +
                    "biosOnly=$biosOnly, coreApi=${runCatching { bridge.apiVersion() }.getOrNull()})"
            )
            return false
        }

        currentGamePath = gamePath
        currentBiosOnly = biosOnly
        runningRenderer = requestedRenderer
        running = true
        paused = true
        renderedFirstFrame = false
        sessionStartedAtNanos = startupStartedAtNanos
        setRewinding(false)
        var started = false
        try {
            val output = NativeAudioOutput()
            audioOutput = output
            if (!startPaused) applyWantedPause()
            worker = thread(name = "EmuCoreR-Frame", isDaemon = true, start = true) {
                // The frame loop shares the CPU with the UI, background work
                // and the audio output. A display-level priority keeps the
                // emulated frame deadline stable under that contention while
                // staying below the audio thread, so mixing never waits on us.
                android.os.Process.setThreadPriority(
                    android.os.Process.THREAD_PRIORITY_URGENT_DISPLAY)
                runLoop(output)
            }
            if (BuildConfig.DEBUG) {
                Log.i(TAG, String.format(Locale.US, "Startup setup %.1f ms",
                    (System.nanoTime() - startupStartedAtNanos) / 1_000_000.0))
            }
            CrashLogger.stage(
                "frame worker running",
                "${RendererDefaults.coreRendererName(coreRenderer)} " +
                    String.format(Locale.US, "%.0f ms",
                        (System.nanoTime() - startupStartedAtNanos) / 1_000_000.0)
            )
            CrashLogger.markSessionStart(
                "renderer=${RendererDefaults.coreRendererName(coreRenderer)} biosOnly=$biosOnly " +
                    "game=${File(gamePath).name}"
            )
            started = true
            return true
        } catch (error: Exception) {
            Log.e(TAG, "Failed to start frame/audio runtime", error)
            CrashLogger.logError(TAG, "Failed to start frame/audio runtime", error)
            return false
        } finally {
            if (!started) shutdownSession()
        }
    }

    /** Without a [disc] only the BIOS runs. */
    private fun createSessionLocked(disc: PreparedDisc?, stagedBios: String,
                                    coreRenderer: Int): Boolean = sessionLock.withLock {
        // Publish core options before ecr_init so the core's initial settings
        // load already sees them.
        applyStartOptions(coreRenderer)
        val attachedSurface = surface
        val handle = bridge.createSession()
        if (handle == 0L) {
            CrashLogger.logError(TAG, "createSession returned no handle")
            return@withLock false
        }
        // Attach the surface before loading content: SET_HW_RENDER fires inside
        // ecr_load_game and needs a window to build the render context.
        if (bridge.setSurface(handle, attachedSurface, coreRenderer) != 0) {
            Log.e(TAG, "Failed to initialize ${RendererDefaults.coreRendererName(coreRenderer)} renderer")
            CrashLogger.logError(
                TAG,
                "Failed to initialize ${RendererDefaults.coreRendererName(coreRenderer)} renderer " +
                    "(surface=${attachedSurface != null && attachedSurface.isValid})"
            )
            bridge.destroySession(handle)
            return@withLock false
        }
        if (bridge.loadBios(handle, stagedBios) != 0) {
            CrashLogger.logError(TAG, "loadBios(${File(stagedBios).name}) failed")
            bridge.destroySession(handle)
            return@withLock false
        }
        if (disc == null) {
            // Boot the core with no content so the GPU/display are created
            // before the frame worker calls ecr_run().
            if (bridge.loadBiosOnly(handle) != 0) {
                CrashLogger.logError(TAG, "ecr_load_game (BIOS only) failed")
                bridge.destroySession(handle)
                return@withLock false
            }
        } else if (bridge.loadDisc(handle, disc.path) != 0) {
            CrashLogger.logError(TAG, "ecr_load_game failed for ${File(disc.path).name}")
            bridge.destroySession(handle)
            return@withLock false
        } else {
            adoptDisc(disc)
        }
        session = handle
        surfaceReserved = false
        sessionNumber++
        activeCoreRenderer = coreRenderer
        detachLeftSurfaceLocked()
        true
    }

    /** What [applyCoreOption] has set for this game. */
    private val sessionCoreOptions = ConcurrentHashMap<String, String>()

    private fun applyStartOptions(coreRenderer: Int) {
        // The core GPU renderer option is read while the core boots; the
        // frontend negotiates the matching hardware context per selection.
        bridge.nativeSetOption("ecr_GPU_Renderer", rendererOptionName(coreRenderer))
        val upscale = settings["EmuCoreR/Display:Upscale"]?.toFloatOrNull()
        upscale?.let {
            val scale = Math.round(it).coerceIn(1, UPSCALE_MAX.toInt())
            bridge.nativeSetOption("ecr_GPU_ResolutionScale", scale.toString())
        }
        settings["EmuCore:EnableFastBoot"]?.toBooleanStrictOrNull()?.let { fastBoot ->
            bridge.nativeSetOption("ecr_BIOS_PatchFastBoot", fastBoot.toString())
        }
        settings["EmuCore:EnableWideScreenPatches"]?.toBooleanStrictOrNull()?.let { widescreen ->
            bridge.nativeSetOption("ecr_GPU_WidescreenHack", widescreen.toString())
        }
        settings["InputSources:PadVibration"]?.toBooleanStrictOrNull()?.let { rumble ->
            bridge.nativeSetOption("ecr_Controller_EnableRumble", rumble.toString())
        }
        bridge.nativeSetOption("ecr_GPU_TextureFilter", textureFilterName(settings["EmuCore/GS:filter"]?.toIntOrNull() ?: 0))
        // Warm the batch pipeline matrix on background workers while the
        // game boots; user overrides from the core option store win below.
        bridge.nativeSetOption("ecr_GPU_ShaderPrecompile", "Lazy")
        pushShaderEffect()
        pushShaderPreset()
        settings["EmuCore/GS:LoadTextureReplacements"]?.toBooleanStrictOrNull()?.let { replacements ->
            bridge.nativeSetOption("ecr_TextureReplacements_EnableVRAMWriteReplacements",
                replacements.toString())
        }
        settings["EmuCore/GS:PrecacheTextureReplacements"]?.toBooleanStrictOrNull()?.let { preload ->
            bridge.nativeSetOption("ecr_TextureReplacements_PreloadTextures", preload.toString())
        }
        // Sensible defaults for a handheld.
        bridge.nativeSetOption("ecr_CDROM_ReadThread", "true")
        bridge.nativeSetOption("ecr_Main_ApplyGameSettings", "true")
        // Explicit user choices from the settings screen, game manager and
        // in-game menu (they share one persisted store)
        // win over every derived default.
        EcrOptions.persistedEntries().forEach { (key, value) ->
            bridge.nativeSetOption(key, value)
        }
        // The core's internal defaults for these PGXP options differ from the
        // curated catalogue defaults shown in the UI. Seed the catalogue values
        // when the user has not overridden them, otherwise Geometry Correction
        // silently enables perspective-correct textures/culling while the
        // settings screen claims they are disabled.
        for (key in PGXP_UI_DEFAULT_KEYS) {
            if (EcrOptions.value(key) == null) {
                EcrCoreOptions.option(key)?.defaultValue?.let { bridge.nativeSetOption(key, it) }
            }
        }
        // The core's internal default Crop Mode is "Overscan", which hides the
        // inactive rows games commonly leave at the top and bottom of their
        // display range. The option table advertises "Borders"
        // instead, and Borders keeps those rows, showing black strips. Seed
        // "Overscan" here; an explicit user choice still wins, and stale
        // invalid values (e.g. the removed "All") are migrated rather than
        // silently falling back inside the core.
        val cropModeKey = "ecr_Display_CropMode"
        val storedCropMode = EcrOptions.value(cropModeKey)
        if (storedCropMode != null && storedCropMode !in ECR_CROP_MODES) {
            EcrOptions.set(cropModeKey, ECR_CROP_MODES_DEFAULT)
        }
        val cropMode = coreOptionValue(cropModeKey)
            ?.takeIf { it in ECR_CROP_MODES }
            ?: ECR_CROP_MODES_DEFAULT
        bridge.nativeSetOption(cropModeKey, cropMode)
        // Internal resolution is owned by the app's per-game upscale setting,
        // so re-assert it after the persisted core-option store so a legacy
        // ecr_GPU_ResolutionScale entry cannot shadow it.
        upscale?.let { preference ->
            val scale = Math.round(preference).coerceIn(1, UPSCALE_MAX.toInt())
            bridge.nativeSetOption("ecr_GPU_ResolutionScale", scale.toString())
        }
        // Aspect ratio is owned by the app's display setting, so push it last so
        // it cannot be overridden by a stale EcrOptions entry.
        displayAspectRatioPreference()?.let { pushAspectRatio(it) }
        // The options of this game win over those of the app. Many are read only while the core boots.
        sessionCoreOptions.forEach { (key, value) -> bridge.nativeSetOption(key, value) }
    }

    /** Persists and forwards a single ECR core option. */
    fun setCoreOption(key: String, value: String) {
        val normalized = EcrOptions.normalizeOptionKey(key)
        EcrOptions.set(normalized, value)
        bridge.nativeSetOption(normalized, value)
    }

    /** Effective value of a core option (user override or core default). */
    fun coreOptionValue(key: String): String? {
        val normalized = EcrOptions.normalizeOptionKey(key)
        return EcrOptions.value(normalized) ?: EcrCoreOptions.option(normalized)?.defaultValue
    }

    /**
     * Forwards a core option without persisting it. Used for per-game overrides
     * that must not pollute the global option store.
     */
    fun applyCoreOption(key: String, value: String) {
        if (EcrOptions.isRetired(key)) return
        sessionCoreOptions[key] = value
        bridge.nativeSetOption(key, value)
    }

    /**
     * Before the next game: the native side keeps options for as long as the app runs, so what
     * [applyCoreOption] set for the last game has to be taken back. A new renderer keeps them.
     * It comes before the settings of the next game, which may set the same options.
     */
    fun dropSessionCoreOptions(onDropped: (key: String, value: String) -> Unit) {
        sessionCoreOptions.keys.toList().forEach { key ->
            sessionCoreOptions.remove(key)
            coreOptionValue(key)?.let { value ->
                bridge.nativeSetOption(key, value)
                onDropped(key, value)
            }
        }
    }

    /** Persists and forwards the app's aspect-ratio selection (0..4). */
    fun setDisplayAspectRatio(type: Int) {
        val normalized = if (type in ASPECT_RATIO_STRETCH..ASPECT_RATIO_CUSTOM) type else ASPECT_RATIO_AUTO
        settings["EmuCoreR/Display:AspectRatio"] = normalized.toString()
        pushAspectRatio(normalized)
    }

    private fun displayAspectRatioPreference(): Int? =
        settings["EmuCoreR/Display:AspectRatio"]?.toIntOrNull()

    private fun pushAspectRatio(type: Int) {
        val widescreen = settings["EmuCore:EnableWideScreenPatches"].toBoolean()
        val normalized = if (type in ASPECT_RATIO_STRETCH..ASPECT_RATIO_CUSTOM) type else ASPECT_RATIO_AUTO
        bridge.nativeSetOption(
            "ecr_Display_AspectRatio",
            when (normalized) {
                ASPECT_RATIO_STRETCH -> "Stretch"
                // The core widens the view only to a ratio, and "Auto" is 4:3 for it.
                ASPECT_RATIO_AUTO -> if (widescreen) "16:9" else "Auto"
                ASPECT_RATIO_4_3 -> "4:3"
                ASPECT_RATIO_16_9 -> "16:9"
                else -> "Custom"
            }
        )
        if (normalized == ASPECT_RATIO_CUSTOM) {
            bridge.nativeSetOption("ecr_Display_CustomAspectRatioNumerator", "10")
            bridge.nativeSetOption("ecr_Display_CustomAspectRatioDenominator", "7")
        }
    }

    private fun rendererOptionName(coreRenderer: Int): String = when (coreRenderer) {
        RendererDefaults.CORE_VULKAN -> "Vulkan"
        RendererDefaults.CORE_OPENGL -> "OpenGL"
        else -> "Software"
    }

    private fun currentShaderEffect(): Int {
        val enabled = settings["EmuCore/GS:ShaderChainEnabled"]?.toBooleanStrictOrNull() == true
        if (!enabled) return RetroArchShaderEffects.NONE
        return RetroArchShaderEffects.classify(settings["EmuCore/GS:ShaderChainPreset"])
    }

    private fun pushShaderEffect() {
        runCatching { bridge.nativeSetShaderEffect(currentShaderEffect()) }
            .onFailure { Log.w(TAG, "Unable to apply shader effect", it) }
    }

    private fun pushShaderPreset() {
        val enabled = settings["EmuCore/GS:ShaderChainEnabled"]?.toBooleanStrictOrNull() == true
        val preset = settings["EmuCore/GS:ShaderChainPreset"].orEmpty()
        runCatching { bridge.nativeSetShaderPreset(if (enabled) preset else "", enabled) }
            .onFailure { Log.w(TAG, "Unable to apply shader preset", it) }
    }

    private fun stageBios(biosPath: String): String? {
        val source = File(biosPath)
        if (!source.isFile || source.length() != BIOS_BYTES) {
            Log.e(TAG, "BIOS is missing or not 512 KiB: $biosPath")
            CrashLogger.logError(
                TAG,
                "BIOS is missing or not 512 KiB: $biosPath (exists=${source.exists()} " +
                    "size=${source.length()})"
            )
            return null
        }
        val target = File(systemDirectory, source.name)
        if (target.absolutePath != source.absolutePath) {
            val _ = runCatching { source.copyTo(target, overwrite = true) }
                .onFailure {
                    Log.e(TAG, "Unable to stage BIOS into ${systemDirectory}", it)
                    CrashLogger.logError(TAG, "Unable to stage BIOS into $systemDirectory", it)
                }
                .getOrNull() ?: return null
        }
        return target.absolutePath
    }

    /** Doesn't wait for a game that is being started or loaded: the main thread calls it when the surface goes away. */
    fun pause() = synchronized(pauseLock) {
        pauseWanted = true
        paused = true
        audioOutput?.pause()
    }

    private fun applyWantedPause() = synchronized(pauseLock) {
        if (!pauseWanted && running) audioOutput?.play()
        paused = pauseWanted
    }

    fun resume() = lifecycleLock.withLock {
        if (!running) return@withLock
        pauseWanted = false
        applyWantedPause()
    }

    fun shutdown() = lifecycleLock.withLock {
        shutdownSession()
    }

    private fun shutdownSession() {
        val activeWorker = worker
        check(activeWorker !== Thread.currentThread()) {
            "The frame worker cannot synchronously shut itself down"
        }
        running = false
        audioOutput?.let { output -> val _ = runCatching { output.pause() } }
        activeWorker?.interrupt()
        var callerInterrupted = false
        try {
            if (activeWorker != null) {
                while (activeWorker.isAlive) {
                    try {
                        activeWorker.join()
                    } catch (_: InterruptedException) {
                        callerInterrupted = true
                    }
                }
            }
            worker = null
            audioOutput?.let { output -> val _ = runCatching { output.release() } }
            audioOutput = null
            sessionLock.withLock {
                if (session != 0L) {
                    bridge.destroySession(session)
                    session = 0L
                }
            }
            CrashLogger.markSessionEnd()
            releaseDiscDescriptor()
            paused = false
            renderedFirstFrame = false
            sessionStartedAtNanos = 0L
            performanceSample = null
            _failure.value = null
        } finally {
            if (callerInterrupted) Thread.currentThread().interrupt()
        }
    }

    fun changeDisc(path: String): Boolean = lifecycleLock.withLock swap@{
        if (!isSupportedDiscPath(path) || !hasSession()) return@swap false
        // Resolve/copy SAF content outside the frame worker, keeping the
        // current image alive until the core has accepted the replacement.
        val prepared = prepareDisc(path) ?: return@swap false
        val changed = runOnFrameThread {
            sessionLock.withLock {
                if (session == 0L || bridge.changeDisc(session, prepared.path) != 0) {
                    false
                } else {
                    adoptDisc(prepared)
                    currentGamePath = path
                    currentBiosOnly = false
                    true
                }
            }
        }
        if (!changed) prepared.close()
        changed
    }

    fun saveState(path: String): Boolean {
        val target = File(path)
        target.parentFile?.mkdirs()
        val temporary = File(target.parentFile, ".${target.name}.saving")
        return try {
            val saved = runOnFrameThread {
                sessionLock.withLock {
                    session != 0L && bridge.saveState(session, temporary.absolutePath) == 0
                }
            }
            saved && writeSaveStateFile(temporary, target)
        } finally {
            temporary.delete()
        }
    }

    /** Goes back in the game for as long as this is on, without waiting for a frame. False if the core keeps no states. */
    fun setRewinding(enabled: Boolean): Boolean {
        val possible = bridge.setRewinding(enabled)
        rewinding = enabled && possible
        return possible
    }

    fun loadState(path: String): Boolean = lifecycleLock.withLock lifecycle@{
        if (NativeApp.achievementsHardcoreState() == 1) return@lifecycle false
        val file = File(path)
        if (!file.isFile) return@lifecycle false
        paused = true
        try {
            audioOutput?.pause()
            val raw = File(file.parentFile, ".${file.name}.loading")
            val prepared = runCatching {
                val bytes = file.readBytes()
                val payload = if (
                    bytes.size > SAVE_STATE_HEADER_BYTES &&
                    readSaveStateMagic(bytes) == SAVE_STATE_MAGIC
                ) {
                    bytes.copyOfRange(SAVE_STATE_HEADER_BYTES, bytes.size)
                } else {
                    bytes
                }
                raw.writeBytes(payload)
            }.isSuccess
            val loaded = prepared && runOnFrameThread {
                sessionLock.withLock {
                    session != 0L && bridge.loadState(session, raw.absolutePath) == 0
                }
            }
            raw.delete()
            if (loaded) {
                audioOutput?.flush()
                renderedFirstFrame = false
            }
            loaded
        } finally {
            applyWantedPause()
        }
    }

    /** Writes the EmuCoreR state container (magic + version + core payload). */
    private fun writeSaveStateFile(rawFile: File, target: File): Boolean {
        val payload = runCatching { rawFile.readBytes() }.getOrNull() ?: return false
        val staging = File(target.parentFile, ".${target.name}.tmp")
        return try {
            staging.outputStream().use { output ->
                val header = ByteArray(SAVE_STATE_HEADER_BYTES)
                for (index in 0 until 4) {
                    header[index] = (SAVE_STATE_MAGIC ushr (index * 8)).toByte()
                    header[4 + index] = (SAVE_STATE_VERSION ushr (index * 8)).toByte()
                }
                output.write(header)
                output.write(payload)
            }
            if (staging.renameTo(target)) {
                true
            } else {
                staging.delete()
                false
            }
        } catch (_: Exception) {
            staging.delete()
            false
        }
    }

    private fun readSaveStateMagic(bytes: ByteArray): Int {
        var value = 0
        for (index in 0 until 4) value = value or ((bytes[index].toInt() and 0xFF) shl (index * 8))
        return value
    }

    @Volatile private var lastCheatFilePath: String? = null

    fun loadCheats(path: String) {
        lastCheatFilePath = path
        // Without a game the core would keep them for the first frames of the next one, whichever that is.
        sessionLock.withLock { if (session != 0L) { val _ = runCatching { bridge.loadCheats(path) } } }
    }

    fun clearCheats() {
        lastCheatFilePath = null
        sessionLock.withLock { runCatching { bridge.clearCheats() } }
    }

    fun reloadCheats() {
        val path = lastCheatFilePath ?: return
        sessionLock.withLock { if (session != 0L) { val _ = runCatching { bridge.loadCheats(path) } } }
    }

    fun setMemoryCardPath(slot: Int, path: String?) {
        if (slot !in 0..1) return
        val _ = runCatching { bridge.setMemoryCardPath(slot, path) }
    }

    /** The next thing that happened to the file of a memory card, if any. */
    fun pollMemoryCardEvent(): String? =
        runCatching { bridge.pollMemoryCardEvent() }.getOrNull()

    fun setTextureReplacementsPathOverride(path: String?) {
        runCatching { bridge.setTextureReplacementsPathOverride(path?.takeIf(String::isNotBlank)) }
            .onFailure { Log.w(TAG, "Unable to set texture replacements path", it) }
    }

    fun setPadButtons(port: Int, buttons: Int): Boolean {
        if (port !in 0..1) return false
        pendingPadButtons.set(port, buttons and 0xFFFF)
        return true
    }

    fun setPadAnalog(port: Int, lx: Int, ly: Int, rx: Int, ry: Int): Boolean {
        if (port !in 0..1) return false
        val packed = lx.coerceIn(0, 255) or
            (ly.coerceIn(0, 255) shl 8) or
            (rx.coerceIn(0, 255) shl 16) or
            (ry.coerceIn(0, 255) shl 24)
        pendingPadAnalog.set(port, packed)
        return true
    }

    fun setPadAnalogMode(port: Int, enabled: Boolean): Boolean = sessionLock.withLock {
        if (session == 0L) return@withLock false
        bridge.setPadAnalogMode(session, port, enabled)
        true
    }

    /** Changes the mode between two frames, without making the caller wait for one. False without a session. */
    fun postPadAnalogMode(port: Int, enabled: Boolean): Boolean {
        if (session == 0L || worker?.isAlive != true) return false
        frameTasks.add(FrameTask({ setPadAnalogMode(port, enabled) }, CountDownLatch(1)))
        return true
    }

    /**
     * Whether the game drives the pad on [port] in analog mode; null without a session.
     *
     * The core publishes this and the rumble in atomics, so neither waits for the frame that is
     * being emulated: the frame worker holds [sessionLock] all through it.
     */
    fun isPadAnalogActive(port: Int): Boolean? {
        val handle = session
        if (handle == 0L || port !in 0..1) return null
        val state = bridge.getPadState(handle, port)
        if (state < 0) return null
        return (state and PAD_GAME_ANALOG_BIT) != 0
    }

    /** Strong/weak rumble latched by the core, as [strong, weak] in 0..1. */
    fun getPadRumble(port: Int): FloatArray? {
        val handle = session
        if (handle == 0L || port !in 0..1) return null
        val state = bridge.getPadState(handle, port)
        if (state < 0) return null
        return floatArrayOf(((state shr 8) and 0xFF) / 255f, (state and 0xFF) / 255f)
    }

    fun attachSurface(value: Surface, width: Int, height: Int): Boolean {
        surface = value
        surfaceWidth = width
        surfaceHeight = height
        return sessionLock.withLock {
            // Destroyed while this waited for a load or a save.
            if (surface !== value) return@withLock false
            surfaceLeft = false
            if (surfaceReserved && session != 0L) return@withLock true
            val attached = session == 0L || bridge.setSurface(session, value, activeCoreRenderer) == 0
            if (!attached)
                Log.e(TAG, "Failed to attach ${RendererDefaults.coreRendererName(activeCoreRenderer)} presentation surface")
            attached
        }
    }

    /** On the main thread, which can't wait for a big game that is being loaded: whoever has the lock detaches it then. */
    fun detachSurface() {
        surface = null
        surfaceLeft = true
        if (sessionLock.tryLock(SURFACE_DETACH_WAIT_MS, TimeUnit.MILLISECONDS)) {
            try {
                detachLeftSurfaceLocked()
            } finally {
                sessionLock.unlock()
            }
        } else {
            Log.w(TAG, "The presentation surface is detached later")
        }
        surfaceWidth = 0
        surfaceHeight = 0
        renderedFirstFrame = false
    }

    private fun detachLeftSurfaceLocked() {
        if (!surfaceLeft) return
        surfaceLeft = false
        if (surface == null && session != 0L && bridge.setSurface(session, null, activeCoreRenderer) != 0)
            Log.w(TAG, "Failed to detach presentation surface")
    }

    /**
     * While this is on, the running session gets no new Surface: one frame of the software renderer on it, as a paused
     * game draws it again, and neither Vulkan nor OpenGL can take it any more. The session started next has it.
     */
    fun reserveSurface(reserve: Boolean) = sessionLock.withLock {
        if (surfaceReserved == reserve) return@withLock
        surfaceReserved = reserve
        val value = surface
        // The renderer was not changed after all: what runs on goes on to the Surface it was not given.
        if (!reserve && value != null && session != 0L && bridge.setSurface(session, value, activeCoreRenderer) != 0)
            Log.e(TAG, "Failed to attach the reserved presentation surface")
    }

    /** The presentation Surface, or null while detached. */
    fun currentSurface(): Surface? = surface

    /** True when the running session is using the software renderer. */
    fun isActiveRendererSoftware(): Boolean = activeCoreRenderer == RendererDefaults.CORE_SOFTWARE

    fun displayRect(): FloatArray? {
        if (!renderedFirstFrame || surfaceWidth <= 0 || surfaceHeight <= 0) return null
        // The presenters letterbox using the core's display aspect ratio, which
        // can differ from the raw frame pixel aspect (pixel-aspect games,
        // widescreen overrides, hi-res modes). Ask them for the exact rect so
        // the side artwork never overlaps the emulated image.
        val presented = runCatching { bridge.getPresentRect() }
            .getOrNull()
            ?.takeIf { it.size >= 4 && it[2] > it[0] && it[3] > it[1] }
        if (presented != null) return presented
        val rect = fitRect(surfaceWidth, surfaceHeight, DEFAULT_FRAME_WIDTH, DEFAULT_FRAME_HEIGHT)
        return floatArrayOf(rect.left.toFloat(), rect.top.toFloat(), rect.right.toFloat(), rect.bottom.toFloat())
    }

    fun diagnostics(): String = sessionLock.withLock { bridge.getDiagnostics() }

    fun updateSetting(section: String, key: String, value: String): Boolean {
        if ((section == "EmuCoreR" || section == "EmuCore/GS") && key == "Renderer") {
            val renderer = value.toIntOrNull() ?: return false
            requestedRenderer = RendererDefaults.normalizeAndroidRenderer(renderer)
            settings["$section:$key"] = value
            return true
        }
        settings["$section:$key"] = value
        if (section == "EmuCore/GS" && key == "FrameLimitEnable") frameLimitEnabled = value.toBooleanStrictOrNull() ?: true
        if (section == "EmuCore/GS" && key == "TargetFps") manualFrameRate = value.toIntOrNull() ?: 0
        forwardCoreSetting(section, key, value)
        return true
    }

    /**
     * Translates the app's existing settings into the real ECR
     * core option keys and forwards them to the core at runtime. Options the
     * PS1 core does not understand are simply ignored.
     */
    private fun forwardCoreSetting(section: String, key: String, value: String) {
        val bool = value.toBooleanStrictOrNull()
        val target: Pair<String, String>? = when ("$section:$key") {
            "EmuCore/GS:filter" -> value.toIntOrNull()?.let {
                "ecr_GPU_TextureFilter" to textureFilterName(it)
            }
            "EmuCore:EnableFastBoot" -> bool?.let { "ecr_BIOS_PatchFastBoot" to it.toString() }
            "EmuCore:EnableWideScreenPatches" ->
                bool?.let {
                    displayAspectRatioPreference()?.let(::pushAspectRatio)
                    "ecr_GPU_WidescreenHack" to it.toString()
                }
            "InputSources:PadVibration" ->
                bool?.let { "ecr_Controller_EnableRumble" to it.toString() }
            "EmuCoreR/CPU:enableIcacheEmulation" ->
                bool?.let { "ecr_CPU_RecompilerICache" to it.toString() }
            "EmuCoreR/Audio:enableCddaAudio" ->
                bool?.let { "ecr_CDROM_MuteCDAudio" to (!it).toString() }
            "EmuCoreR/Display:Upscale" -> value.toFloatOrNull()?.let {
                "ecr_GPU_ResolutionScale" to Math.round(it).coerceIn(1, UPSCALE_MAX.toInt()).toString()
            }
            "EmuCoreR/Input:multitapMode" -> value.toIntOrNull()?.let {
                val modes = listOf("Disabled", "Port1Only", "Port2Only", "BothPorts")
                "ecr_ControllerPorts_MultitapMode" to modes[it.coerceIn(0, modes.lastIndex)]
            }
            "EmuCore/GS:LoadTextureReplacements" ->
                bool?.let { "ecr_TextureReplacements_EnableVRAMWriteReplacements" to it.toString() }
            "EmuCore/GS:PrecacheTextureReplacements" ->
                bool?.let { "ecr_TextureReplacements_PreloadTextures" to it.toString() }
            "EmuCoreR/Display:AspectRatio" -> value.toIntOrNull()?.let { type ->
                setDisplayAspectRatio(type)
                null
            }
            else -> null
        }
        target?.let { (coreKey, coreValue) -> bridge.nativeSetOption(coreKey, coreValue) }
        if (section == "EmuCore/GS" && (key == "ShaderChainEnabled" || key == "ShaderChainPreset")) {
            pushShaderEffect()
            pushShaderPreset()
        }
    }

    private fun textureFilterName(filter: Int): String = when (filter) {
        1 -> "Bilinear"
        2 -> "BilinearBinAlpha"
        else -> if (filter <= 0) "Nearest" else "xBR"
    }

    /** Only takes the numbers down: the emulation thread must not wait for text or for the files of the system. */
    private fun publishPerformanceMetrics(fps: Double, vps: Double, frames: Int, frameNanos: Long, output: NativeAudioOutput,
                                          coreLoadPercent: Double?, videoLoadPercent: Double?) {
        if (frames <= 0 || !performanceMetricsEnabled) return
        val targetFps = targetFrameRate(bridge.getFrameRate(session)).takeIf { it > 1.0 } ?: 59.94
        performanceSample = if (!detailedPerformanceMetrics) PerformanceSample(fps, vps, targetFps) else {
            val audioStats = output.stats()
            PerformanceSample(
                fps, vps, targetFps,
                PerformanceSample.Details(
                    rendererName = RendererDefaults.coreRendererName(activeCoreRenderer),
                    softwareRenderer = activeCoreRenderer == RendererDefaults.CORE_SOFTWARE,
                    frameMs = frameNanos / frames / 1_000_000.0,
                    frameSize = bridge.getFrameSize(session),
                    coreLoadPercent = coreLoadPercent ?: 0.0,
                    videoLoadPercent = videoLoadPercent,
                    audioRate = audioStats?.getOrNull(2),
                    audioQueue = audioStats?.getOrNull(4)
                )
            )
        }
    }

    /** The user's target rate, or else the one of the console. */
    private fun targetFrameRate(consoleRate: Double): Double =
        if (manualFrameRate in 20..120 && (slowSpeedsAllowed || manualFrameRate >= consoleRate)) manualFrameRate.toDouble()
        else consoleRate

    /** Sleeps until [deadlineNanos], and runs the frame tasks that arrive meanwhile. */
    private fun waitUntil(deadlineNanos: Long) {
        while (running && !paused) {
            drainFrameTasks()
            val remainingNanos = deadlineNanos - System.nanoTime()
            if (remainingNanos <= 0L) return
            if (Thread.interrupted()) throw InterruptedException()
            // Waking up takes a moment, so the last stretch is spent awake.
            if (remainingNanos > FRAME_PACING_SPIN_NANOS) {
                LockSupport.parkNanos(this, remainingNanos - FRAME_PACING_SPIN_NANOS)
            } else {
                Thread.yield()
            }
        }
    }

    private fun runLoop(output: NativeAudioOutput) {
        var metricsStartNanos = 0L
        var metricsFrames = 0
        var metricsStartPictures = 0
        var metricsFrameTotalNanos = 0L
        var metricsStartCpuNanos = 0L
        var metricsStartGpuCpuNanos = 0L
        val pacer = FramePacer(output)
        var hintTargetNanos = -1L
        var windowFrameRate = 0.0
        fun updatePerformanceHint(targetNanos: Long) {
            if (targetNanos == hintTargetNanos) return
            hintTargetNanos = targetNanos
            runCatching { bridge.setPerformanceHintTarget(targetNanos) }
                .onFailure { Log.w(TAG, "Performance hint target update failed", it) }
        }
        fun updateWindowFrameRate(frameRate: Double) {
            if (frameRate == windowFrameRate) return
            windowFrameRate = frameRate
            bridge.setWindowFrameRate(frameRate.toFloat())
        }
        var unlimitedFrames = 0
        try {
            while (running) {
                // Owns the thread-affine EGL context, so any queued save/load
                // task must wait until the hardware context is ready here.
                sessionLock.withLock { bridge.ensureHardwareContext() }
                drainFrameTasks()
                if (paused) {
                    updatePerformanceHint(0L)
                    updateWindowFrameRate(0.0)
                    pacer.reset()
                    sessionLock.withLock {
                        if (running && paused && session != 0L && bridge.redrawFrame(session)) renderedFirstFrame = true
                    }
                    Thread.sleep(8)
                    continue
                }
                // Frame limiting also keeps audio in sync; when the user turns
                // it off the emulator runs as fast as the host allows.
                // Rewinding has a speed of its own, with turbo too: without a limit it would be over at once.
                if (frameLimitEnabled || rewinding) {
                    val consoleRate = bridge.getFrameRate(session)
                    val frameRate = targetFrameRate(consoleRate)
                    updatePerformanceHint(performanceHintTargetNanos(frameLimitEnabled = true, frameRate = frameRate))
                    updateWindowFrameRate(frameRate)
                    if (bridge.isLoading(session)) {
                        // The display keeps its rate: loading is over in a moment.
                        pacer.reset()
                    } else if (frameRate > 1.0) {
                        waitUntil(pacer.scheduleFrame(
                            System.nanoTime(),
                            periodNanos = (1_000_000_000.0 / frameRate).toLong(),
                            // Rewinding is silent.
                            followAudio = !rewinding && abs(frameRate - consoleRate) < consoleRate * 0.01
                        ))
                    }
                } else {
                    pacer.reset()
                    updatePerformanceHint(0L)
                    updateWindowFrameRate(0.0)
                    // The pacer notices a lost output, but it isn't asked without a limit.
                    if (++unlimitedFrames >= AUDIO_CHECK_FRAMES) {
                        unlimitedFrames = 0
                        output.bufferedFrames()
                    }
                }
                val measureFrame = performanceMetricsEnabled
                val t0 = if (measureFrame) System.nanoTime() else 0L
                if (measureFrame && metricsStartNanos == 0L) {
                    metricsStartNanos = t0
                    metricsStartPictures = bridge.getGamePictureCount()
                    metricsStartCpuNanos = Debug.threadCpuTimeNanos()
                    metricsStartGpuCpuNanos = bridge.getGpuThreadCpuTimeNanos()
                }
                var skippedPausedFrame = false
                sessionLock.withLock {
                    detachLeftSurfaceLocked()
                    if (!running || session == 0L) null else if (paused) {
                        skippedPausedFrame = true
                        null
                    } else {
                        for (port in 0..1) {
                            val buttons = pendingPadButtons.getAndSet(port, -1)
                            if (buttons >= 0) bridge.setPadButtons(session, port, buttons)
                            val analog = pendingPadAnalog.get(port)
                            bridge.setPadAnalog(
                                session,
                                port,
                                analog and 0xFF,
                                (analog ushr 8) and 0xFF,
                                (analog ushr 16) and 0xFF,
                                (analog ushr 24) and 0xFF
                            )
                        }
                        val coreStartNanos = if (BuildConfig.DEBUG && !renderedFirstFrame) System.nanoTime() else 0L
                        bridge.runFrame(session)
                        if (!renderedFirstFrame) {
                            renderedFirstFrame = true
                            val startedAt = sessionStartedAtNanos
                            if (BuildConfig.DEBUG && startedAt != 0L) {
                                Log.i(TAG, String.format(Locale.US,
                                    "First emulated frame after %.1f ms (core %.1f ms)",
                                    (System.nanoTime() - startedAt) / 1_000_000.0,
                                    (System.nanoTime() - coreStartNanos) / 1_000_000.0))
                            }
                        }
                        true
                    }
                } ?: if (skippedPausedFrame) continue else break
                if (!measureFrame || !performanceMetricsEnabled) {
                    metricsStartNanos = 0L
                    metricsFrames = 0
                    metricsFrameTotalNanos = 0L
                    continue
                }
                val now = System.nanoTime()
                metricsFrames++
                metricsFrameTotalNanos += now - t0
                if (now - metricsStartNanos >= 1_000_000_000L) {
                    val elapsed = now - metricsStartNanos
                    val pictures = bridge.getGamePictureCount()
                    val fps = (pictures - metricsStartPictures) * 1_000_000_000.0 / elapsed
                    val vps = metricsFrames * 1_000_000_000.0 / elapsed
                    val cpuNow = Debug.threadCpuTimeNanos()
                    val gpuCpuNow = bridge.getGpuThreadCpuTimeNanos()
                    publishPerformanceMetrics(fps, vps, metricsFrames, metricsFrameTotalNanos,
                        output, threadLoadPercent(metricsStartCpuNanos, cpuNow, elapsed),
                        threadLoadPercent(metricsStartGpuCpuNanos, gpuCpuNow, elapsed))
                    metricsStartNanos = now
                    metricsStartPictures = pictures
                    metricsStartCpuNanos = cpuNow
                    metricsStartGpuCpuNanos = gpuCpuNow
                    metricsFrames = 0
                    metricsFrameTotalNanos = 0L
                }
            }
        } catch (error: InterruptedException) {
            if (running) reportFailure("Emulation worker was interrupted unexpectedly")
            Thread.currentThread().interrupt()
        } catch (error: Throwable) {
            Log.e(TAG, "Emulation frame loop stopped", error)
            reportFailure("Emulation frame loop stopped: ${error.javaClass.simpleName}: ${error.message.orEmpty()}")
        } finally {
            updatePerformanceHint(0L)
            updateWindowFrameRate(0.0)
            drainFrameTasks()
            running = false
        }
    }

    private fun reportFailure(detail: String) {
        if (_failure.compareAndSet(null, RuntimeFailure(detail))) Log.e(TAG, detail)
    }

    private class PreparedDisc(val path: String, val descriptor: ParcelFileDescriptor? = null,
                               val link: File? = null, val archive: String? = null) {
        fun close() {
            archive?.let { CoreRuntime.bridge.nativeUnmountArchive(it) }
            link?.let { val _ = runCatching { it.delete() } }
            descriptor?.let { val _ = runCatching { it.close() } }
        }
    }

    private fun adoptDisc(prepared: PreparedDisc) {
        releaseDiscDescriptor()
        discDescriptor = prepared.descriptor
        discLink = prepared.link
        discArchive = prepared.archive
        discPath = prepared.path
    }

    /**
     * The name under which the core can open a disc that is no file for it: one inside an archive or in a folder picked
     * through the system. Null if it is a file, or can't be read in place. It must be unmounted afterwards.
     */
    internal fun mountDisc(context: Context, gamePath: String): String? {
        if (discExtensionFor(context, gamePath) in ARCHIVE_EXTENSIONS) {
            val descriptor = runCatching {
                if (gamePath.startsWith("content://")) context.contentResolver.openFileDescriptor(Uri.parse(gamePath), "r")
                else ParcelFileDescriptor.open(File(gamePath), ParcelFileDescriptor.MODE_READ_ONLY)
            }.getOrNull() ?: return null
            return descriptor.use { bridge.nativeMountArchive(it.fd) }
        }
        return DiscFiles.open(context, gamePath)
            ?.use { bridge.nativeMountFiles(it.names.toTypedArray(), it.fds) }
    }

    private fun prepareDisc(gamePath: String): PreparedDisc? {
        val appContext = context
        val extension = discExtensionFor(gamePath)
        val mounted = appContext?.let { mountDisc(it, gamePath) }
        if (mounted != null) {
            // Earlier versions copied every game that was played, and nobody took the copies away.
            if (gamePath.startsWith("content://")) {
                val _ = File(appContext.cacheDir, "ecr-cue").deleteRecursively()
            }
            return PreparedDisc(mounted, archive = mounted)
        }
        if (extension in ARCHIVE_EXTENSIONS) return null
        if (!gamePath.startsWith("content://")) return PreparedDisc(gamePath)
        if (appContext != null) {
            val copies = File(appContext.cacheDir, "ecr-cue")
            CrashLogger.stage("disc copied", "its files can't be read in place")
            val directory = File(copies, "${gamePath.hashCode()}")
            // One disc is kept for the next start; more would fill the storage.
            copies.listFiles().orEmpty().filter { it != directory }.forEach { val _ = it.deleteRecursively() }
            if (discExtensionFor(gamePath) == "cue") {
                if (!DocumentPathResolver.isCuePrepared(gamePath)) {
                    val resolved = DocumentPathResolver.prepareGameLaunchPath(appContext, gamePath) ?: return null
                    if (!resolved.startsWith("content://")) return PreparedDisc(resolved)
                }
                return DocumentPathResolver.materializePreparedCue(gamePath, directory)?.let { PreparedDisc(it) }
            }
            // Single-file images (CHD/ISO/PBP/...) cannot be reopened through a
            // /proc/self/fd symlink under scoped storage, so stream them into
            // app-owned cache with their original extension first.
            DocumentPathResolver.materializeSingleFileDisc(appContext, gamePath, directory)?.let { imagePath ->
                return PreparedDisc(imagePath)
            }
        }
        val resolver = context?.contentResolver ?: return null
        val descriptor = runCatching {
            resolver.openFileDescriptor(Uri.parse(gamePath), "r")
        }.getOrNull() ?: return null
        // The core picks its disc container by file extension, so expose the
        // live SAF descriptor through a cache symlink that keeps the original
        // extension ("/proc/self/fd/N" alone would be rejected as unknown).
        val link = runCatching {
            val directory = File(appContext!!.cacheDir, "ecr-disc").apply { mkdirs() }
            File.createTempFile("disc-", ".$extension", directory)
        }.getOrNull()
        if (link != null && createDiscSymlink(link, descriptor.fd)) {
            return PreparedDisc(link.absolutePath, descriptor, link)
        }
        link?.delete()
        descriptor.close()
        return null
    }

    private fun discExtensionFor(gamePath: String): String = discExtensionFor(context, gamePath)

    private fun discExtensionFor(context: Context?, gamePath: String): String {
        val name = runCatching {
            context?.let { DocumentPathResolver.getDisplayName(it, gamePath) }
        }.getOrNull().orEmpty()
        return name.substringAfterLast('.', "").lowercase(Locale.ROOT)
            .takeIf { it.isNotBlank() && it.length <= 4 }
            ?: "bin"
    }

    private fun createDiscSymlink(link: File, fd: Int): Boolean = runCatching {
        link.parentFile?.mkdirs()
        if (link.exists()) link.delete()
        Os.symlink("/proc/self/fd/$fd", link.absolutePath)
        true
    }.getOrDefault(false)

    private fun releaseDiscDescriptor() {
        discPath = null
        discArchive?.let { bridge.nativeUnmountArchive(it) }
        discArchive = null
        discLink?.let { link -> val _ = runCatching { link.delete() } }
        discLink = null
        discDescriptor?.let { descriptor -> val _ = runCatching { descriptor.close() } }
        discDescriptor = null
    }

    fun hasDiscMedia(): Boolean = sessionLock.withLock {
        session != 0L && runCatching { bridge.hasDiscMedia(session) }.getOrDefault(false)
    }

    private fun resolveConfiguredBiosPath(): String? {
        findBiosInDirectory(settings["Folders:Bios"], settings["Filenames:BIOS"])
            ?.let { return it }

        val source = settings["EmuCoreR:BiosSource"]
        val appContext = context
        if (appContext != null && !source.isNullOrBlank()) {
            val prepared = DocumentPathResolver.prepareBiosSelection(appContext, source)
            findBiosInDirectory(prepared?.directoryPath, prepared?.fileName)?.let { return it }
        }

        return resolveLocalBiosPath(source)
    }

    private fun resolveLocalBiosPath(value: String?): String? {
        if (value.isNullOrBlank()) return null
        val selected = File(value)
        if (selected.isFile && selected.length() == BIOS_BYTES) return selected.absolutePath
        return findBiosInDirectory(selected.takeIf(File::isDirectory)?.absolutePath, null)
    }

    private fun findBiosInDirectory(directoryPath: String?, preferredFileName: String?): String? {
        if (directoryPath.isNullOrBlank()) return null
        val directory = File(directoryPath)
        if (!directory.isDirectory) return null

        if (!preferredFileName.isNullOrBlank()) {
            val preferred = File(directory, preferredFileName)
            if (preferred.isFile && preferred.length() == BIOS_BYTES) return preferred.absolutePath
        }

        return directory.listFiles()
            .orEmpty()
            .filter { it.isFile && it.length() == BIOS_BYTES }
            .sortedBy { it.name.lowercase() }
            .firstOrNull()
            ?.absolutePath
    }

    private fun isSupportedDiscPath(path: String): Boolean {
        val name = if (path.startsWith("content://")) {
            context?.let { DocumentPathResolver.getDisplayName(it, path) } ?: return false
        } else path
        val extension = name.substringAfterLast('.', "").lowercase(Locale.ROOT)
        return extension == "cue" || extension == "bin" || extension == "img" ||
            extension == "iso" || extension == "chd" || extension == "pbp" || extension == "m3u" ||
            extension == "ecm" || extension == "mds" || extension == "psf" ||
            extension == "exe" || extension == "psexe" || extension == "cpe" ||
            extension == "zip" || extension == "7z" || extension == "rar"
    }

    private fun fitRect(containerWidth: Int, containerHeight: Int, contentWidth: Int, contentHeight: Int): Rect {
        val scale = minOf(containerWidth.toFloat() / contentWidth, containerHeight.toFloat() / contentHeight)
        val width = (contentWidth * scale).toInt().coerceAtLeast(1)
        val height = (contentHeight * scale).toInt().coerceAtLeast(1)
        val left = (containerWidth - width) / 2
        val top = (containerHeight - height) / 2
        return Rect(left, top, left + width, top + height)
    }

    private const val BIOS_BYTES = 512L * 1024L
    private const val PAD_GAME_ANALOG_BIT = 1 shl 17
    private const val FRAME_PACING_SPIN_NANOS = 300_000L

    private const val AUTO_SAVE_SLOT = 0

    // App aspect-ratio preference values (mirrors the display settings UI).
    private const val ASPECT_RATIO_STRETCH = 0
    private const val ASPECT_RATIO_AUTO = 1
    private const val ASPECT_RATIO_4_3 = 2
    private const val ASPECT_RATIO_16_9 = 3
    private const val ASPECT_RATIO_CUSTOM = 4

    // Crop modes understood by the ECR core; anything else is silently
    // treated as Overscan, so invalid persisted values must be migrated.
    private val ECR_CROP_MODES = setOf("None", "Overscan", "Borders")
    private const val ECR_CROP_MODES_DEFAULT = "Overscan"

    // PGXP options whose core-side defaults (true) disagree with the curated
    // catalogue defaults (false) shown in the settings UI.
    private val PGXP_UI_DEFAULT_KEYS = listOf(
        "ecr_GPU_PGXPCulling",
        "ecr_GPU_PGXPTextureCorrection",
    )
}

/**
 * Target work duration for the ADPF hint session: one frame period at the rate
 * the frame loop paces to (the console's 59.94/50 Hz or the manual target), or
 * 0 for no session when nothing is paced (frame limit off, unknown rate).
 */
internal fun performanceHintTargetNanos(frameLimitEnabled: Boolean, frameRate: Double): Long {
    if (!frameLimitEnabled || frameRate.isNaN() || frameRate <= 1.0) return 0L
    return (1_000_000_000.0 / frameRate).toLong()
}
