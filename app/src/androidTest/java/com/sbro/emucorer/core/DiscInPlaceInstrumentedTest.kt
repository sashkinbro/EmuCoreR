// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
package com.sbro.emucorer.core

import android.content.Context
import android.content.Intent
import android.graphics.PixelFormat
import android.media.ImageReader
import android.net.Uri
import android.os.Bundle
import android.os.SystemClock
import android.provider.DocumentsContract
import android.util.Log
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import java.io.File
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Test
import org.junit.runner.RunWith

/** Discs in a folder picked through the system are read where they are, with all that belongs to them. */
@RunWith(AndroidJUnit4::class)
class DiscInPlaceInstrumentedTest {
    private companion object {
        val SERIAL = Regex("S[A-Z]{3}[-_ ]?\\d{3}")
    }

    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val context: Context = instrumentation.targetContext
    private val authority = "${instrumentation.context.packageName}.documents"
    private val tree: Uri = DocumentsContract.buildTreeDocumentUri(authority, "folder")

    private fun <T> withFolder(folder: File, block: () -> T): T {
        val document = DocumentsContract.buildDocumentUri(authority, "folder")
        context.contentResolver.call(document, "grantFolderFixture", context.packageName,
            Bundle().apply { putString("folder", folder.path) })
        context.contentResolver.takePersistableUriPermission(tree, Intent.FLAG_GRANT_READ_URI_PERMISSION)
        return try { block() } finally {
            runCatching {
                context.contentResolver.releasePersistableUriPermission(tree, Intent.FLAG_GRANT_READ_URI_PERMISSION)
            }
        }
    }

    private fun uri(name: String) = DocumentsContract.buildDocumentUriUsingTree(tree, "folder/$name").toString()

    private fun names(name: String): List<String>? = DiscFiles.open(context, uri(name))?.use { files ->
        assertEquals(files.names.size, files.fds.size)
        val path = CoreRuntime.bridge.nativeMountFiles(files.names.toTypedArray(), files.fds)
        assertNotNull("$name can't be mounted", path)
        assertTrue(path, path!!.startsWith("archive://") && path.endsWith("/$name"))
        CoreRuntime.bridge.nativeUnmountArchive(path)
        files.names
    }

    @Test
    fun allFilesOfADiscAreFound() {
        // The provider is another app, so it gets a folder of its own.
        val folder = File(instrumentation.context.cacheDir, "in-place").apply { deleteRecursively(); mkdirs() }
        assumeTrue("the folder of the test app can't be written here", folder.isDirectory)
        try {
            fun file(name: String, text: String = "data") =
                File(folder, name).apply { parentFile!!.mkdirs(); writeText(text) }
            file("Game.cue", "FILE \"TRACK 1.BIN\" BINARY\n TRACK 01 MODE2/2352\nFILE \"cd/track 2.bin\" BINARY\n")
            file("track 1.bin"); file("cd/Track 2.bin"); file("Game.sbi")
            file("Renamed.cue", "FILE \"old name.bin\" BINARY\n"); file("Renamed.bin")
            file("Both.m3u", "# discs\nGame.cue\r\nRenamed.cue\n")
            file("100%20 Легенда.iso"); file("Copy.mds"); file("Copy.mdf"); file("Empty.iso"); file("Empty.sbi", "")
            withFolder(folder) {
                assertEquals(listOf("Game.cue", "TRACK 1.BIN", "cd/track 2.bin", "Game.sbi"), names("Game.cue"))
                assertEquals(listOf("Renamed.cue", "Renamed.bin"), names("Renamed.cue"))
                assertEquals(
                    setOf("Both.m3u", "Game.cue", "TRACK 1.BIN", "cd/track 2.bin", "Game.sbi", "Renamed.cue", "Renamed.bin"),
                    names("Both.m3u")!!.toSet()
                )
                assertEquals(listOf("100%20 Легенда.iso"), names("100%20 Легенда.iso"))
                assertEquals(listOf("Copy.mds", "Copy.mdf"), names("Copy.mds"))
                assertEquals(listOf("Empty.iso"), names("Empty.iso"))
                assertEquals(null, names("Missing.iso"))
            }
        } finally {
            folder.deleteRecursively()
        }
    }

    /** Opt-in: -e discFolder <folder with games> -e discBios <file> [-e discNames a.cue,b.chd]. */
    @Test
    fun realGamesStartWithoutACopy() {
        val args = InstrumentationRegistry.getArguments()
        val folder = args.getString("discFolder")?.let(::File)
        val bios = args.getString("discBios")?.let(::File)
        assumeTrue("A folder with games and a BIOS must be given", folder != null && bios != null)
        val copies = File(context.cacheDir, "ecr-cue").apply { mkdirs() }
        File(copies, "left from an earlier version").writeText("copy")
        val previous = CoreRuntime.settings.toMap()
        withFolder(folder!!) {
            try {
                args.getString("discNames")!!.split(',').forEach { name ->
                    ImageReader.newInstance(640, 480, PixelFormat.RGBA_8888, 3).use { image ->
                        CoreRuntime.settings.clear()
                        CoreRuntime.initialize(context)
                        CoreRuntime.updateSetting("Folders", "Bios", bios!!.parent!!)
                        CoreRuntime.updateSetting("Filenames", "BIOS", bios.name)
                        CoreRuntime.updateSetting("EmuCoreR", "Renderer", RendererDefaults.VULKAN.toString())
                        instrumentation.runOnMainSync { CoreRuntime.attachSurface(image.surface, 640, 480) }
                        // The library asks before any game has run.
                        val readAt = SystemClock.elapsedRealtime()
                        val mounted = CoreRuntime.mountDisc(context, uri(name))
                        assertNotNull("$name can't be mounted", mounted)
                        val known = CoreRuntime.bridge.getDiscMetadata(mounted!!)
                        CoreRuntime.bridge.nativeUnmountArchive(mounted)
                        assertTrue("$name isn't recognised: $known", SERIAL.containsMatchIn(known.orEmpty()))
                        val readTook = SystemClock.elapsedRealtime() - readAt
                        val startedAt = SystemClock.elapsedRealtime()
                        assertTrue("$name didn't start", CoreRuntime.start(uri(name), false))
                        val took = SystemClock.elapsedRealtime() - startedAt
                        val disc = CoreRuntime.discPath.orEmpty()
                        assertTrue("$name was copied: $disc", disc.startsWith("archive://"))
                        assertFalse("copies are left", copies.exists())
                        var frames = 0
                        val deadline = SystemClock.elapsedRealtime() + 15_000
                        while (frames < 200 && SystemClock.elapsedRealtime() < deadline) {
                            image.acquireLatestImage()?.use { frames++ }
                            Thread.sleep(5)
                        }
                        assertTrue("$name shows no frames: $frames", frames >= 200)
                        assertEquals(known, CoreRuntime.bridge.getDiscMetadata(disc))
                        Log.i("DiscInPlace", "$name read in $readTook ms, started in $took ms, ${known?.replace('\n', '|')}")
                        CoreRuntime.shutdown()
                        instrumentation.runOnMainSync { CoreRuntime.detachSurface() }
                    }
                }
            } finally {
                CoreRuntime.shutdown()
                instrumentation.runOnMainSync { CoreRuntime.detachSurface() }
                CoreRuntime.settings.clear()
                CoreRuntime.settings.putAll(previous)
            }
        }
    }
}
