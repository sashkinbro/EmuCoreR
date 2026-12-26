// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.data

import android.content.Context
import android.util.AtomicFile
import com.sbro.emucorer.core.EmulatorStorage
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.util.Locale

data class CheatBlock(
    val id: String,
    val title: String,
    val lines: List<String>,
    val enabled: Boolean,
    val author: String? = null,
    internal val sectioned: Boolean = false
)

data class CheatGameConfig(
    val gameKey: String,
    val serial: String,
    val crc: String?,
    val sourceFileName: String?,
    val blocks: List<CheatBlock>
)

/**
 * A catalog cheat pack installed for a game. The original PNACH text is kept so
 * an individual pack can later be removed without touching blocks that came
 * from other packs or from a manual import.
 */
data class InstalledCheatPack(
    val id: String,
    val title: String,
    val crc: String = "",
    val blockCount: Int = 0,
    val contents: String? = null,
    internal val installedContents: String? = null
)

class CheatRepository(private val context: Context) {
    private val preferences = AppPreferences(context)
    private val importedDir = EmulatorStorage.importedCheatsDir(context)
    private val stateFile = File(EmulatorStorage.appStateDir(context), "cheat-state.json")
    private val activeTargetsFile = File(EmulatorStorage.appStateDir(context), "cheat-active-targets.json")
    // Catalog pack IDs installed per game. Kept on disk so the in-game cheat
    // pack browser can still show "Installed" after the game/app is restarted;
    // the pack list itself only carries transient session state.
    private val packInstallsFile = File(EmulatorStorage.appStateDir(context), "cheat-pack-installs.json")

    fun getGameConfig(gameKey: String, serial: String, crc: String?): CheatGameConfig? {
        val sourceFile = resolveImportedFile(gameKey)
        if (!sourceFile.exists()) return null
        val normalizedGameKey = sourceFile.nameWithoutExtension
        val raw = runCatching { sourceFile.readText() }.getOrNull() ?: return null
        val enabledIds = storedValues(loadEnabledIds(), normalizedGameKey, gameKey)
        val blocks = parseCheatBlocks(raw).map { it.copy(enabled = enabledIds.contains(it.id)) }
        return CheatGameConfig(
            gameKey = normalizedGameKey,
            serial = serial,
            crc = crc,
            sourceFileName = sourceFile.name,
            blocks = blocks
        )
    }

    fun getGameConfig(gameKeys: List<String>, serial: String, crc: String? = null): CheatGameConfig? {
        return gameKeys.firstNotNullOfOrNull { gameKey ->
            getGameConfig(storedGameKey(gameKey), serial, crc)
        }
    }

    /**
     * The key under which the cheats of a game are kept. That is [gameKey], its serial, but the cheat
     * manager used to add the CRC of the pack to it, and such files are still used.
     */
    fun storedGameKey(gameKey: String): String {
        val own = resolveImportedFile(gameKey)
        if (own.exists()) return own.nameWithoutExtension
        val serial = gameKey.trim().uppercase().replace('_', '-')
        return importedDir.listFiles().orEmpty()
            .filter {
                it.extension.equals("pnach", ignoreCase = true) &&
                    inferSerialAndCrc(it.nameWithoutExtension)?.first == serial
            }
            .maxByOrNull(File::lastModified)
            ?.nameWithoutExtension ?: gameKey
    }

    fun importCheatFile(
        gameKey: String,
        contents: String,
        enableAllByDefault: Boolean = false,
        mergeWithExisting: Boolean = false,
        installedPack: InstalledCheatPack? = null
    ): Int = synchronized(CHEAT_IO_LOCK) {
        val normalizedGameKey = normalizeGameKey(gameKey)
        val target = importedFile(normalizedGameKey)
        val state = loadEnabledIds()
        val old = storedValues(state, normalizedGameKey, gameKey)
        val existingBlocks = if (target.exists()) {
            runCatching { parseCheatBlocks(target.readText()) }.getOrDefault(emptyList())
        } else {
            emptyList()
        }
        val oldEnabledSignatures = existingBlocks
                .filter { old.contains(it.id) }
                .map(::cheatBlockSignature)
                .toSet()
        val parsedBlocks = parseCheatBlocks(contents)
        if (parsedBlocks.isEmpty()) return@synchronized 0
        val importedBlocks = if (mergeWithExisting) {
            nameImportedSections(existingBlocks, parsedBlocks)
        } else {
            parsedBlocks
        }
        val blocks = if (mergeWithExisting) {
            mergeCheatBlocks(existingBlocks, importedBlocks)
        } else {
            importedBlocks
        }
        val storedContents = if (mergeWithExisting) serializeCheatBlocks(blocks) else contents
        target.parentFile?.mkdirs()
        writeTextAtomically(target, storedContents)
        if (!mergeWithExisting) {
            // A replaced PNACH no longer represents the packs installed before.
            clearInstalledCheatPacksLocked(installedPacksRecordKey(normalizedGameKey))
        }
        if (installedPack != null) {
            recordInstalledCheatPackLocked(
                recordKey = installedPacksRecordKey(normalizedGameKey),
                pack = installedPack.copy(
                    contents = contents,
                    installedContents = serializeCheatBlocks(importedBlocks)
                )
            )
        }
        val enabledIds = if (enableAllByDefault) {
            parseCheatBlocks(storedContents).map { it.id }
        } else if (mergeWithExisting) {
            val enabledTitles = existingBlocks.filter { it.id in old }
                .map { normalizedBlockTitle(it.title) }.toSet()
            parseCheatBlocks(storedContents)
                .filter { normalizedBlockTitle(it.title) in enabledTitles }.map { it.id }
        } else {
            blocks.filter { old.contains(it.id) || cheatBlockSignature(it) in oldEnabledSignatures }
                .map { it.id }
        }
        state.put(normalizedGameKey, JSONArray(enabledIds))
        if (normalizedGameKey != gameKey) state.remove(gameKey)
        writeEnabledIds(state)
        blocks.size
    }

