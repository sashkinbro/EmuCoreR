
package com.sbro.emucorer.core

import android.content.Context
import android.util.Log
import android.view.Surface
import org.json.JSONArray
import java.io.File
import java.io.FileInputStream
import java.lang.ref.WeakReference
import androidx.core.net.toUri
import android.os.ParcelFileDescriptor
import org.json.JSONObject
import java.security.MessageDigest

object NativeApp {

    private const val TAG = "NativeApp"
    @JvmStatic
    val hasNativeTools: Boolean

    @JvmStatic
    val loadedCoreLibraryName: String

    @JvmStatic
    val hasNativeCore: Boolean

    private var contextRef: WeakReference<Context>? = null
    private var dataRootOverride: String? = null


    init {
        loadedCoreLibraryName = AndroidNativeCoreSelector.selectedLibraryName()
        hasNativeCore = runCatching { CoreRuntime.bridge.apiVersion() }
            .onFailure { Log.e(TAG, "Unable to load $loadedCoreLibraryName", it) }
            .isSuccess
        hasNativeTools = false
    }

    @Volatile private var currentGamePath: String = ""
    // The path the user actually launched, used to name save-state files so
    // the writer and every listing agree even when the core needs a prepared
    // (materialized) launch path.
    @Volatile private var saveStateIdentityPath: String? = null
    private val padButtons = intArrayOf(0xFFFF, 0xFFFF)
    private val derivedDpadButtons = intArrayOf(0xFFFF, 0xFFFF)
    private val padAnalogMode = booleanArrayOf(false, false)
    private val analogDpadOptionCache = arrayOfNulls<Boolean>(2)
    private val padAnalogHalfAxes = Array(2) { IntArray(8) }
    // Gamepads, the keyboard and the mouse keep their own active-low button masks and analog
    // half-axes. The effective pad state intersects the button masks and takes
    // the strongest analog value from every source, so releasing one physical
    // source can never clear a button another source is still holding.
    private val sourcePadButtons =
        Array(PAD_INPUT_SOURCE_COUNT) { intArrayOf(DPAD_ALL_RELEASED, DPAD_ALL_RELEASED) }
    private val sourcePadAnalogHalfAxes =
        Array(PAD_INPUT_SOURCE_COUNT) { Array(2) { IntArray(8) } }
    private var profilerActive = false
    private var hangTraceActive = false

