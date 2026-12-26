// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.data

import android.content.Context
import com.sbro.emucorer.core.EmulatorStorage
import java.io.File
import java.util.Locale

/**
 * Patch activity that the Android UI can report on its own. The core renders no OSD for
 * patches on Android, so the frontend summarises the launch-time patch options instead.
 */
data class ActivePatchNotice(
    val widescreen: Boolean,
    val cheats: Boolean,
    val userPatchCount: Int
) {
    val hasAnything: Boolean
        get() = widescreen || cheats || userPatchCount > 0
}

/** The patches of one game for a wide picture. */
class GamePatches internal constructor(
    val blocks: List<CheatBlock> = emptyList(),
    /** The core must not widen the view too. */
    val replacesCoreWidescreen: Boolean = false
)

/** The files of the patches folder: those of the community database and the player's own. */
class GamePatchRepository(context: Context) {
    private val appContext = context.applicationContext
    private val preferences = AppPreferences(appContext)
    private val cheatRepository = CheatRepository(appContext)

    /**
     * What to give the core for a wide picture. [gameHash] tells the revisions of a game apart; it is asked for only if
     * there are files that need it.
     */
    fun widescreenPatches(
        serial: String?,
        crc: String? = null,
        bigMemory: Boolean = false,
        hardcore: Boolean = false,
        gameHash: () -> String?
    ): GamePatches {
        val directory = EmulatorStorage.patchesDir(appContext, preferences.getEmulatorDataPathSync())
        val files = selectPatchFiles(directory.list().orEmpty().toList(), serial, crc, gameHash)
        val texts = files.mapNotNull { name ->
            File(directory, name).takeIf(File::isFile)?.let { file -> runCatching { name to file.readText() }.getOrNull() }
        }
        texts.firstNotNullOfOrNull { (_, text) -> WidescreenPatch.read(text, bigMemory, hardcore) }
            ?.let { return GamePatches(it.blocks, it.replacesCoreWidescreen) }
        // A list of codes that is named as one for a wide picture. Nobody knows what is in it, so not for hardcore achievements.
        if (!hardcore) {
            texts.firstOrNull { (name, text) -> isNamedWidescreen(name) && !WidescreenPatch.describesItself(text) }
                ?.let { (_, text) -> cheatRepository.parsePatchBlocks(text) }
                ?.takeIf { it.isNotEmpty() }
                ?.let { return GamePatches(it) }
        }
        return texts.firstNotNullOfOrNull { (_, text) -> WidescreenPatch.readFixes(text, bigMemory, hardcore) }
            ?.let { GamePatches(it.blocks, it.replacesCoreWidescreen) }
            ?: GamePatches()
    }
}

private val PATCH_EXTENSIONS = setOf("pnach", "cht")
private val REVISION = Regex("[_-]([0-9A-Fa-f]{13,16})$")
private val WIDESCREEN_WORDS = setOf("ws", "wide", "widescreen")

/**
 * The files among [names] that are for the game, the best first. `SERIAL_HASH.cht` is for one revision of it, where the
 * codes for another one would write over something else.
 */
internal fun selectPatchFiles(names: List<String>, serial: String?, crc: String?, gameHash: () -> String?): List<String> {
    val serialKey = serial?.let(::compactKey)?.takeIf { it.length >= 8 }
    val crcKey = crc?.let(::compactKey)?.takeIf { it.length == 8 }
    if (serialKey == null && crcKey == null) return emptyList()
    val hash by lazy { gameHash()?.uppercase(Locale.US)?.padStart(16, '0') }
    val (exact, others) = names.sortedBy { it.lowercase(Locale.US) }
        .filter { it.substringAfterLast('.', "").lowercase(Locale.US) in PATCH_EXTENSIONS }
        .filter { name ->
            val key = compactKey(name.substringBeforeLast('.'))
            // SLUS-00594 isn't the beginning of another serial, which would go on with a digit.
            val ofSerial = serialKey != null && key.startsWith(serialKey) &&
                name.substringBeforeLast('.').let { base ->
                    compactKey(base).length == serialKey.length || base.dropCompact(serialKey.length)?.isDigit() != true
                }
            ofSerial || (crcKey != null && key.contains(crcKey))
        }
        .partition { REVISION.containsMatchIn(it.substringBeforeLast('.')) }
    return exact.filter { name ->
        REVISION.find(name.substringBeforeLast('.'))?.groupValues?.get(1)?.uppercase(Locale.US)?.padStart(16, '0') == hash
    } + others
}

/** The character that follows the first [count] letters and digits. */
private fun String.dropCompact(count: Int): Char? {
    var left = count
    forEachIndexed { index, c ->
        if (c.isLetterOrDigit() && --left == 0) return getOrNull(index + 1)
    }
    return null
}

/** Whether [GamePatchRepository] could use the file, for the right game. */
internal fun isWidescreenPatchFile(name: String, text: String): Boolean =
    WidescreenPatch.isIn(text) || (isNamedWidescreen(name) && !WidescreenPatch.describesItself(text))

private fun isNamedWidescreen(name: String): Boolean {
    val base = name.substringBeforeLast('.').lowercase(Locale.US)
    return "widescreen" in base || base.split(Regex("[^a-z0-9]+")).any { it in WIDESCREEN_WORDS }
}

private fun compactKey(value: String): String = value.uppercase(Locale.US).replace(Regex("[^A-Z0-9]"), "")