    private fun nameImportedSections(
        existing: List<CheatBlock>,
        imported: List<CheatBlock>
    ): List<CheatBlock> {
        val existingByTitle = existing.associateBy { normalizedBlockTitle(it.title) }
        val reservedTitles = imported.mapTo(mutableSetOf()) { normalizedBlockTitle(it.title) }
        return imported.map { block ->
            if (!block.sectioned) return@map block
            val original = existingByTitle[normalizedBlockTitle(block.title)]
            if (original == null || original.lines == block.lines) return@map block

            var index = 2
            var title: String
            while (true) {
                title = "${block.title} ($index)"
                val key = normalizedBlockTitle(title)
                val previous = existingByTitle[key]
                if (key !in reservedTitles && (previous == null || previous.lines == block.lines)) {
                    reservedTitles += key
                    break
                }
                index++
            }
            block.copy(title = title)
        }
    }

    private fun mergeCheatBlocks(
        existing: List<CheatBlock>,
        imported: List<CheatBlock>
    ): List<CheatBlock> {
        val merged = linkedMapOf<String, CheatBlock>()
        (existing + imported).forEach { block ->
            val key = block.title.trim().lowercase(Locale.US)
            val previous = merged[key]
            merged[key] = if (previous == null) {
                block
            } else {
                previous.copy(
                    lines = (previous.lines + block.lines).distinct(),
                    author = previous.author ?: block.author
                )
            }
        }
        return merged.values.toList()
    }

    private fun serializeCheatBlocks(blocks: List<CheatBlock>): String = buildString {
        blocks.forEachIndexed { index, block ->
            if (index > 0) append('\n')
            append("// ").append(block.title).append('\n')
            block.author?.takeIf { it.isNotBlank() }?.let { author ->
                append("Author = ").append(author).append('\n')
            }
            block.lines.forEach { line -> append(line).append('\n') }
        }
    }

    fun setEnabledBlocks(gameKey: String, enabledIds: Set<String>) = synchronized(CHEAT_IO_LOCK) {
        val normalizedGameKey = normalizeGameKey(gameKey)
        val state = loadEnabledIds()
        state.put(normalizedGameKey, JSONArray(enabledIds.toList()))
        if (normalizedGameKey != gameKey) state.remove(gameKey)
        writeEnabledIds(state)
    }

    /**
     * Adds or removes a single block from the stored enabled set. Reads the
     * latest state from disk first so toggles made in another screen (the cheat
     * manager vs. the in-game menu) are never overwritten with a stale copy.
     */
    fun setBlockEnabled(gameKey: String, blockId: String, enabled: Boolean) = synchronized(CHEAT_IO_LOCK) {
        val normalizedGameKey = normalizeGameKey(gameKey)
        val state = loadEnabledIds()
        val enabledIds = storedValues(state, normalizedGameKey, gameKey).toMutableSet()
        if (enabled) enabledIds.add(blockId) else enabledIds.remove(blockId)
        state.put(normalizedGameKey, JSONArray(enabledIds.toList()))
        if (normalizedGameKey != gameKey) state.remove(gameKey)
        writeEnabledIds(state)
    }

    /** Enables or disables a whole group of blocks with the same read-modify-write. */
    fun setBlocksEnabled(gameKey: String, blockIds: Collection<String>, enabled: Boolean) = synchronized(CHEAT_IO_LOCK) {
        val normalizedGameKey = normalizeGameKey(gameKey)
        val state = loadEnabledIds()
        val enabledIds = storedValues(state, normalizedGameKey, gameKey).toMutableSet()
        if (enabled) enabledIds.addAll(blockIds) else enabledIds.removeAll(blockIds.toSet())
        state.put(normalizedGameKey, JSONArray(enabledIds.toList()))
        if (normalizedGameKey != gameKey) state.remove(gameKey)
        writeEnabledIds(state)
    }

