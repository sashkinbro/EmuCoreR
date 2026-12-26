// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.data

import android.content.Context
import android.net.Uri
import android.provider.OpenableColumns
import com.sbro.emucorer.core.EmulatorStorage
import java.io.File
import java.io.IOException
import java.io.InputStream
import java.io.SequenceInputStream
import java.util.Collections
import java.util.Locale
import java.util.UUID
import java.util.concurrent.ConcurrentHashMap
import java.util.zip.ZipInputStream
import kotlinx.coroutines.flow.first

data class TexturePackInfo(
    val serial: String,
    val gameTitle: String?,
    val replacementCount: Int,
    val dumpCount: Int,
    val sizeBytes: Long,
    val lastModifiedAt: Long
)

data class TexturePackSummary(
    val rootPath: String,
    val packs: List<TexturePackInfo>,
    val totalReplacementCount: Int,
    val totalDumpCount: Int,
    val totalSizeBytes: Long
)

data class TextureImportResult(
    val success: Boolean,
    val outOfSpace: Boolean = false,
    val importedFiles: Int = 0,
    val importedSerials: Set<String> = emptySet()
)

/**
 * Installs and manages PlayStation 1 replacement texture packs.
 *
 * Packs live under `<emulator data root>/textures/<SERIAL>/` and contain the
 * `vram-write-<hash>.<png|jpg|tga|bmp>` files the bundled ECR core
 * loads. The core receives this root through the native texture path override,
 * so the manager and the emulator always agree on the directory.
 */
