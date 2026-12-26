// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.data

import android.content.Context
import android.net.Uri
import android.util.Log
import com.sbro.emucorer.core.BackupSessionGate
import com.sbro.emucorer.core.EmulatorStorage
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.InputStream
import java.io.OutputStream
import java.util.zip.ZipEntry
import java.util.zip.ZipInputStream
import java.util.zip.ZipOutputStream
import kotlinx.coroutines.flow.first

class SettingsBackupRepository(
    private val context: Context,
    private val preferences: AppPreferences,
    private val perGameSettingsRepository: PerGameSettingsRepository,
    private val cheatRepository: CheatRepository
) {
    private val homeBackgroundRepository = HomeBackgroundRepository(context)
    private val customFontRepository = CustomFontRepository(context)
    private val uiSoundRepository = UiSoundRepository(context)

    suspend fun backup(destination: Uri, includeSaveStates: Boolean = false): Boolean {
        return runCatching {
            val output = context.contentResolver.openOutputStream(destination) ?: return@runCatching false
            // Neither a card nor a state may change while it is copied.
            output.use { BackupSessionGate.whileStopped { writeBackup(it, includeSaveStates) } }
            true
        }.onFailure { error ->
            Log.e(TAG, "Unable to export settings backup", error)
        }.getOrDefault(false)
    }

    suspend fun restore(source: Uri): Boolean {
        return runCatching {
            val input = context.contentResolver.openInputStream(source) ?: return@runCatching false
            input.use { BackupSessionGate.whileStopped { restoreBackup(it) } }
            true
        }.onFailure { error ->
            Log.e(TAG, "Unable to restore settings backup", error)
        }.getOrDefault(false)
    }

    internal suspend fun writeBackup(output: OutputStream, includeSaveStates: Boolean = false) {
        ZipOutputStream(output).use { zip ->
            zip.writeJsonEntry("settings.json", preferences.exportJson())
            zip.writeJsonEntry("per-game-settings.json", perGameSettingsRepository.exportJson())
            zip.writeJsonEntry("cheats.json", cheatRepository.exportJson())
            zip.writeJsonEntry(INPUT_REMAP_ENTRY, InputRemapRepository(context).exportJson())
            zip.writeJsonEntry(CORE_OPTIONS_ENTRY, com.sbro.emucorer.core.EcrOptions.exportJson(context))
            zip.writeFlatDirectory(
                "cheat-files",
                EmulatorStorage.importedCheatsDir(context),
                ::isCheatFile
            )
            zip.writeDirectory("memory-cards", memoryCardsDir())
            if (includeSaveStates) {
                zip.writeFlatDirectory("save-states", saveStatesDir(), ::isQuickSaveState)
            }
            val activeBackgroundType = preferences.homeBackgroundType.first()
            homeBackgroundRepository.existingFile(activeBackgroundType)?.let { file ->
                zip.writeFileEntry(
                    "customization/home-background.${activeBackgroundType.backupExtension}",
                    file
                )
            }
            customFontRepository.installedFile()?.let { file ->
                zip.writeFileEntry(CustomFontRepository.BACKUP_ENTRY, file)
            }
            UiSoundKind.entries.forEach { kind ->
                uiSoundRepository.installedFile(kind)?.let { file ->
                    zip.writeFileEntry(UiSoundRepository.backupEntry(kind), file)
                }
            }
        }
    }

    /** Unpacks the whole archive first: a damaged one must not change anything the player has. */
    internal suspend fun restoreBackup(input: InputStream) {
        val staging = File(context.cacheDir, "settings-restore")
        staging.deleteRecursively()
        try {
            val archive = unpack(input, staging)
            // Without this entry it is some other file, which must not reset the custom sounds below.
            requireNotNull(archive.json["settings.json"]) { "Not a settings backup" }
            restoreUnpacked(archive)
        } finally {
            staging.deleteRecursively()
        }
    }

    private class UnpackedBackup {
        val json = mutableMapOf<String, JSONObject>()
        val sounds = mutableMapOf<UiSoundKind, File>()
        var font: File? = null
        var background: Pair<HomeBackgroundType, File>? = null
        val cards = linkedMapOf<String, File>()
        val states = linkedMapOf<String, File>()
        val cheats = linkedMapOf<String, File>()
        private var staged = 0

        fun nextFile(directory: File): File = File(directory, (staged++).toString())
    }

    private fun unpack(input: InputStream, staging: File): UnpackedBackup {
        check(staging.mkdirs()) { "No room for the backup" }
        val archive = UnpackedBackup()
        ZipInputStream(input).use { zip ->
            fun stage(): File = archive.nextFile(staging).also { file ->
                file.outputStream().use { zip.copyTo(it) }
            }
            generateSequence { zip.nextEntry }.forEach { entry ->
                val name = entry.name
                val sound = UiSoundRepository.kindForBackupEntry(name)
                val background = name.toBackgroundBackupType()
                when {
                    entry.isDirectory -> Unit
                    name in JSON_ENTRIES -> archive.json[name] = JSONObject(zip.readBytes().decodeToString())
                    name == CustomFontRepository.BACKUP_ENTRY -> archive.font = stage()
                    sound != null -> archive.sounds[sound] = stage()
                    background != null -> archive.background = background to stage()
                    name.startsWith("memory-cards/") -> {
                        val relative = name.removePrefix("memory-cards/")
                        val root = memoryCardsDir().canonicalFile
                        require(File(root, relative).canonicalFile.path.startsWith(root.path + File.separator)) {
                            "Invalid memory-card backup path"
                        }
                        archive.cards[relative] = stage()
                    }
                    name.startsWith("save-states/") -> {
                        val relative = name.removePrefix("save-states/")
                        require(relative == File(relative).name && isQuickSaveState(File(relative))) {
                            "Invalid save-state backup path"
                        }
                        archive.states[relative] = stage()
                    }
                    name.startsWith("cheat-files/") -> {
                        val relative = name.removePrefix("cheat-files/")
                        require(relative == File(relative).name && isCheatFile(File(relative))) {
                            "Invalid cheat backup path"
                        }
                        archive.cheats[relative] = stage()
                    }
                }
                zip.closeEntry()
            }
        }
        return archive
    }

    private suspend fun restoreUnpacked(archive: UnpackedBackup) {
        val restoredUiSounds = mutableSetOf<UiSoundKind>()
        archive.json["settings.json"]?.let { preferences.importJson(keepReachablePaths(it, preferences.exportJson())) }
        archive.json["per-game-settings.json"]?.let { perGameSettingsRepository.importJson(it) }
        archive.json["cheats.json"]?.let { cheatRepository.importJson(it) }
        archive.json[INPUT_REMAP_ENTRY]?.let { InputRemapRepository(context).importJson(it) }
        archive.json[CORE_OPTIONS_ENTRY]?.let { preferences.importCoreOptions(it) }

        archive.cards.forEach { (relative, staged) ->
            if (staged.length() == PS1_MEMORY_CARD_SIZE_BYTES || !relative.isSupportedMemoryCardName()) {
                staged.publishTo(File(memoryCardsDir(), relative))
            } else {
                Log.w(TAG, "Skipping a memory card of ${staged.length()} bytes")
            }
        }
        archive.states.forEach { (name, staged) -> staged.publishTo(File(saveStatesDir(), name)) }
        val cheatsDir = EmulatorStorage.importedCheatsDir(context)
        archive.cheats.forEach { (name, staged) -> staged.publishTo(File(cheatsDir, name)) }

        archive.sounds.forEach { (kind, staged) ->
            // A bad sound must not abort the whole restore; reconcile below falls back to the
            // default sound for that kind.
            staged.inputStream().use { uiSoundRepository.restoreFromBackup(kind, it) }
                .onSuccess { restoredUiSounds += kind }
                .onFailure { Log.w(TAG, "Skipping an invalid sound", it) }
        }
        archive.background?.let { (type, staged) ->
            staged.inputStream().use { homeBackgroundRepository.restoreFromBackup(type, it) }.getOrThrow()
        }
        archive.font?.let { staged ->
            val _ = staged.inputStream().use { customFontRepository.restoreFromBackup(it) }.getOrThrow()
        }

        // A restored settings.json may name a custom sound whose file is not in the archive.
        // Settings are imported before files, so reconcile: no file means the built-in default.
        val restoredSounds = preferences.uiSoundSettings.first()
        UiSoundKind.entries.forEach { kind ->
            if (restoredSounds[kind].usesCustom) {
                if (kind !in restoredUiSounds) {
                    uiSoundRepository.clear(kind)
                    preferences.clearUiSoundCustom(kind)
                }
            } else {
                // Stale local file from before the restore that the restored settings do not use.
                uiSoundRepository.clear(kind)
            }
        }

        archive.background?.let { (type, _) -> preferences.setHomeBackgroundType(type) }
        if (archive.font != null) {
            preferences.setCustomFontInstalled(
                preferences.customFontName.first() ?: CustomFontRepository.DEFAULT_DISPLAY_NAME
            )
        }
    }

    /**
     * The folders of the phone the backup comes from may not exist here, or this installation was
     * never allowed to read them. Those of this phone stay then.
     */
    private fun keepReachablePaths(imported: JSONObject, current: JSONObject): JSONObject {
        val result = JSONObject(imported.toString())
        fun keep(key: String) { if (current.has(key)) result.put(key, current.get(key)) else result.remove(key) }
        if (!isReachable(result.optString("biosPath"))) keep("biosPath")
        val dataPath = result.optString("emulatorDataPath")
        if (dataPath.isNotBlank() && !EmulatorStorage.isAvailable(dataPath)) keep("emulatorDataPath")
        val folders = result.optJSONArray("gamePaths")?.let { array -> List(array.length()) { array.optString(it) } }
            .orEmpty().ifEmpty { listOf(result.optString("gamePath")) }
            .filter(::isReachable)
        if (folders.isEmpty()) {
            keep("gamePaths")
            keep("gamePath")
        } else {
            result.put("gamePaths", JSONArray(folders))
            result.put("gamePath", folders.first())
        }
        return result
    }

    private fun isReachable(path: String): Boolean = when {
        path.isBlank() -> false
        path.startsWith("content://") -> runCatching {
            context.contentResolver.persistedUriPermissions.any { granted ->
                granted.isReadPermission && (path == granted.uri.toString() || path.startsWith("${granted.uri}/"))
            }
        }.getOrDefault(false)
        else -> File(path.removePrefix("file://")).canRead()
    }

    private fun memoryCardsDir(): File {
        return EmulatorStorage.memoryCardsDir(context, preferences.getEmulatorDataPathSync())
    }

    private fun saveStatesDir(): File {
        return EmulatorStorage.saveStatesDir(context, preferences.getEmulatorDataPathSync())
    }

    private companion object {
        const val TAG = "SettingsBackup"
    }
}