    fun syncActiveCheats(
        gameKey: String,
        serial: String?,
        crc: String? = null,
        includeCheats: Boolean = true,
        patchBlocks: List<CheatBlock> = emptyList()
    ) = synchronized(CHEAT_IO_LOCK) {
        val source = resolveImportedFile(gameKey)
        val normalizedGameKey = source.nameWithoutExtension
        val normalizedCrc = effectiveCrc(crc, serial, normalizedGameKey)
        val normalizedSerial = serial?.trim()?.uppercase()?.takeIf { it.isNotBlank() }
        val enabledCheatBlocks = if (source.exists() && includeCheats) {
            val enabledIds = storedValues(loadEnabledIds(), normalizedGameKey, gameKey)
            runCatching { parseCheatBlocks(source.readText()) }
                .getOrDefault(emptyList())
                .filter { enabledIds.contains(it.id) }
        } else {
            emptyList()
        }
        val blocks = (enabledCheatBlocks + patchBlocks).distinctBy(::cheatBlockSignature)
        val candidates = activeCheatFileCandidates(normalizedSerial, normalizedCrc)
        val target = canonicalActiveCheatFile(normalizedSerial, normalizedCrc)
        if (blocks.isEmpty()) {
            val stale = (candidates + recordedActiveCheatFiles(normalizedGameKey))
                .distinctBy(File::getAbsolutePath)
            stale.forEach { if (it.exists()) it.delete() }
            stale.map(::coreCheatFile).distinctBy(File::getAbsolutePath)
                .forEach { if (it.exists()) it.delete() }
            clearRecordedActiveCheatFiles(normalizedGameKey)
            return@synchronized
        }
        activeDir().mkdirs()
        val contents = buildString {
            blocks.forEach { block ->
                append("// ").append(cheatBlockLabel(block)).append('\n')
                block.lines.forEach { append(it).append('\n') }
                append('\n')
            }
        }.trim() + "\n"
        candidates.filterNot { it == target }.forEach { if (it.exists()) it.delete() }
        recordedActiveCheatFiles(normalizedGameKey).filterNot { it == target }.forEach { if (it.exists()) it.delete() }
        candidates.filterNot { it == target }.map(::coreCheatFile).forEach { if (it.exists()) it.delete() }
        recordedActiveCheatFiles(normalizedGameKey).filterNot { it == target }.map(::coreCheatFile)
            .forEach { if (it.exists()) it.delete() }
        writeTextAtomically(target, contents)
        recordActiveCheatFile(normalizedGameKey, target)
        val coreTarget = coreCheatFile(target)
        val coreContents = buildCoreCheatContents(blocks)
        if (coreContents == null) {
            if (coreTarget.exists()) coreTarget.delete()
        } else {
            writeTextAtomically(coreTarget, coreContents)
        }
    }

    /** Core-format (PCSX `.cht`) file matching the active `.pnach` target, if written. */
    fun activeCoreCheatFile(gameKey: String, serial: String?, crc: String? = null): File? {
        val normalizedCrc = effectiveCrc(crc, serial, normalizeGameKey(gameKey))
        val normalizedSerial = serial?.trim()?.uppercase()?.takeIf { it.isNotBlank() }
        val canonical = coreCheatFile(canonicalActiveCheatFile(normalizedSerial, normalizedCrc))
        if (canonical.exists()) return canonical
        return recordedActiveCheatFiles(normalizeGameKey(gameKey))
            .map(::coreCheatFile)
            .firstOrNull { it.exists() }
    }

    /**
     * Disc CRC is only known while a session is running, so imported cheats are
     * still usable outside a game by falling back to the serial or game key.
     */
    private fun effectiveCrc(crc: String?, serial: String?, gameKey: String): String {
        crc?.trim()?.uppercase()?.takeIf { it.isNotBlank() }?.let { return it }
        serial?.trim()?.uppercase()?.replace(Regex("[^A-Z0-9]"), "")?.takeIf { it.isNotBlank() }?.let { return it }
        return normalizeGameKey(gameKey).uppercase().takeIf { it.isNotBlank() } ?: "UNKNOWN"
    }

    fun deleteImportedCheats(gameKey: String, serial: String?, crc: String?) = synchronized(CHEAT_IO_LOCK) {
        val source = resolveImportedFile(gameKey)
        val normalizedGameKey = source.nameWithoutExtension
        source.delete()
        clearInstalledCheatPacksLocked(installedPacksRecordKey(normalizedGameKey))
        setEnabledBlocks(normalizedGameKey, emptySet())
        recordedActiveCheatFiles(normalizedGameKey).forEach { if (it.exists()) it.delete() }
        recordedActiveCheatFiles(normalizedGameKey).map(::coreCheatFile)
            .forEach { if (it.exists()) it.delete() }
        clearRecordedActiveCheatFiles(normalizedGameKey)
        val inferred = inferSerialAndCrc(normalizedGameKey)
        val normalizedCrc = crc?.trim()?.uppercase()?.takeIf { it.isNotBlank() }
            ?: inferred?.second
            ?: return@synchronized
        val normalizedSerial = serial?.trim()?.uppercase()?.takeIf { it.isNotBlank() }
            ?: inferred?.first
        activeCheatFileCandidates(normalizedSerial, normalizedCrc).forEach { if (it.exists()) it.delete() }
        activeCheatFileCandidates(normalizedSerial, normalizedCrc).map(::coreCheatFile)
            .forEach { if (it.exists()) it.delete() }
    }