    @JvmStatic fun reloadDataRoot(path: String) {
        dataRootOverride = path.takeIf(String::isNotBlank)
        val appContext = contextRef?.get() ?: return
        CoreRuntime.setSaveDirectory(
            EmulatorStorage.memoryCardsDir(appContext, dataRootOverride).absolutePath
        )
    }
    @JvmStatic fun setSaveStateIdentityPath(path: String?) {
        saveStateIdentityPath = path?.takeIf(String::isNotBlank)
    }
    @JvmStatic fun getGameTitle(path: String): String? {
        val fallback = if (path.startsWith("content://")) {
            contextRef?.get()?.let { DocumentPathResolver.getDisplayName(it, path) }
                ?.substringBeforeLast('.')
        } else {
            File(path).nameWithoutExtension
        }.orEmpty().takeIf(String::isNotBlank)
        val rawMetadata = runCatching {
            if (path.startsWith("content://")) {
                val appContext = contextRef?.get() ?: return@runCatching null
                // For a prepared CUE launch the BIN descriptor is already open;
                // metadata must be read from the BIN, not the tiny CUE text.
                val preparedCue = DocumentPathResolver.getPreparedCueLaunch(path)
                if (preparedCue != null && preparedCue.descriptors.isNotEmpty()) {
                    CoreRuntime.bridge.getDiscMetadataFd(
                        preparedCue.descriptors[0],
                        0L,
                        preparedCue.sizes.getOrElse(0) { 0L }
                    )
                } else {
                    appContext.contentResolver.openFileDescriptor(path.toUri(), "r")?.use { descriptor ->
                        CoreRuntime.bridge.getDiscMetadataFd(
                            descriptor.fd,
                            0L,
                            descriptor.statSize.coerceAtLeast(0L)
                        )
                    }
                }
            } else {
                CoreRuntime.bridge.getDiscMetadata(path)
            }
        }.onFailure { error ->
            Log.w(TAG, "Unable to read PS1 disc metadata: $path", error)
        }.getOrNull()
        val fields = rawMetadata?.split('\n', limit = 3).orEmpty()
        val serial = fields.getOrNull(1).orEmpty().trim()
        if (serial.isBlank()) return fallback
        return "${fallback.orEmpty()}|$serial|$serial"
    }
    @JvmStatic fun isBiosPath(path: String): Boolean = File(path).let { it.isFile && it.length() == BIOS_SIZE_BYTES }
    /** Takes ownership of [fd] and always closes it before returning. */
    @JvmStatic fun isBiosFd(fd: Int): Boolean = runCatching {
        ParcelFileDescriptor.adoptFd(fd).use { descriptor ->
            FileInputStream(descriptor.fileDescriptor).use { input ->
                var total = 0L
                val buffer = ByteArray(16 * 1024)
                while (true) {
                    val read = input.read(buffer)
                    if (read < 0) break
                    total += read
                    if (total > BIOS_SIZE_BYTES) break
                }
                total == BIOS_SIZE_BYTES
            }
        }
    }.getOrDefault(false)
    @JvmStatic fun setPerformanceMetricsEnabled(visible: Boolean, detailed: Boolean) {
        CoreRuntime.setPerformanceMetricsEnabled(visible, detailed)
    }
    @JvmStatic fun getPerformanceMetricsSnapshot(): String? = CoreRuntime.performanceMetricsSnapshot()
    @JvmStatic fun getDisplayDrawRect(): FloatArray? = CoreRuntime.displayRect()
    @JvmStatic fun getCoreName(): String? = runCatching {
        CoreRuntime.bridge.coreName()?.takeIf { it.isNotBlank() }
    }.getOrNull()
    @JvmStatic fun getCoreVersion(): String? = runCatching {
        val reported = CoreRuntime.bridge.coreVersion()?.takeIf { it.isNotBlank() }
        reported ?: run {
            val version = CoreRuntime.bridge.apiVersion()
            "${version ushr 16}.${(version ushr 8) and 0xFF}.${version and 0xFF}"
        }
    }.getOrNull()
    @JvmStatic fun setAudioOutputGain(volume: Int, muted: Boolean) =
        CoreRuntime.setAudioGain(volume, muted)
    @JvmStatic fun setAudioOutputLatencyMs(milliseconds: Int) = runCatching {
        CoreRuntime.bridge.setAudioOutputLatencyMs(milliseconds)
    }
    @JvmStatic fun setAudioLowLatency(enabled: Boolean) = runCatching {
        CoreRuntime.bridge.setAudioLowLatency(enabled)
    }
    @JvmStatic @Synchronized fun setPadButton(padIndex: Int, index: Int, range: Int, pressed: Boolean) {
        if (padIndex !in 0..1) return
        if (index == PAD_ANALOG_TOGGLE) {
            if (pressed) {
                val analog = !padAnalogMode[padIndex]
                if (CoreRuntime.postPadAnalogMode(padIndex, analog)) {
                    padAnalogMode[padIndex] = analog
                    if (analog && derivedDpadButtons[padIndex] != 0xFFFF) {
                        derivedDpadButtons[padIndex] = 0xFFFF
                        CoreRuntime.setPadButtons(padIndex, effectivePadButtons(padIndex))
                    }
                }
            }
            return
        }
        val halfAxis = analogHalfAxisIndex(index)
        if (halfAxis != null) {
            val value = if (pressed) range.coerceIn(0, 255) else 0
            // A stick sends all four directions for every move; mostly two of them stay at zero.
            if (padAnalogHalfAxes[padIndex][halfAxis] == value) return
            padAnalogHalfAxes[padIndex][halfAxis] = value
            dispatchPadAnalog(padIndex)
            return
        }
        val bit = ps1ButtonBit(index) ?: return
        padButtons[padIndex] = if (pressed) padButtons[padIndex] and (1 shl bit).inv()
        else padButtons[padIndex] or (1 shl bit)
        CoreRuntime.setPadButtons(padIndex, effectivePadButtons(padIndex))
    }
    @JvmStatic fun onHostKeyEvent(keyCode: Int, pressed: Boolean) {
        setPadButton(0, keyCode, 0, pressed)
    }
    @JvmStatic @Synchronized fun setPadButtonFromSource(
        padIndex: Int,
        index: Int,
        range: Int,
        pressed: Boolean,
        source: Int
    ) {
        if (source !in KeyboardMouseBindings.PAD_SOURCE_KEYBOARD..KeyboardMouseBindings.PAD_SOURCE_GAMEPAD) {
            setPadButton(padIndex, index, range, pressed)
            return
        }
        if (padIndex !in 0..1) return
        if (index == PAD_ANALOG_TOGGLE) {
            if (pressed) setPadButton(padIndex, index, range, pressed)
            return
        }
        val halfAxis = analogHalfAxisIndex(index)
        if (halfAxis != null) {
            val value = if (pressed) range.coerceIn(0, 255) else 0
            if (sourcePadAnalogHalfAxes[source][padIndex][halfAxis] == value) return
            sourcePadAnalogHalfAxes[source][padIndex][halfAxis] = value
            dispatchPadAnalog(padIndex)
            return
        }
        val bit = ps1ButtonBit(index) ?: return
        sourcePadButtons[source][padIndex] = PadInputMerge.applyButton(
            sourcePadButtons[source][padIndex],
            bit,
            pressed
        )
        CoreRuntime.setPadButtons(padIndex, effectivePadButtons(padIndex))
    }
    @JvmStatic @Synchronized fun resetPadStateFromSource(padIndex: Int, source: Int) {
        if (padIndex !in 0..1 || source !in 0 until PAD_INPUT_SOURCE_COUNT) return
        sourcePadButtons[source][padIndex] = DPAD_ALL_RELEASED
        sourcePadAnalogHalfAxes[source][padIndex].fill(0)
        dispatchPadAnalog(padIndex)
        CoreRuntime.setPadButtons(padIndex, effectivePadButtons(padIndex))
    }
    @JvmStatic fun resetKeyStatus() { resetPadState(0); resetPadState(1) }
    @JvmStatic @Synchronized fun resetPadState(padIndex: Int) {
        if (padIndex !in 0..1) return
        padButtons[padIndex] = DPAD_ALL_RELEASED
        derivedDpadButtons[padIndex] = DPAD_ALL_RELEASED
        padAnalogHalfAxes[padIndex].fill(0)
        for (source in 0 until PAD_INPUT_SOURCE_COUNT) {
            sourcePadButtons[source][padIndex] = DPAD_ALL_RELEASED
            sourcePadAnalogHalfAxes[source][padIndex].fill(0)
        }
        CoreRuntime.setPadButtons(padIndex, DPAD_ALL_RELEASED)
        CoreRuntime.setPadAnalog(padIndex, 128, 128, 128, 128)
    }