class TexturePackRepository(
    private val context: Context,
    private val preferences: AppPreferences
) {
    private val textureExtensions = setOf("png", "jpg", "tga", "bmp")
    private val serialPattern = Regex("[A-Z]{4}[-_ ]?\\d{5}", RegexOption.IGNORE_CASE)
    private val libraryCacheRepository = GameLibraryCacheRepository(context.applicationContext)

    suspend fun listPacks(): TexturePackSummary {
        removeLeftovers()
        val root = texturesRoot()
        val libraryTitles = loadLibraryTitlesBySerial()
        val packs = root.listFiles()
            ?.asSequence()
            ?.filter { it.isDirectory }
            ?.mapNotNull { folder -> buildPackInfo(folder, libraryTitles) }
            ?.sortedWith(
                compareBy<TexturePackInfo> { (it.gameTitle ?: it.serial).lowercase(Locale.US) }
                    .thenBy { it.serial }
            )
            ?.toList()
            .orEmpty()

        return TexturePackSummary(
            rootPath = root.absolutePath,
            packs = packs,
            totalReplacementCount = packs.sumOf { it.replacementCount },
            totalDumpCount = packs.sumOf { it.dumpCount },
            totalSizeBytes = packs.sumOf { it.sizeBytes }
        )
    }

    fun importPackZip(uri: Uri): TextureImportResult {
        val displayName = displayName(uri)
        val input = runCatching { context.contentResolver.openInputStream(uri) }.getOrNull()
            ?: return TextureImportResult(success = false)
        return input.use { importPackZip(it, displayName) }
    }

    /**
     * Installs a catalog pack. A whole pack replaces whatever the game folder held; with
     * [mergeIntoExisting] (another part of the same split pack is installed) the files are added.
     */
    fun installRemotePack(
        parts: List<File>,
        targetSerial: String,
        mergeIntoExisting: Boolean = false
    ): TextureImportResult {
        if (parts.isEmpty() || !parts.all(File::isFile)) return TextureImportResult(success = false)
        // Read one after another, without a copy of the whole archive: the largest packs have 9 GB.
        return SequenceInputStream(Collections.enumeration(parts.map(File::inputStream))).use { input ->
            importPackZip(
                input = input,
                displayName = null,
                targetSerial = targetSerial,
                replaceExisting = !mergeIntoExisting
            )
        }
    }

    internal fun importPackZip(
        input: InputStream,
        displayName: String?,
        targetSerial: String? = null,
        replaceExisting: Boolean = false
    ): TextureImportResult {
        val normalizedTargetSerial = targetSerial?.let(::normalizeSerial)
        if (targetSerial != null && normalizedTargetSerial == null) return TextureImportResult(success = false)
        val stagingRoot = File(texturesRoot(), "$STAGING_PREFIX${UUID.randomUUID()}")
        activeFolders += stagingRoot.name
        removeLeftovers()
        val fallbackSerial = findSerial(displayName)
        val importedSerials = linkedSetOf<String>()
        val stagedFiles = linkedSetOf<String>()
        var entryCount = 0
        var totalBytes = 0L

        return try {
            stagingRoot.mkdirs()
            val canonicalStagingRoot = stagingRoot.canonicalFile
            ZipInputStream(input.buffered()).use { zip ->
                while (true) {
                    val entry = zip.nextEntry ?: break
                    try {
                        entryCount++
                        require(entryCount <= MAX_ARCHIVE_ENTRIES) { "Texture archive contains too many entries" }
                        if (entry.isDirectory) continue
                        val cleanParts = cleanZipPath(entry.name) ?: error("Invalid texture archive path")
                        if (cleanParts.isEmpty() || !isTextureFile(cleanParts.last())) continue

                        val serial = normalizedTargetSerial ?: serialFromParts(cleanParts) ?: fallbackSerial ?: continue
                        val relativeParts = textureRelativePath(cleanParts, serial)
                        if (relativeParts.isEmpty()) continue
                        val stagedRoot = File(canonicalStagingRoot, serial)
                        val stagedTarget = safeChild(stagedRoot, relativeParts)
                            ?: error("Invalid texture archive path")
                        val announcedSize = entry.size.coerceAtLeast(0L).coerceAtMost(MAX_TEXTURE_FILE_BYTES)
                        if (stagingRoot.usableSpace < announcedSize + MIN_FREE_SPACE_BYTES) {
                            throw IOException("ENOSPC: not enough free space to import texture archive")
                        }
                        stagedTarget.parentFile?.mkdirs()
                        stagedTarget.outputStream().use { output ->
                            val copied = zip.copyToWithLimit(output, MAX_TEXTURE_FILE_BYTES)
                            totalBytes += copied
                            require(totalBytes <= MAX_ARCHIVE_BYTES) { "Texture archive is too large" }
                        }
                        stagedFiles += stagedTarget.canonicalPath
                        importedSerials += serial
                    } finally {
                        zip.closeEntry()
                    }
                }
            }

            if (stagedFiles.isEmpty()) {
                TextureImportResult(success = false)
            } else if (replaceExisting) {
                importedSerials.forEach { serial ->
                    replacePackAtomically(
                        stagedSerialRoot = File(canonicalStagingRoot, serial),
                        serial = serial
                    )
                }
                TextureImportResult(
                    success = true,
                    importedFiles = stagedFiles.size,
                    importedSerials = importedSerials
                )
            } else {
                stagedFiles.forEach { stagedPath ->
                    val staged = File(stagedPath)
                    val serial = staged.relativeTo(canonicalStagingRoot).invariantSeparatorsPath.substringBefore('/')
                    val relative = staged.relativeTo(File(canonicalStagingRoot, serial)).invariantSeparatorsPath
                    val target = safeChild(gameDir(serial), relative.split('/'))
                        ?: error("Invalid staged texture path")
                    target.parentFile?.mkdirs()
                    if (!staged.renameTo(target)) staged.copyTo(target, overwrite = true)
                }
                TextureImportResult(
                    success = true,
                    importedFiles = stagedFiles.size,
                    importedSerials = importedSerials
                )
            }
        } catch (error: Exception) {
            // Asked before the staged files go and make room again.
            val full = error.isOutOfSpace() || stagingRoot.usableSpace < MIN_FREE_SPACE_BYTES
            TextureImportResult(success = false, outOfSpace = full)
        } finally {
            stagingRoot.deleteRecursively()
            activeFolders -= stagingRoot.name
        }
    }

    /**
     * An import that ended with the process leaves its files behind, gigabytes of them, and maybe the pack it was
     * about to replace.
     */
    internal fun removeLeftovers() {
        val root = texturesRoot()
        root.listFiles()?.forEach { folder ->
            if (!folder.isDirectory || folder.name in activeFolders) return@forEach
            if (folder.name.startsWith(BACKUP_PREFIX)) {
                val serial = normalizeSerial(folder.name.removePrefix(BACKUP_PREFIX).take(SERIAL_LENGTH))
                val target = serial?.let { File(root, it) }
                if (target == null || target.exists() || !folder.renameTo(target)) folder.deleteRecursively()
            } else if (folder.name.startsWith(STAGING_PREFIX)) {
                folder.deleteRecursively()
            }
        }
    }

    /**
     * Swaps the whole per-serial pack directory in two renames, keeping the
     * previous pack as a rollback until the new one is in place.
     */
    private fun replacePackAtomically(stagedSerialRoot: File, serial: String) {
        val root = texturesRoot().canonicalFile
        val target = File(root, serial).canonicalFile
        require(target.parentFile == root) { "Invalid texture target" }
        val backup = File(root, "$BACKUP_PREFIX$serial-${UUID.randomUUID()}")
        activeFolders += backup.name
        var oldMoved = false
        try {
            if (target.exists()) {
                require(target.renameTo(backup)) { "Could not prepare texture update" }
                oldMoved = true
            }
            if (!stagedSerialRoot.renameTo(target)) {
                target.mkdirs()
                stagedSerialRoot.walkTopDown()
                    .filter(File::isFile)
                    .forEach { source ->
                        val relative = source.relativeTo(stagedSerialRoot).invariantSeparatorsPath
                        val destination = safeChild(target, relative.split('/'))
                            ?: error("Invalid staged texture path")
                        destination.parentFile?.mkdirs()
                        source.copyTo(destination, overwrite = true)
                    }
            }
            if (backup.exists()) backup.deleteRecursively()
        } catch (error: Throwable) {
            if (target.exists()) target.deleteRecursively()
            if (oldMoved && backup.exists()) backup.renameTo(target)
            throw error
        } finally {
            activeFolders -= backup.name
        }
    }

    fun deletePack(serial: String): Boolean {
        val normalized = normalizeSerial(serial) ?: return false
        val directory = existingGameDir(normalized) ?: return false
        return !directory.exists() || directory.deleteRecursively()
    }

    fun clearDumps(serial: String): Boolean {
        val normalized = normalizeSerial(serial) ?: return false
        val game = existingGameDir(normalized) ?: return false
        if (!game.exists()) return true
        val dumps = File(game, "dumps")
        if (!dumps.exists()) return true
        return dumps.deleteRecursively() && dumps.mkdirs()
    }

    private fun buildPackInfo(folder: File, libraryTitles: Map<String, String>): TexturePackInfo? {
        val serial = normalizeSerial(folder.name) ?: return null
        val dumpDir = File(folder, "dumps")
        val dumpPrefix = dumpDir.canonicalPath + File.separator
        val allFiles = textureFiles(folder)
        val dumpFiles = allFiles.filter { it.canonicalPath.startsWith(dumpPrefix) }
        val replacementFiles = allFiles.filterNot { it.canonicalPath.startsWith(dumpPrefix) }
        return TexturePackInfo(
            serial = serial,
            gameTitle = libraryTitles[serial],
            replacementCount = replacementFiles.size,
            dumpCount = dumpFiles.size,
            sizeBytes = allFiles.sumOf { it.length() },
            lastModifiedAt = allFiles.maxOfOrNull { it.lastModified() } ?: folder.lastModified()
        )
    }

    private suspend fun loadLibraryTitlesBySerial(): Map<String, String> {
        return libraryCacheRepository.loadLibrary(preferences.gamePaths.first())
            .mapNotNull { game ->
                val serial = game.serial?.let(::normalizeSerial) ?: return@mapNotNull null
                val title = game.title.trim().takeIf { it.isNotBlank() && !it.equals(serial, ignoreCase = true) }
                    ?: return@mapNotNull null
                serial to title
            }
            .toMap()
    }

    private fun texturesRoot(): File {
        return EmulatorStorage.texturesDir(context, preferences.getEmulatorDataPathSync())
    }

    private fun gameDir(serial: String): File {
        return File(texturesRoot(), serial).apply { mkdirs() }
    }

    private fun existingGameDir(serial: String): File? {
        val root = texturesRoot().canonicalFile
        val target = File(root, serial).canonicalFile
        return target.takeIf { it.parentFile == root }
    }

    private fun textureFiles(root: File): List<File> {
        if (!root.exists()) return emptyList()
        return root.walkTopDown()
            .filter { it.isFile && isTextureFile(it.name) }
            .toList()
    }

    private fun isTextureFile(name: String): Boolean {
        return name.substringAfterLast('.', "").lowercase(Locale.US) in textureExtensions
    }

    private fun cleanZipPath(path: String): List<String>? {
        if (path.startsWith('/') || path.startsWith('\\')) return null
        val rawParts = path.replace('\\', '/').split('/').map { it.trim() }
        if (rawParts.any { it == ".." || it.contains(':') || it.indexOf('\u0000') >= 0 }) return null
        return rawParts
            .filter { it.isNotEmpty() && it != "." }
    }

    private fun serialFromParts(parts: List<String>): String? {
        return parts.firstNotNullOfOrNull(::findSerial)
    }

    private fun findSerial(text: String?): String? {
        if (text.isNullOrBlank()) return null
        val match = serialPattern.find(text) ?: return null
        return normalizeSerial(match.value)
    }

    private fun normalizeSerial(raw: String): String? {
        val compact = raw.trim().uppercase(Locale.US).replace('_', '-').replace(' ', '-')
        val match = serialPattern.find(compact) ?: return null
        val value = match.value.replace('_', '-').replace(' ', '-')
        return if ('-' in value) value else "${value.take(4)}-${value.drop(4)}"
    }

    private fun textureRelativePath(parts: List<String>, serial: String): List<String> {
        val normalizedParts = parts.map { part -> normalizeSerial(part) ?: part }
        val serialIndex = normalizedParts.indexOfFirst { it.equals(serial, ignoreCase = true) }
        val markerIndex = normalizedParts.indexOfFirst {
            it.equals("replacements", ignoreCase = true) || it.equals("textures", ignoreCase = true)
        }
        val startIndex = maxOf(serialIndex, markerIndex).let { if (it >= 0) it + 1 else 0 }
        val relative = parts.drop(startIndex)
        return if (
            startIndex == 0 &&
            relative.size > 1 &&
            githubCodeloadRootPattern.matches(relative.first())
        ) {
            relative.drop(1)
        } else {
            relative
        }
    }

    private fun safeChild(root: File, relativeParts: List<String>): File? {
        val rootCanonical = root.canonicalFile
        val target = relativeParts.fold(rootCanonical) { current, part -> File(current, part) }.canonicalFile
        return if (target.path.startsWith(rootCanonical.path + File.separator)) target else null
    }

    private fun displayName(uri: Uri): String? {
        return runCatching {
            context.contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)
                ?.use { cursor ->
                    if (cursor.moveToFirst()) {
                        cursor.getString(cursor.getColumnIndexOrThrow(OpenableColumns.DISPLAY_NAME))
                    } else {
                        null
                    }
                }
        }.getOrNull() ?: uri.lastPathSegment
    }

    private companion object {
        const val STAGING_PREFIX = ".texture-import-"
        const val BACKUP_PREFIX = ".texture-backup-"
        const val SERIAL_LENGTH = 10
        /** Those of the imports that run now. */
        val activeFolders: MutableSet<String> = ConcurrentHashMap.newKeySet()
        const val MAX_ARCHIVE_ENTRIES = 50_000
        const val MAX_TEXTURE_FILE_BYTES = 512L * 1024L * 1024L
        const val MAX_ARCHIVE_BYTES = 12L * 1024L * 1024L * 1024L
        const val MIN_FREE_SPACE_BYTES = 512L * 1024L * 1024L
        val githubCodeloadRootPattern = Regex(".+-[0-9a-fA-F]{40}")
    }
}

private fun InputStream.copyToWithLimit(output: java.io.OutputStream, limit: Long): Long {
    val buffer = ByteArray(DEFAULT_BUFFER_SIZE)
    var copied = 0L
    while (true) {
        val read = read(buffer)
        if (read < 0) return copied
        copied += read
        require(copied <= limit) { "Texture file is too large" }
        output.write(buffer, 0, read)
    }
}