    /**
     * Catalog packs recorded as installed for this game. A record whose PNACH no
     * longer exists is cleaned up, so a badge can never outlive the cheat file
     * (for example after the cheat manager deletes it).
     */
    fun getInstalledCheatPacks(gameKey: String): List<InstalledCheatPack> = synchronized(CHEAT_IO_LOCK) {
        val normalizedGameKey = normalizeGameKey(gameKey)
        val recordKey = installedPacksRecordKey(normalizedGameKey)
        if (!resolveImportedFile(normalizedGameKey).exists()) {
            clearInstalledCheatPacksLocked(recordKey)
            return@synchronized emptyList()
        }
        parseInstalledCheatPacks(loadInstalledCheatPacks().optJSONArray(recordKey))
    }

    fun getInstalledCheatPackIds(gameKey: String): Set<String> =
        getInstalledCheatPacks(gameKey).mapTo(linkedSetOf()) { it.id }

    fun clearInstalledCheatPacks(gameKey: String) = synchronized(CHEAT_IO_LOCK) {
        clearInstalledCheatPacksLocked(installedPacksRecordKey(gameKey))
    }

    /**
     * Removes one catalog pack from a game's merged PNACH. Only lines supplied by
     * this pack are dropped; lines shared with another installed pack, or a
     * manual cheat with the same title, are kept. Returns false when the pack has
     * no recorded PNACH text and no [fallbackContents] was supplied.
     */
    fun removeInstalledCheatPack(
        gameKey: String,
        packId: String,
        fallbackContents: String? = null
    ): Boolean = synchronized(CHEAT_IO_LOCK) {
        val normalizedGameKey = normalizeGameKey(gameKey)
        val recordKey = installedPacksRecordKey(normalizedGameKey)
        val installs = loadInstalledCheatPacks()
        val packs = parseInstalledCheatPacks(installs.optJSONArray(recordKey))
        val target = packs.firstOrNull { it.id == packId } ?: return@synchronized false
        val remainingPacks = packs.filterNot { it.id == packId }
        val source = resolveImportedFile(normalizedGameKey)
        if (!source.exists()) {
            writeInstalledCheatPacksLocked(installs, recordKey, remainingPacks)
            return@synchronized false
        }
        // Old records only have the original file, whose titles must match the old parser.
        val packContents = target.installedContents ?: target.contents?.takeIf(String::isNotBlank) ?: fallbackContents
        if (packContents.isNullOrBlank()) return@synchronized false
        val packBlocks = parseCheatBlocks(
            packContents, preserveSections = target.installedContents != null
        )
        if (packBlocks.isEmpty()) return@synchronized false

        val packLinesByTitle = packBlocks.groupBy { normalizedBlockTitle(it.title) }
            .mapValues { (_, blocks) -> blocks.flatMap { it.lines }.toSet() }
        val otherLinesByTitle = remainingPacks
            .flatMap { pack ->
                (pack.installedContents ?: pack.contents)?.let {
                    parseCheatBlocks(it, preserveSections = pack.installedContents != null)
                }.orEmpty()
            }
            .groupBy { normalizedBlockTitle(it.title) }
            .mapValues { (_, blocks) -> blocks.flatMap { it.lines }.toSet() }
        val currentBlocks = parseCheatBlocks(source.readText())
        val enabledIds = storedValues(loadEnabledIds(), normalizedGameKey, gameKey)
        val enabledTitles = currentBlocks
            .filter { it.id in enabledIds }
            .map { normalizedBlockTitle(it.title) }
            .toSet()
        val remainingBlocks = currentBlocks.mapNotNull { block ->
            val titleKey = normalizedBlockTitle(block.title)
            val packLines = packLinesByTitle[titleKey]
            if (packLines.isNullOrEmpty()) return@mapNotNull block
            val otherLines = otherLinesByTitle[titleKey].orEmpty()
            val keptLines = block.lines.filter { line -> line !in packLines || line in otherLines }
            if (keptLines.isEmpty()) null else block.copy(lines = keptLines)
        }

        if (remainingBlocks.isEmpty()) {
            source.delete()
            val state = loadEnabledIds()
            state.remove(normalizedGameKey)
            writeEnabledIds(state)
            recordedActiveCheatFiles(normalizedGameKey).forEach { if (it.exists()) it.delete() }
            clearRecordedActiveCheatFiles(normalizedGameKey)
            writeInstalledCheatPacksLocked(installs, recordKey, emptyList())
            return@synchronized true
        }

        val serialized = serializeCheatBlocks(remainingBlocks)
        writeTextAtomically(source, serialized)
        val reparsed = parseCheatBlocks(serialized)
        val newEnabledIds = reparsed
            .filter { normalizedBlockTitle(it.title) in enabledTitles }
            .map { it.id }
        val state = loadEnabledIds()
        state.put(normalizedGameKey, JSONArray(newEnabledIds))
        writeEnabledIds(state)
        recordedActiveCheatFiles(normalizedGameKey).forEach { if (it.exists()) it.delete() }
        clearRecordedActiveCheatFiles(normalizedGameKey)
        writeInstalledCheatPacksLocked(installs, recordKey, remainingPacks)
        true
    }