    @JvmStatic fun setPadAnalogMode(padIndex: Int, enabled: Boolean): Boolean {
        if (padIndex !in 0..1) return false
        val applied = CoreRuntime.setPadAnalogMode(padIndex, enabled)
        if (applied) {
            padAnalogMode[padIndex] = enabled
            if (enabled && derivedDpadButtons[padIndex] != 0xFFFF) {
                derivedDpadButtons[padIndex] = 0xFFFF
                CoreRuntime.setPadButtons(padIndex, effectivePadButtons(padIndex))
            }
        }
        return applied
    }
    @JvmStatic fun setAspectRatio(type: Int) { CoreRuntime.setDisplayAspectRatio(type) }
    @JvmStatic fun renderUpscalemultiplier(value: Float) { setSetting("EmuCoreR/Display", "Upscale", "float", value.toString()) }
    // The software renderer is a CPU rasterizer: the only real internal
    // resolution increase is the 2x "enhanced resolution" buffer.
    @JvmStatic fun getMaxUpscaleMultiplier(renderer: Int): Int =
        if (RendererDefaults.toCoreRenderer(renderer) == RendererDefaults.CORE_SOFTWARE) 1 else UPSCALE_MAX.toInt()
    @JvmStatic fun beginSettingsBatch() = Unit
    @JvmStatic fun endSettingsBatch() = Unit
    @JvmStatic fun setSetting(section: String, key: String, type: String, value: String): Boolean =
        CoreRuntime.updateSetting(section, key, value)
    @JvmStatic fun getSetting(section: String, key: String, type: String): String? = CoreRuntime.settings["$section:$key"]
    @JvmStatic fun setCoreOption(key: String, value: String) {
        invalidateAnalogDpadOptionCache(key, value)
        CoreRuntime.setCoreOption(key, value)
    }
    @JvmStatic fun getCoreOption(key: String): String? = CoreRuntime.coreOptionValue(key)
    @JvmStatic fun applyCoreOption(key: String, value: String) {
        invalidateAnalogDpadOptionCache(key, value)
        CoreRuntime.applyCoreOption(key, value)
    }
    @JvmStatic fun setFrameSkip(frames: Int) {
        val clamped = frames.coerceIn(0, 4)
        CoreRuntime.updateSetting("EmuCore/GS", "FrameSkip", clamped.toString())
        val _ = runCatching { CoreRuntime.bridge.setFrameSkip(clamped) }
    }
    @JvmStatic fun setDisplayCrop(crop: com.sbro.emucorer.data.DisplayCrop) {
        val value = crop.sanitized()
        val _ = runCatching {
            CoreRuntime.bridge.setDisplayCrop(value.left, value.top, value.right, value.bottom)
        }
    }
    @JvmStatic fun setFrameLimitEnabled(enabled: Boolean) =
        CoreRuntime.updateSetting("EmuCore/GS", "FrameLimitEnable", enabled.toString())
    @JvmStatic fun reloadPatches() = CoreRuntime.reloadCheats()
    @JvmStatic fun loadCheats(path: String) = CoreRuntime.loadCheats(path)
    @JvmStatic fun clearCheats() = CoreRuntime.clearCheats()
    @JvmStatic fun setMemoryCardPath(slot: Int, path: String?) = CoreRuntime.setMemoryCardPath(slot, path)
    @JvmStatic fun pollMemoryCardEvent(): String? = CoreRuntime.pollMemoryCardEvent()
    @JvmStatic fun setTextureReplacementsPathOverride(path: String?) =
        CoreRuntime.setTextureReplacementsPathOverride(path)
    @JvmStatic fun hasDiscMedia(): Boolean = CoreRuntime.hasDiscMedia()

