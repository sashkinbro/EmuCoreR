// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later
package com.sbro.emucorer.core

import android.content.Context
import android.net.Uri
import android.os.ParcelFileDescriptor
import android.provider.DocumentsContract
import android.provider.OpenableColumns
import android.util.Log
import java.io.Closeable
import java.io.IOException

/** A folder the player has picked, or one below it. It is listed once: asked file by file, a large library takes seconds. */
internal class DocumentFolder(private val context: Context, private val tree: Uri, private val id: String) {
    private class Child(val uri: Uri, val id: String, val isFolder: Boolean)

    private val listed = HashMap<String, Map<String, Child>>()

    private fun children(folderId: String): Map<String, Child> = listed.getOrPut(folderId) {
        val found = HashMap<String, Child>()
        val columns = arrayOf(
            DocumentsContract.Document.COLUMN_DOCUMENT_ID,
            DocumentsContract.Document.COLUMN_DISPLAY_NAME,
            DocumentsContract.Document.COLUMN_MIME_TYPE
        )
        try {
            context.contentResolver.query(
                DocumentsContract.buildChildDocumentsUriUsingTree(tree, folderId), columns, null, null, null
            )?.use { cursor ->
                while (cursor.moveToNext()) {
                    val child = cursor.getString(0) ?: continue
                    val name = cursor.getString(1) ?: continue
                    found[name.lowercase()] = Child(
                        DocumentsContract.buildDocumentUriUsingTree(tree, child), child,
                        cursor.getString(2) == DocumentsContract.Document.MIME_TYPE_DIR
                    )
                }
            }
        } catch (error: Exception) {
            // The disc itself may be readable all the same.
            Log.w("DocumentFolder", "The folder can't be listed: $folderId", error)
        }
        found
    }

    /** The file a cue sheet or a playlist in this folder calls [name]. */
    fun find(name: String): Uri? {
        if (name.startsWith('/') || Regex("^[A-Za-z]:").containsMatchIn(name)) return null
        var folder = id
        val parts = name.replace('\\', '/').split('/').filter { it.isNotBlank() && it != "." }
        parts.forEachIndexed { index, part ->
            if (part == "..") {
                folder = DocumentPathResolver.parentDocumentId(folder) ?: return null
                return@forEachIndexed
            }
            val child = children(folder)[part.lowercase()] ?: return null
            if (index == parts.lastIndex) return child.uri.takeUnless { child.isFolder }
            if (!child.isFolder) return null
            folder = child.id
        }
        return null
    }
}

/**
 * The files of a disc in a folder the player has picked through the system. Such a folder has no path the core could
 * open, so its files are opened here and the core reads them where they are, instead of a copy of the whole disc.
 */
internal class DiscFiles private constructor(
    /** What the core calls each file, the one to start from first. */
    val names: List<String>,
    private val descriptors: List<ParcelFileDescriptor>
) : Closeable {
    val fds: IntArray get() = IntArray(descriptors.size) { descriptors[it].fd }

    override fun close() = descriptors.forEach { val _ = runCatching { it.close() } }

    private class Collector(private val context: Context, private val folder: DocumentFolder?) {
        val files = LinkedHashMap<String, Uri>()

        fun find(name: String): Uri? = folder?.find(name)

        fun add(name: String, uri: Uri) {
            if (files.size >= MAX_FILES) throw IOException("Too many files for one disc")
            files[name] = uri
            val base = name.substringBeforeLast('.', name)
            when (name.substringAfterLast('.', "").lowercase()) {
                "cue" -> {
                    DocumentPathResolver.cueReferences(readText(uri)).forEach { track ->
                        // Without the first track the core tries the name of the sheet, as many have been renamed.
                        find(track)?.let { files[track] = it }
                    }
                    addIfThere("$base.bin")
                }
                "m3u" -> readText(uri).lineSequence()
                    .map { it.trim().removePrefix("\uFEFF") }
                    .filter { it.isNotEmpty() && !it.startsWith('#') && !it.endsWith(".m3u", ignoreCase = true) }
                    .forEach { disc -> if (disc !in files) find(disc)?.let { add(disc, it) } }
                "mds" -> addIfThere("$base.mdf")
                "pbp" -> (1..MAX_DISCS).forEach { addIfThere("${base}_$it.sbi") }
            }
            // What the core looks for next to an image: the protection of some European games, and patches.
            addIfThere("$base.sbi")
            addIfThere("$base.ppf")
        }

        private fun addIfThere(name: String) {
            if (name !in files) find(name)?.let { files[name] = it }
        }

        private fun readText(uri: Uri): String = context.contentResolver.openInputStream(uri)
            ?.bufferedReader()?.use(DocumentPathResolver::readLimitedCueText)
            ?: throw IOException("No text in $uri")
    }

    companion object {
        private const val TAG = "DiscFiles"
        private const val MAX_FILES = 256
        private const val MAX_DISCS = 8

        /** Null if the files can't be read in place, as those of a cloud that sends them as a stream. */
        fun open(context: Context, path: String): DiscFiles? {
            if (!path.startsWith("content://")) return null
            val names = ArrayList<String>()
            val opened = ArrayList<ParcelFileDescriptor>()
            return try {
                val uri = Uri.parse(path)
                val folder = DocumentPathResolver.findDocumentFolder(context, uri)
                    ?.let { (tree, id) -> DocumentFolder(context, tree, id) }
                val collector = Collector(context, folder)
                collector.add(displayName(context, uri), uri)
                collector.files.forEach { (name, file) ->
                    val descriptor = context.contentResolver.openFileDescriptor(file, "r")
                        ?: throw IOException("No descriptor for $file")
                    if (descriptor.statSize == 0L && names.isNotEmpty()) {
                        // An empty file next to the disc is as good as none.
                        descriptor.close()
                    } else {
                        names += name
                        opened += descriptor
                    }
                }
                DiscFiles(names, opened)
            } catch (error: Exception) {
                Log.w(TAG, "The disc can't be read in place: $path", error)
                opened.forEach { val _ = runCatching { it.close() } }
                null
            }
        }

        private fun displayName(context: Context, uri: Uri): String {
            val name = context.contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)
                ?.use { if (it.moveToFirst()) it.getString(0) else null }
            return (name?.takeIf(String::isNotBlank) ?: DocumentPathResolver.getDisplayName(context, uri.toString()))
                .replace('/', '_').replace('\\', '_')
        }
    }
}