    private fun recordInstalledCheatPackLocked(recordKey: String, pack: InstalledCheatPack) {
        val installs = loadInstalledCheatPacks()
        val packs = parseInstalledCheatPacks(installs.optJSONArray(recordKey))
        val updated = packs.filterNot { it.id == pack.id } + pack
        installs.put(recordKey, installedCheatPacksToJson(updated))
        writeTextAtomically(packInstallsFile, installs.toString())
    }

    private fun writeInstalledCheatPacksLocked(
        installs: JSONObject,
        recordKey: String,
        packs: List<InstalledCheatPack>
    ) {
        if (packs.isEmpty()) {
            installs.remove(recordKey)
        } else {
            installs.put(recordKey, installedCheatPacksToJson(packs))
        }
        writeTextAtomically(packInstallsFile, installs.toString())
    }

    private fun parseInstalledCheatPacks(array: JSONArray?): List<InstalledCheatPack> {
        if (array == null) return emptyList()
        val packs = mutableListOf<InstalledCheatPack>()
        for (index in 0 until array.length()) {
            when (val entry = array.opt(index)) {
                is JSONObject -> {
                    val id = entry.optString("id").trim()
                    if (id.isNotEmpty()) {
                        packs += InstalledCheatPack(
                            id = id,
                            title = entry.optString("title"),
                            crc = entry.optString("crc"),
                            blockCount = entry.optInt("blockCount"),
                            contents = entry.optString("contents").takeIf(String::isNotEmpty),
                            installedContents = entry.optString("installedContents").takeIf(String::isNotEmpty)
                        )
                    }
                }
                // Legacy records only stored the catalog ID.
                is String -> if (entry.isNotBlank()) {
                    packs += InstalledCheatPack(id = entry, title = "")
                }
            }
        }
        return packs
    }

    private fun installedCheatPacksToJson(packs: List<InstalledCheatPack>): JSONArray {
        val array = JSONArray()
        packs.forEach { pack ->
            array.put(
                JSONObject()
                    .put("id", pack.id)
                    .put("title", pack.title)
                    .put("crc", pack.crc)
                    .put("blockCount", pack.blockCount)
                    .put("contents", pack.contents.orEmpty())
                    .put("installedContents", pack.installedContents)
            )
        }
        return array
    }

    private fun normalizedBlockTitle(title: String): String = title.trim().lowercase(Locale.US)

    private fun clearInstalledCheatPacksLocked(recordKey: String) {
        val installs = loadInstalledCheatPacks()
        if (!installs.has(recordKey)) return
        installs.remove(recordKey)
        writeTextAtomically(packInstallsFile, installs.toString())
    }

    private fun loadInstalledCheatPacks(): JSONObject {
        if (!packInstallsFile.exists()) return JSONObject()
        return runCatching { JSONObject(packInstallsFile.readText()) }.getOrDefault(JSONObject())
    }

    private fun installedPacksRecordKey(gameKey: String): String =
        normalizeGameKey(gameKey).lowercase(Locale.US)

    fun exportJson(): JSONObject {
        return JSONObject().put("enabled", loadEnabledIds())
    }

    fun importJson(json: JSONObject) {
        writeEnabledIds(json.optJSONObject("enabled") ?: JSONObject())
    }

    private fun importedFile(gameKey: String): File = File(importedDir, "${sanitizeFileName(gameKey)}.pnach")

    private fun resolveImportedFile(gameKey: String): File {
        // Serial-style keys reach this point with either '-' or '_' as the
        // separator depending on whether they came from the imported file
        // name, the game metadata or the cheat catalog. Try every spelling
        // before giving up, otherwise an existing pack is ignored (and its
        // active cheats get cleared) on a mere formatting difference.
        val exact = importedFile(normalizeGameKey(gameKey))
        val variants = linkedSetOf(
            exact.nameWithoutExtension,
            sanitizeFileName(gameKey.replace('-', '_')),
            sanitizeFileName(gameKey.replace('_', '-'))
        )
        for (variant in variants) {
            val candidate = importedFile(variant)
            val matches = importedDir.listFiles { file ->
                file.isFile && file.extension.equals("pnach", ignoreCase = true) &&
                    file.nameWithoutExtension.equals(candidate.nameWithoutExtension, ignoreCase = true)
            }.orEmpty()
            matches.firstOrNull { it.name == candidate.name }?.let { return it }
            matches.firstOrNull()?.let { return it }
        }
        return exact
    }

    private fun loadEnabledIds(): JSONObject {
        if (!stateFile.exists()) return JSONObject()
        return runCatching { JSONObject(stateFile.readText()) }.getOrDefault(JSONObject())
    }