    // RetroAchievements: every call degrades to a no-op when the bundled core
    // does not expose the rcheevos JNI surface.
    @JvmStatic fun achievementsSetEnabled(enabled: Boolean) =
        runCatching { CoreRuntime.bridge.achievementsSetEnabled(enabled) }
    /** See [NativeCoreBridge.achievementsHardcoreState]. */
    @JvmStatic fun achievementsHardcoreState(): Int =
        runCatching { CoreRuntime.bridge.achievementsHardcoreState() }.getOrDefault(0)
    @JvmStatic fun achievementsSetHardcore(enabled: Boolean) =
        runCatching { CoreRuntime.bridge.achievementsSetHardcore(enabled) }
    @JvmStatic fun achievementsSetUnofficial(enabled: Boolean) =
        runCatching { CoreRuntime.bridge.achievementsSetUnofficial(enabled) }
    @JvmStatic fun achievementsSetEncore(enabled: Boolean) =
        runCatching { CoreRuntime.bridge.achievementsSetEncore(enabled) }
    @JvmStatic fun achievementsLoginWithPassword(user: String, password: String): String? =
        runCatching { CoreRuntime.bridge.achievementsLoginWithPassword(user, password) }.getOrNull()
    @JvmStatic fun achievementsLoginWithToken(user: String, token: String): String? =
        runCatching { CoreRuntime.bridge.achievementsLoginWithToken(user, token) }.getOrNull()
    @JvmStatic fun achievementsLogout() =
        runCatching { CoreRuntime.bridge.achievementsLogout() }
    @JvmStatic fun achievementsLoadGame(path: String) =
        runCatching { CoreRuntime.bridge.achievementsLoadGame(path) }
    @JvmStatic fun achievementsUnloadGame() =
        runCatching { CoreRuntime.bridge.achievementsUnloadGame() }
    @JvmStatic fun achievementsPump() =
        runCatching { CoreRuntime.bridge.achievementsPump() }
    @JvmStatic fun achievementsStateJson(): String =
        runCatching { CoreRuntime.bridge.achievementsStateJson() }.getOrNull().orEmpty()
    @JvmStatic fun achievementsAchievementsJson(): String =
        runCatching { CoreRuntime.bridge.achievementsAchievementsJson() }.getOrNull().orEmpty()
    @JvmStatic fun achievementsPollEventsJson(): String =
        runCatching { CoreRuntime.bridge.achievementsPollEventsJson() }.getOrNull().orEmpty()
    @JvmStatic fun onNativeSurfaceCreated() = Unit
    @JvmStatic fun onNativeSurfaceChanged(surface: Surface, width: Int, height: Int): Boolean =
        CoreRuntime.attachSurface(surface, width, height)
    @JvmStatic fun onNativeSurfaceDestroyed() = CoreRuntime.detachSurface()
    @JvmStatic fun runVMThread(path: String): Boolean {
        currentGamePath = path
        return CoreRuntime.start(path, biosOnly = path.isBlank())
    }
    @JvmStatic fun restartRenderer(renderer: Int): Boolean = CoreRuntime.restartWithRenderer(renderer)
    @JvmStatic fun changeDisc(path: String): Boolean = CoreRuntime.changeDisc(path)
    @JvmStatic fun runJitExecutableMemorySmokeTest(): Boolean = runCatching {
        CoreRuntime.bridge.getDiagnostics().contains("\"jit_w_x_ok\": 1")
    }.getOrDefault(false)
    @JvmStatic fun pause() = CoreRuntime.pause()
    @JvmStatic fun resume() = CoreRuntime.resume()
    @JvmStatic fun shutdown() = CoreRuntime.shutdown()
    @JvmStatic fun hasValidVm(): Boolean = CoreRuntime.isRunning()
    /** Ownership remains after a worker failure until explicit shutdown completes. */
    @JvmStatic fun hasOwnedVm(): Boolean = CoreRuntime.hasSession()
    val runtimeFailure get() = CoreRuntime.failure
    private fun saveStatePathSource(): String =
        saveStateIdentityPath?.takeIf(String::isNotBlank) ?: currentGamePath

