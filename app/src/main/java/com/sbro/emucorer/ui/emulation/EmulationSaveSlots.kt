// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import android.content.Context
import com.sbro.emucorer.core.EmulatorStorage
import com.sbro.emucorer.core.NativeApp
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.SaveStateRepository
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File
import java.util.Locale
import kotlin.time.Duration.Companion.milliseconds

/** One saved state as the menu shows it; [modified] is 0 when there is none. */
internal data class SaveSlotInfo(val slot: Int, val modified: Long = 0L, val previewPath: String? = null) {
    val exists: Boolean get() = modified > 0L
}

/** The chosen slot and the automatic save. Compare [current]'s slot with the chosen one: it may still be loading. */
internal data class SaveSlots(
    val current: SaveSlotInfo = SaveSlotInfo(1),
    val automatic: SaveSlotInfo = SaveSlotInfo(AUTO_SAVE_SLOT)
)

internal const val AUTO_SAVE_SLOT = 0
internal const val LAST_SAVE_SLOT = 10

/** The save-state files of the running game. Everything here that touches files runs in the background. */
internal class EmulationSaveSlots(
    private val context: Context,
    private val preferences: AppPreferences,
    private val scope: CoroutineScope,
    private val game: () -> PlayedGame
) {
    private val repository = SaveStateRepository(context)
    private val _state = MutableStateFlow(SaveSlots())
    val state: StateFlow<SaveSlots> = _state.asStateFlow()
    private var refreshJob: Job? = null

    /** Looks at the files again: times first, pictures when they are ready. */
    @Synchronized
    fun refresh(slot: Int) {
        refreshJob?.cancel()
        refreshJob = scope.launch(Dispatchers.IO) {
            val currentFile = file(slot)?.takeIf(File::exists)
            val automaticFile = file(AUTO_SAVE_SLOT)?.takeIf(File::exists)
            ensureActive()
            val known = _state.value
            fun info(slot: Int, file: File?, before: SaveSlotInfo): SaveSlotInfo {
                val modified = file?.lastModified() ?: 0L
                // The picture of the same file stays while it is looked up again.
                val same = before.slot == slot && before.modified == modified
                return SaveSlotInfo(slot, modified, before.previewPath.takeIf { same })
            }
            val slots = SaveSlots(info(slot, currentFile, known.current), info(AUTO_SAVE_SLOT, automaticFile, known.automatic))
            _state.value = slots
            val currentPreview = currentFile?.let(::preview)
            ensureActive()
            val automaticPreview = automaticFile?.let(::preview)
            ensureActive()
            _state.value = SaveSlots(
                slots.current.copy(previewPath = currentPreview),
                slots.automatic.copy(previewPath = automaticPreview)
            )
        }
    }

    @Synchronized
    fun clear() {
        refreshJob?.cancel()
        _state.value = SaveSlots()
    }

    /** Every manual slot, for the gallery on the second display. */
    suspend fun all(): List<CompanionSaveSlot> = withContext(Dispatchers.IO) {
        if (game().path == null) return@withContext emptyList()
        (1..LAST_SAVE_SLOT).map { slot ->
            val file = file(slot)?.takeIf(File::exists)
            CompanionSaveSlot(slot = slot, modified = file?.lastModified() ?: 0L, previewPath = file?.let(::preview))
        }
    }

    fun lastModified(slot: Int): Long = file(slot)?.takeIf(File::exists)?.lastModified() ?: 0L

    /** Waits until the core has written the slot; false if it never did. */
    suspend fun awaitWrite(slot: Int, previousModified: Long): Boolean {
        repeat(40) {
            val modified = lastModified(slot)
            if (modified > 0L && modified != previousModified) return true
            delay(250.milliseconds)
        }
        return file(slot)?.exists() == true
    }

    private fun preview(file: File): String? = runCatching { repository.getPreviewImagePath(file) }.getOrNull()

    private fun file(slot: Int): File? {
        val game = game()
        val path = game.path?.takeIf(String::isNotBlank) ?: return null
        // The identity path is what the core writes; a file named by the serial may come from elsewhere.
        val identity = nativePath { NativeApp.getCurrentSaveStatePath(slot) }
        if (identity?.exists() == true) return identity
        val byPath = nativePath { NativeApp.getSaveStatePathForFile(path, slot) }
        if (byPath?.exists() == true) return byPath
        return newestBySerial(game.serial, slot) ?: byPath ?: identity
    }

    private inline fun nativePath(path: () -> String?): File? =
        runCatching(path).getOrNull()?.takeIf(String::isNotBlank)?.let(::File)

    private fun newestBySerial(serial: String, slot: Int): File? {
        val wanted = saveSerialKey(serial) ?: return null
        return EmulatorStorage.saveStatesDir(context, preferences.getEmulatorDataPathSync())
            .listFiles { file -> file.isFile }
            .orEmpty()
            .filter { file ->
                val name = SAVE_STATE_NAME.matchEntire(file.name)
                name != null && name.groupValues[2].toInt() == slot && saveSerialKey(name.groupValues[1]) == wanted
            }
            .maxByOrNull(File::lastModified)
    }
}

private val SAVE_STATE_NAME = Regex("""^(.+?)\.(\d{2})\.rstate$""")
private val SPLIT_SERIAL = Regex("([A-Z]{4})[^A-Z0-9]*([0-9]{3})[^A-Z0-9]*([0-9]{2})")
private val COMPACT_SERIAL = Regex("([A-Z]{4})[^A-Z0-9]*([0-9]{5})")
private val NOT_IN_SERIAL = Regex("[^A-Z0-9_-]")

/** The same key for SLUS_005.94, SLUS-00594 and SLUS00594. */
internal fun saveSerialKey(text: String): String? {
    val clean = text.trim().uppercase(Locale.ROOT)
    SPLIT_SERIAL.find(clean)?.let { return "${it.groupValues[1]}-${it.groupValues[2]}${it.groupValues[3]}" }
    COMPACT_SERIAL.find(clean)?.let { return "${it.groupValues[1]}-${it.groupValues[2]}" }
    return clean.replace(NOT_IN_SERIAL, "").takeIf(String::isNotBlank)
}