    private fun writeEnabledIds(json: JSONObject) {
        writeTextAtomically(stateFile, json.toString())
    }

    private fun sanitizeFileName(value: String): String {
        return value.replace(Regex("[^a-zA-Z0-9._-]"), "_")
    }

    private fun normalizeGameKey(gameKey: String): String = sanitizeFileName(gameKey).ifBlank { "cheat" }

    private fun inferSerialAndCrc(gameKey: String): Pair<String?, String>? {
        val serialAndCrc = Regex("^([A-Z]{4}[-_]?\\d{5})[_-]([0-9A-F]{8})$", RegexOption.IGNORE_CASE)
            .matchEntire(gameKey)
        if (serialAndCrc != null) {
            return serialAndCrc.groupValues[1].uppercase().replace('_', '-') to
                serialAndCrc.groupValues[2].uppercase()
        }
        val crcOnly = gameKey.uppercase().takeIf { it.matches(Regex("[0-9A-F]{8}")) }
        return crcOnly?.let { null to it }
    }

    private fun storedValues(state: JSONObject, normalizedKey: String, legacyKey: String): Set<String> {
        val caseInsensitiveKey = state.keys().asSequence().firstOrNull { key ->
            key.equals(normalizedKey, ignoreCase = true) || key.equals(legacyKey, ignoreCase = true)
        }
        return (state.optJSONArray(normalizedKey)
            ?: state.optJSONArray(legacyKey)
            ?: caseInsensitiveKey?.let(state::optJSONArray))
            ?.toStringSet()
            .orEmpty()
    }

    private fun activeCheatFileCandidates(serial: String?, crc: String): List<File> {
        val names = linkedSetOf<String>()
        if (!serial.isNullOrBlank()) names += "${sanitizeFileName(serial)}_$crc.pnach"
        names += "$crc.pnach"
        val root = activeDir().canonicalFile
        return names.map { File(root, it) }
    }

    private fun canonicalActiveCheatFile(serial: String?, crc: String): File {
        val name = if (serial.isNullOrBlank()) {
            "$crc.pnach"
        } else {
            "${sanitizeFileName(serial)}_$crc.pnach"
        }
        return File(activeDir().canonicalFile, name)
    }

    private fun coreCheatFile(pnachFile: File): File =
        File(pnachFile.parentFile, "${pnachFile.nameWithoutExtension}.cht")

    private fun buildCoreCheatContents(blocks: List<CheatBlock>): String? {
        val output = StringBuilder()
        var convertedAny = false
        blocks.forEach { block ->
            val codeLines = convertCheatBlock(block) ?: return@forEach
            convertedAny = true
            val title = cheatBlockLabel(block).replace('[', '(').replace(']', ')')
            output.append("[*").append(title).append("]\n")
            codeLines.forEach { output.append(it).append('\n') }
            output.append('\n')
        }
        return if (convertedAny) output.toString() else null
    }

    private fun convertCheatBlock(block: CheatBlock): List<String>? {
        val codeLines = mutableListOf<String>()
        block.lines.forEach { rawLine ->
            val line = rawLine.substringBefore("//").substringBefore("#").trim()
            if (line.isEmpty()) return@forEach
            if (line.startsWith("//") || line.startsWith("#") || line.startsWith(";")) return@forEach
            val match = PATCH_LINE_REGEX.matchEntire(line)
            if (match == null) {
                if (RAW_CODE_REGEX.matchEntire(line) != null) {
                    codeLines += line.uppercase(Locale.US)
                    return@forEach
                }
                return null
            }
            val address = match.groupValues[1].toLongOrNull(16) ?: return null
            val value = match.groupValues[3].toLongOrNull(16) ?: return null
            val ramAddress = address and 0x1FFFFFL
            when (match.groupValues[2].lowercase(Locale.US)) {
                "0", "byte" -> codeLines += String.format(
                    Locale.US, "%08X %02X", 0x30000000L or ramAddress, value and 0xFFL
                )
                "1", "short" -> codeLines += String.format(
                    Locale.US, "%08X %04X", 0x80000000L or ramAddress, value and 0xFFFFL
                )
                "2", "word" -> {
                    val base = 0x80000000L or ramAddress
                    codeLines += String.format(
                        Locale.US, "%08X %04X", base + 2L, (value shr 16) and 0xFFFFL
                    )
                    codeLines += String.format(
                        Locale.US, "%08X %04X", base, value and 0xFFFFL
                    )
                }
                else -> return null
            }
        }
        return codeLines.ifEmpty { null }
    }

    private fun recordedActiveCheatFiles(gameKey: String): List<File> {
        val names = loadActiveTargets().optJSONArray(gameKey)?.toStringSet().orEmpty()
        val root = activeDir().canonicalFile
        return names.mapNotNull { name ->
            if (name != File(name).name || !name.endsWith(".pnach", ignoreCase = true)) return@mapNotNull null
            File(root, name).canonicalFile.takeIf { it.parentFile == root }
        }
    }