    @JvmStatic fun saveStateToSlot(slot: Int): Boolean =
        getSaveStatePathForFile(saveStatePathSource(), slot)?.let(CoreRuntime::saveState) == true

    @JvmStatic fun loadStateFromSlot(slot: Int): Boolean {
        val identityPath = getSaveStatePathForFile(saveStatePathSource(), slot)
        if (identityPath != null && File(identityPath).exists()) {
            return CoreRuntime.loadState(identityPath)
        }

        // Keep saves written with the prepared launch path (before the identity
        // split was fixed) loadable through the legacy name.
        val legacyPath = getSaveStatePathForFile(currentGamePath, slot)
        if (legacyPath != null && legacyPath != identityPath && File(legacyPath).exists()) {
            return CoreRuntime.loadState(legacyPath)
        }

        return identityPath?.let(CoreRuntime::loadState) == true
    }

    @JvmStatic fun getSaveStatePathForFile(path: String, slot: Int): String? {
        if (path.isBlank()) return null
        val context = getContext() ?: return null
        val directory = EmulatorStorage.saveStatesDir(context, dataRootOverride)
        val identity = extractPs1Serial(path) ?: path.sha256().take(16).uppercase()
        return File(directory, "$identity.${slot.coerceIn(0, 99).toString().padStart(2, '0')}.rstate").absolutePath
    }
    @JvmStatic fun getCurrentSaveStatePath(slot: Int): String? =
        getSaveStatePathForFile(saveStatePathSource(), slot)
    @JvmStatic fun listMemoryCards(): String? {
        val context = getContext() ?: return "[]"
        val directory = EmulatorStorage.memoryCardsDir(context, dataRootOverride).apply { mkdirs() }
        return JSONArray().apply {
            directory.listFiles().orEmpty().filter(File::isFile).forEach { file ->
                put(JSONObject()
                    .put("name", file.name)
                    .put("path", file.absolutePath)
                    .put("modifiedTime", file.lastModified())
                    .put("type", 1)
                    .put("fileType", if (file.length() == PS1_MEMORY_CARD_SIZE_BYTES) 1 else 0)
                    .put("sizeBytes", file.length())
                    .put("formatted", file.length() == PS1_MEMORY_CARD_SIZE_BYTES))
            }
        }.toString()
    }
    @JvmStatic fun createMemoryCard(name: String, type: Int, fileType: Int): Boolean {
        if (type != 1) return false
        val context = getContext() ?: return false
        val file = File(EmulatorStorage.memoryCardsDir(context, dataRootOverride), name)
        if (file.exists()) return false
        return runCatching {
            file.parentFile?.mkdirs()
            CoreRuntime.bridge.createMemoryCard(file.absolutePath) == 0
        }.getOrDefault(false)
    }
    @JvmStatic fun startJitProfiler() { profilerActive = true }
    @JvmStatic fun stopJitProfiler() { profilerActive = false }
    @JvmStatic fun isJitProfilerActive(): Boolean = profilerActive
    @JvmStatic fun startHangTrace() { hangTraceActive = true }
    @JvmStatic fun stopHangTrace() { hangTraceActive = false }
    @JvmStatic fun isHangTraceActive(): Boolean = hangTraceActive