private val HomeBackgroundType.backupExtension: String
    get() = when (this) {
        HomeBackgroundType.IMAGE -> "image"
        HomeBackgroundType.GIF -> "gif"
        HomeBackgroundType.VIDEO -> "video"
        HomeBackgroundType.NONE,
        HomeBackgroundType.BUILT_IN -> error("Bundled background has no backup file")
    }

private fun String.toBackgroundBackupType(): HomeBackgroundType? = when (this) {
    "customization/home-background.image" -> HomeBackgroundType.IMAGE
    "customization/home-background.gif" -> HomeBackgroundType.GIF
    "customization/home-background.video" -> HomeBackgroundType.VIDEO
    else -> null
}

private fun File.publishTo(target: File) {
    target.parentFile?.mkdirs()
    target.replaceAtomically { output -> inputStream().use { it.copyTo(output) } }
}

private fun ZipOutputStream.writeJsonEntry(name: String, json: JSONObject) {
    putNextEntry(ZipEntry(name))
    write(json.toString(2).toByteArray())
    closeEntry()
}

private fun isQuickSaveState(file: File): Boolean {
    return file.name.endsWith(".rstate", ignoreCase = true) &&
        !file.name.contains(".resume.", ignoreCase = true)
}

private fun isCheatFile(file: File): Boolean {
    return file.extension.equals("pnach", ignoreCase = true)
}