    private fun recordActiveCheatFile(gameKey: String, target: File) {
        val state = loadActiveTargets()
        state.put(gameKey, JSONArray(listOf(target.name)))
        writeActiveTargets(state)
    }

    private fun clearRecordedActiveCheatFiles(gameKey: String) {
        val state = loadActiveTargets()
        state.remove(gameKey)
        writeActiveTargets(state)
    }

    private fun loadActiveTargets(): JSONObject {
        if (!activeTargetsFile.exists()) return JSONObject()
        return runCatching { JSONObject(activeTargetsFile.readText()) }.getOrDefault(JSONObject())
    }

    private fun writeActiveTargets(json: JSONObject) {
        writeTextAtomically(activeTargetsFile, json.toString())
    }

    private fun writeTextAtomically(file: File, contents: String) {
        file.parentFile?.mkdirs()
        val atomicFile = AtomicFile(file)
        val output = atomicFile.startWrite()
        try {
            output.write(contents.toByteArray(Charsets.UTF_8))
            atomicFile.finishWrite(output)
        } catch (error: Throwable) {
            atomicFile.failWrite(output)
            throw error
        }
    }

    private fun activeDir(): File {
        return EmulatorStorage.cheatsDir(context, preferences.getEmulatorDataPathSync())
    }

    private companion object {
        val CHEAT_IO_LOCK = Any()

        val PATCH_LINE_REGEX = Regex(
            pattern = "patch\\s*=\\s*[0-2]\\s*,\\s*(?:EE|IOP|(?:0x)?[0-9A-Fa-f]+)\\s*,\\s*" +
                "([0-9A-Fa-f]{8})\\s*,\\s*(byte|short|word|[0-2])\\s*,\\s*([0-9A-Fa-f]+)",
            option = RegexOption.IGNORE_CASE
        )

        val RAW_CODE_REGEX = Regex("[0-9A-Fa-f]{8}[\\s:+-]+[0-9A-Fa-f]{1,8}")

        val AUTHOR_LINE_REGEX = Regex("^author\\s*=\\s*(.+)$", RegexOption.IGNORE_CASE)

        val CHT_DESC_REGEX = Regex("^cheat\\d+_desc\\s*=\\s*\"?(.*?)\"?\\s*$", RegexOption.IGNORE_CASE)
        val CHT_CODE_REGEX = Regex("^cheat\\d+_code\\s*=\\s*\"?(.+?)\"?\\s*$", RegexOption.IGNORE_CASE)
        val CHT_COUNT_REGEX = Regex("^cheats\\s*=\\s*\\d+\\s*$", RegexOption.IGNORE_CASE)
        val CHT_TOGGLE_REGEX = Regex("^cheat\\d+_enable\\s*=.*$", RegexOption.IGNORE_CASE)
        val METADATA_LINE_REGEX = Regex("^[A-Za-z][A-Za-z0-9 _]*\\s*=.*$")
    }

    internal fun parsePatchBlocks(raw: String): List<CheatBlock> = parseCheatBlocks(raw)