    @JvmStatic
    fun parseMemoryCardList(raw: String?): List<NativeMemoryCardInfo> {
        if (raw.isNullOrBlank()) return emptyList()
        return runCatching {
            val array = JSONArray(raw)
            buildList {
                for (index in 0 until array.length()) {
                    val item = array.optJSONObject(index) ?: continue
                    add(
                        NativeMemoryCardInfo(
                            name = item.optString("name"),
                            path = item.optString("path"),
                            modifiedTime = item.optLong("modifiedTime"),
                            type = item.optInt("type"),
                            fileType = item.optInt("fileType"),
                            sizeBytes = item.optLong("sizeBytes"),
                            formatted = item.optBoolean("formatted")
                        )
                    )
                }
            }
        }.getOrDefault(emptyList())
    }

    @JvmStatic
    fun initializeOnce(context: Context) {
        contextRef = WeakReference(context.applicationContext)
        val dataRoot = resolveDataRoot(context.applicationContext)
        dataRootOverride = dataRoot
        prepareNativeDataRoot(File(dataRoot))
        CoreRuntime.initialize(context.applicationContext)
    }

    @JvmStatic
    fun getContext(): Context? = contextRef?.get()

    @JvmStatic
    fun onPadVibration(index: Int, largeMotor: Float, smallMotor: Float) {
        GamepadManager.onPadVibration(index, largeMotor, smallMotor)
    }

    @JvmStatic
    fun isPadAnalogActive(index: Int): Boolean? {
        if (!hasNativeCore) return null
        return runCatching { CoreRuntime.isPadAnalogActive(index) }.getOrNull()
    }

    @JvmStatic
    fun getPadRumble(index: Int): FloatArray? {
        if (!hasNativeCore) return null
        return runCatching { CoreRuntime.getPadRumble(index) }.getOrNull()
    }

    @JvmStatic
    fun setCrashContextString(key: String, value: String?) {
        CrashLogger.logContext(key, value)
    }

    @JvmStatic
    fun setCrashContextInt(key: String, value: Int) {
        CrashLogger.logContext(key, value)
    }

    @JvmStatic
    fun setCrashContextBool(key: String, value: Boolean) {
        CrashLogger.logContext(key, value)
    }