private fun ZipOutputStream.writeDirectory(
    prefix: String,
    directory: File,
    include: (File) -> Boolean = { true }
) {
    directory.listFiles().orEmpty().forEach { file ->
        if (file.isDirectory) {
            writeDirectory("$prefix/${file.name}", file, include)
        } else if (include(file)) {
            putNextEntry(ZipEntry("$prefix/${file.name}"))
            file.inputStream().use { it.copyTo(this) }
            closeEntry()
        }
    }
}

private fun ZipOutputStream.writeFlatDirectory(
    prefix: String,
    directory: File,
    include: (File) -> Boolean
) {
    directory.listFiles().orEmpty()
        .filter { it.isFile && include(it) }
        .forEach { file ->
            putNextEntry(ZipEntry("$prefix/${file.name}"))
            file.inputStream().use { it.copyTo(this) }
            closeEntry()
        }
}

private fun ZipOutputStream.writeFileEntry(name: String, file: File) {
    putNextEntry(ZipEntry(name))
    file.inputStream().use { it.copyTo(this) }
    closeEntry()
}

/** Button remapping (global and per game) and per-game stick feel; absent in older backups. */
private const val INPUT_REMAP_ENTRY = "input-remap.json"

/** Global PS1 core options (per-game ones travel in the game profiles); absent in older backups. */
private const val CORE_OPTIONS_ENTRY = "core-options.json"

private val JSON_ENTRIES = setOf(
    "settings.json", "per-game-settings.json", "cheats.json", INPUT_REMAP_ENTRY, CORE_OPTIONS_ENTRY
)