    private fun parseCheatBlocks(raw: String, preserveSections: Boolean = true): List<CheatBlock> {
        val lines = raw.lineSequence().map { it.trimEnd() }.toList()
        val blocks = mutableListOf<CheatBlock>()
        var currentTitle: String? = null
        var currentAuthor: String? = null
        var currentLines = mutableListOf<String>()
        var index = 1
        var inNamedSection = false
        var hasNamedSections = false
        val usedTitles = mutableSetOf<String>()

        fun sectionTitle(name: String): String {
            var title = name
            var suffix = 2
            while (!usedTitles.add(title.lowercase())) {
                title = "$name ($suffix)"
                suffix++
            }
            return title
        }

        fun flush() {
            val usefulLines = currentLines.filter { line ->
                val trimmed = line.trimStart()
                trimmed.startsWith("patch=", ignoreCase = true) ||
                    trimmed.startsWith("dpatch=", ignoreCase = true) ||
                    RAW_CODE_REGEX.matchEntire(trimmed) != null
            }
            if (usefulLines.isEmpty()) {
                currentLines = mutableListOf()
                return
            }
            val baseTitle = currentTitle?.takeIf { it.isNotBlank() } ?: "Cheat $index"
            val title = if (inNamedSection) sectionTitle(baseTitle) else baseTitle
            usedTitles += title.lowercase()
            val slug = title.lowercase().replace(Regex("[^a-z0-9]+"), "_").trim('_')
            blocks += CheatBlock(
                id = "${slug.ifBlank { "cheat" }}_$index",
                title = title,
                lines = usefulLines,
                enabled = false,
                author = currentAuthor?.takeIf { it.isNotBlank() },
                sectioned = inNamedSection
            )
            index++
            currentTitle = null
            currentAuthor = null
            currentLines = mutableListOf()
        }

        lines.forEach { line ->
            val trimmed = line.trim()
            val chtDesc = CHT_DESC_REGEX.matchEntire(trimmed)
            val chtCode = CHT_CODE_REGEX.matchEntire(trimmed)
            val semicolonLabel = trimmed.takeIf { it.startsWith(";") }
                ?.removePrefix(";")
                ?.trim()
                ?.takeIf { it.startsWith("[") && it.endsWith("]") }
                ?.removeSurrounding("[", "]")
                ?.trim()
            val section = trimmed.takeIf { it.startsWith("[") && it.endsWith("]") }
                ?.removeSurrounding("[", "]")?.trim()?.takeIf { it.isNotEmpty() }
            val namedSection = section ?: semicolonLabel?.takeIf { it.isNotEmpty() }
            val label = when {
                preserveSections && namedSection != null -> namedSection
                inNamedSection && (trimmed.startsWith("//") || trimmed.startsWith("comment=", ignoreCase = true)) -> null
                trimmed.startsWith("//") -> trimmed.removePrefix("//").trim()
                trimmed.startsWith("comment=", ignoreCase = true) -> trimmed.substringAfter('=').trim()
                trimmed.startsWith("[") && trimmed.endsWith("]") -> trimmed.removeSurrounding("[", "]").trim()
                !semicolonLabel.isNullOrBlank() -> semicolonLabel
                chtDesc != null -> chtDesc.groupValues[1].trim()
                else -> null
            }
            val isPatchLine = trimmed.startsWith("patch=", ignoreCase = true) ||
                trimmed.startsWith("dpatch=", ignoreCase = true)
            val codeCandidate = trimmed.substringBefore("//").substringBefore("#").trim()
            val isRawCode = RAW_CODE_REGEX.matchEntire(codeCandidate) != null
            val chtCodes = chtCode
                ?.groupValues
                ?.get(1)
                ?.split('+')
                ?.map(String::trim)
                ?.filter(String::isNotEmpty)
                .orEmpty()
                .chunked(2)
                .filter { it.size == 2 }
                .map { "${it[0]} ${it[1]}" }
                .filter { RAW_CODE_REGEX.matchEntire(it) != null }
            when {
                chtCode != null -> {
                    if (chtCodes.isNotEmpty()) currentLines += chtCodes
                }
                !label.isNullOrBlank() -> {
                    if (currentLines.isNotEmpty()) {
                        flush()
                    }
                    currentTitle = label
                    inNamedSection = preserveSections && namedSection != null
                    hasNamedSections = hasNamedSections || inNamedSection
                    currentAuthor = null
                }
                AUTHOR_LINE_REGEX.matchEntire(trimmed) != null -> {
                    currentAuthor = AUTHOR_LINE_REGEX.matchEntire(trimmed)
                        ?.groupValues?.get(1)?.trim()
                        ?.takeIf { it.isNotBlank() }
                }
                isPatchLine -> currentLines += trimmed
                METADATA_LINE_REGEX.matchEntire(trimmed) != null ||
                    CHT_COUNT_REGEX.matchEntire(trimmed) != null ||
                    CHT_TOGGLE_REGEX.matchEntire(trimmed) != null -> Unit
                isRawCode && currentTitle != null -> currentLines += codeCandidate
            }
        }
        flush()
        val parsedBlocks = blocks.ifEmpty {
            lines
                .mapNotNull { line ->
                    line.trim().takeIf { value ->
                        value.startsWith("patch=", ignoreCase = true) ||
                            value.startsWith("dpatch=", ignoreCase = true) ||
                            RAW_CODE_REGEX.matchEntire(value) != null
                    }
                }
                .mapIndexed { idx, line ->
                    CheatBlock(
                        id = "cheat_${idx + 1}",
                        title = "Cheat ${idx + 1}",
                        lines = listOf(line),
                        enabled = false
                    )
                }
        }
        val merged = linkedMapOf<String, CheatBlock>()
        parsedBlocks.forEach { block ->
            val key = block.title.trim().lowercase()
            val existing = merged[key]
            merged[key] = if (existing == null) {
                block
            } else {
                existing.copy(
                    lines = (existing.lines + block.lines).distinct(),
                    author = existing.author ?: block.author
                )
            }
        }
        if (!hasNamedSections) return merged.values.toList()
        // An ID from before the update must never activate a different set of codes.
        val legacyById = parseCheatBlocks(raw, preserveSections = false).associateBy { it.id }
        return merged.values.map { block ->
            val legacy = legacyById[block.id]
            if (legacy != null && (legacy.title != block.title || legacy.lines != block.lines)) {
                block.copy(id = "section:${block.id}")
            } else {
                block
            }
        }
    }

    private fun cheatBlockLabel(block: CheatBlock): String {
        val author = block.author?.trim().orEmpty()
        return if (author.isEmpty()) block.title else "${block.title} (by $author)"
    }

    private fun cheatBlockSignature(block: CheatBlock): String {
        return block.title.trim().lowercase() + "\u0000" +
            block.author?.trim().orEmpty() + "\u0000" +
            block.lines.joinToString("\n")
    }
}

private fun JSONArray.toStringSet(): Set<String> {
    return buildSet {
        for (index in 0 until length()) {
            val value = optString(index)
            if (value.isNotBlank()) add(value)
        }
    }
}