    @JvmStatic
    fun logCrashBreadcrumb(message: String) {
        Log.i(TAG, message)
        // Release builds need this trail too: it is the only record of how far a
        // launch got when the process is killed natively or by the OOM killer.
        CrashLogger.stage("Native", message)
    }

    /** Root directory that stores native core data such as caches, settings and memory cards. */
    @JvmStatic
    fun dataRoot(context: Context): File = File(resolveDataRoot(context.applicationContext))

    private fun resolveDataRoot(context: Context): String {
        val override = dataRootOverride
        if (!override.isNullOrBlank()) {
            val dir = File(override)
            if (prepareNativeDataRoot(dir)) {
                return dir.absolutePath
            }
            Log.w(TAG, "Configured data root is not writable, falling back to app internal files: $override")
        }

        val external = context.getExternalFilesDir(null)
        if (external != null && prepareNativeDataRoot(external)) {
            return external.absolutePath
        }

        val internal = context.filesDir
        prepareNativeDataRoot(internal)
        return internal.absolutePath
    }

    private fun prepareNativeDataRoot(root: File): Boolean {
        return runCatching {
            if (!root.exists() && !root.mkdirs()) {
                return@runCatching false
            }

            val requiredDirectories = arrayOf(
                File(root, "cache"),
                File(root, "resources"),
                File(root, "inis"),
                File(root, "sstates"),
                File(root, "memcards")
            )
            requiredDirectories.forEach { dir ->
                if (!dir.exists() && !dir.mkdirs()) {
                    return@runCatching false
                }
            }

            val probe = File(root, ".native-write-probe")
            probe.writeText("ok")
            probe.delete()
            true
        }.getOrElse { error ->
            Log.w(TAG, "Native data root is not writable: ${root.absolutePath}", error)
            false
        }
    }

    private fun ps1ButtonBit(index: Int): Int? = when (index) {
        109 -> 0  // Select
        106 -> 1  // L3
        107 -> 2  // R3
        108 -> 3  // Start
        19 -> 4   // Up
        22 -> 5   // Right
        20 -> 6   // Down
        21 -> 7   // Left
        104 -> 8  // L2
        105 -> 9  // R2
        102 -> 10 // L1
        103 -> 11 // R1
        100 -> 12 // Triangle
        97 -> 13  // Circle
        96 -> 14  // Cross
        99 -> 15  // Square
        else -> null
    }

    private fun analogHalfAxisIndex(index: Int): Int? = when (index) {
        110 -> 0 // Left stick up
        111 -> 1 // Left stick right
        112 -> 2 // Left stick down
        113 -> 3 // Left stick left
        120 -> 4 // Right stick up
        121 -> 5 // Right stick right
        122 -> 6 // Right stick down
        123 -> 7 // Right stick left
        else -> null
    }

    private fun mergeHalfAxes(negative: Int, positive: Int): Int {
        val delta = positive - negative
        return if (delta >= 0) 128 + ((delta * 127 + 127) / 255)
        else 128 - (((-delta) * 128 + 127) / 255)
    }

    /** Only for [dispatchPadAnalog], whose callers hold the lock. */
    private val mergedHalfAxes = IntArray(8)

    private fun dispatchPadAnalog(padIndex: Int) {
        val axes = mergedHalfAxes
        for (halfAxis in axes.indices) {
            axes[halfAxis] = PadInputMerge.strongestHalfAxis(
                padAnalogHalfAxes[padIndex][halfAxis],
                sourcePadAnalogHalfAxes,
                padIndex,
                halfAxis
            )
        }
        val lx = mergeHalfAxes(axes[3], axes[1])
        val ly = mergeHalfAxes(axes[0], axes[2])
        val rx = mergeHalfAxes(axes[7], axes[5])
        val ry = mergeHalfAxes(axes[4], axes[6])
        CoreRuntime.setPadAnalog(padIndex, lx, ly, rx, ry)
        updateDerivedDpadButtons(padIndex, lx, ly)
    }

    /**
     * Mirrors the ECR "Use Analog Sticks for D-Pad in Digital Mode"
     * option in the frontend input layer. The core option only applies to an
     * emulated DualShock in digital mode, while the app attaches a plain
     * digital pad unless analog mode is requested, so the left stick needs to
     * drive the D-pad buttons here for the setting to have any effect.
     */
    private fun updateDerivedDpadButtons(padIndex: Int, lx: Int, ly: Int) {
        var derived = DPAD_ALL_RELEASED
        if (isAnalogDpadInDigitalModeEnabled(padIndex)) {
            when {
                ly < 128 - ANALOG_DPAD_THRESHOLD -> derived = derived and (1 shl PS1_BUTTON_UP).inv()
                ly > 128 + ANALOG_DPAD_THRESHOLD -> derived = derived and (1 shl PS1_BUTTON_DOWN).inv()
            }
            when {
                lx < 128 - ANALOG_DPAD_THRESHOLD -> derived = derived and (1 shl PS1_BUTTON_LEFT).inv()
                lx > 128 + ANALOG_DPAD_THRESHOLD -> derived = derived and (1 shl PS1_BUTTON_RIGHT).inv()
            }
        }
        if (derivedDpadButtons[padIndex] != derived) {
            derivedDpadButtons[padIndex] = derived
            CoreRuntime.setPadButtons(padIndex, effectivePadButtons(padIndex))
        }
    }

    private fun effectivePadButtons(padIndex: Int): Int =
        PadInputMerge.effectiveButtons(
            padButtons[padIndex],
            derivedDpadButtons[padIndex],
            sourcePadButtons,
            padIndex
        )

    private fun isAnalogDpadInDigitalModeEnabled(padIndex: Int): Boolean {
        if (padAnalogMode[padIndex]) return false
        analogDpadOptionCache[padIndex]?.let { return it }
        val key = "ecr_Controller${padIndex + 1}_AnalogDPadInDigitalMode"
        val enabled = CoreRuntime.coreOptionValue(key)?.toBooleanStrictOrNull() ?: true
        analogDpadOptionCache[padIndex] = enabled
        return enabled
    }

    private fun invalidateAnalogDpadOptionCache(key: String, value: String) {
        val normalized = EcrOptions.normalizeOptionKey(key)
        for (index in 0..1) {
            if (normalized == "ecr_Controller${index + 1}_AnalogDPadInDigitalMode") {
                analogDpadOptionCache[index] = value.toBooleanStrictOrNull()
            }
        }
    }

    private fun extractPs1Serial(value: String): String? {
        val normalized = value.uppercase()
        val separated = Regex("\\b(SC[ESPK]|SL[UESPJ]|PBPX|PCPX|SIPS)[-_ .]?(\\d{3})[-_ .]?(\\d{2})\\b")
        val compact = Regex("\\b(SC[ESPK]|SL[UESPJ]|PBPX|PCPX|SIPS)[-_ .]?(\\d{5})\\b")
        return separated.find(normalized)?.let { match ->
            "${match.groupValues[1]}-${match.groupValues[2]}${match.groupValues[3]}"
        } ?: compact.find(normalized)?.let { match ->
            "${match.groupValues[1]}-${match.groupValues[2]}"
        }
    }

    private fun String.sha256(): String = MessageDigest.getInstance("SHA-256")
        .digest(toByteArray())
        .joinToString("") { byte -> "%02x".format(byte) }

    private const val BIOS_SIZE_BYTES = 512L * 1024L
    private const val PAD_ANALOG_TOGGLE = 125
    private const val PAD_INPUT_SOURCE_COUNT = 4
    private const val PS1_MEMORY_CARD_SIZE_BYTES = 128L * 1024L
    private const val DPAD_ALL_RELEASED = 0xFFFF
    private const val ANALOG_DPAD_THRESHOLD = 64
    private const val PS1_BUTTON_UP = 4
    private const val PS1_BUTTON_RIGHT = 5
    private const val PS1_BUTTON_DOWN = 6
    private const val PS1_BUTTON_LEFT = 7
}

data class NativeMemoryCardInfo(
    val name: String,
    val path: String,
    val modifiedTime: Long,
    val type: Int,
    val fileType: Int,
    val sizeBytes: Long,
    val formatted: Boolean
)
