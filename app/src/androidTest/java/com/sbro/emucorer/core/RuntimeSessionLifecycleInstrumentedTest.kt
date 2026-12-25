// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
package com.sbro.emucorer.core

import android.content.Context
import android.graphics.PixelFormat
import android.media.ImageReader
import android.os.Handler
import android.os.HandlerThread
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.ui.emulation.EmulationCheats
import com.sbro.emucorer.ui.emulation.EmulationUiState
import com.sbro.emucorer.ui.emulation.PlayedGame
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.Callable
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class RuntimeSessionLifecycleInstrumentedTest {
    @Test
    fun realRuntimePausesRestoresSurfacesAndRestartsWithoutAdvancingPausedState() {
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        val context = instrumentation.targetContext
        assertFalse(CoreRuntime.isRunning())
        val previousSettings = CoreRuntime.settings.toMap()
        val previousRenderer = previousSettings["EmuCoreR:Renderer"]
            ?: previousSettings["EmuCore/GS:Renderer"]
            ?: RendererDefaults.defaultForHardware().toString()
        val rom = File.createTempFile("runtime-rom-", ".bin", context.cacheDir)
        val state = File.createTempFile("runtime-state-", ".rstate", context.cacheDir)
        val check = File.createTempFile("runtime-check-", ".rstate", context.cacheDir)
        val consumer = HandlerThread("RuntimeTest-ImageConsumer").apply { start() }
        val handler = Handler(consumer.looper)
        fun onUi(block: () -> Unit) = instrumentation.runOnMainSync(block)
        try {
            // Owned MIPS loop continuously changes RAM, making an unwanted
            // extra guest frame observable in a complete serialized snapshot.
            val bytes = ByteBuffer.allocate(512 * 1024).order(ByteOrder.LITTLE_ENDIAN)
            fun constant(register: Int, value: Int) {
                bytes.putInt((0xf shl 26) or (register shl 16) or (value ushr 16))
                bytes.putInt((0xd shl 26) or (register shl 21) or (register shl 16) or (value and 65535))
            }
            fun writeGpu(offset: Int, value: Int) {
                constant(8, value)
                bytes.putInt((0x2b shl 26) or (10 shl 21) or (8 shl 16) or offset)
            }
            constant(10, 0x1f801810)
            for (command in listOf(0, 0x08000001, 0x05000000, 0x06c60260, 0x07042018, 0x03000000))
                writeGpu(4, command)
            for (command in listOf(0x02ffffff, 0, (240 shl 16) or 320)) writeGpu(0, command)
            listOf(0x3c08a000, 0x24090000, 0x25290001, 0xad090000.toInt(),
                0x1000fffd, 0).forEach { bytes.putInt(it) }
            rom.writeBytes(bytes.array())
            // This instrumented process's map only, never DataStore. In
            // particular, no real memory-card paths may reach shutdown/save.
            CoreRuntime.settings.clear()
            CoreRuntime.initialize(context)
            assertTrue(CoreRuntime.updateSetting("Folders", "Bios", rom.parent!!))
            assertTrue(CoreRuntime.updateSetting("Filenames", "BIOS", rom.name))
            assertTrue(CoreRuntime.updateSetting("EmuCoreR/GPU", "PGXP", "false"))
            // The checks look for things in the states.
            CoreRuntime.applyCoreOption("ecr_Main_SaveStateCompression", "Uncompressed")
            for (restart in 0..1) {
                // An option of this game alone which the core reads only while it starts, so after a change of the renderer too.
                if (restart == 1) CoreRuntime.applyCoreOption("ecr_Console_Enable8MBRAM", "true")
                assertTrue(CoreRuntime.start("", biosOnly = true))
                for ((index, renderer) in listOf(RendererDefaults.SOFTWARE,
                    RendererDefaults.VULKAN, RendererDefaults.OPENGL).withIndex()) {
                    CoreRuntime.pause()
                    assertTrue(CoreRuntime.restartWithRenderer(renderer))
                    assertTrue("BIOS-only renderer change did not reach the native session",
                        CoreRuntime.diagnostics().contains("\"renderer\":${RendererDefaults.toCoreRenderer(renderer)}"))
                    val width = 64 + index * 32
                    val frames = AtomicInteger()
                    ImageReader.newInstance(width, 96, PixelFormat.RGBA_8888, 3).use { reader ->
                        reader.setOnImageAvailableListener({ source ->
                            source.acquireLatestImage()?.use { frames.incrementAndGet() }
                        }, handler)
                        onUi { CoreRuntime.attachSurface(reader.surface, width, 96) }
                        try {
                            CoreRuntime.resume()
                            val deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(10)
                            while (frames.get() < 3 && System.nanoTime() < deadline) Thread.sleep(5)
                            assertTrue("renderer $renderer restart $restart did not present", frames.get() >= 3)
                            if (restart == 0 && index == 0) {
                                CoreRuntime.setPerformanceMetricsEnabled(false, false)
                                assertTrue(CoreRuntime.performanceMetricsSnapshot() == null)
                                CoreRuntime.setPerformanceMetricsEnabled(true, true)
                                val metricsDeadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(5)
                                while (CoreRuntime.performanceMetricsSnapshot() == null && System.nanoTime() < metricsDeadline)
                                    Thread.sleep(10)
                                val metrics = CoreRuntime.performanceMetricsSnapshot()
                                assertTrue("enabling metrics did not publish a sample", metrics != null)
                                // The first screens of the BIOS stand still, so there may be no new picture of the game.
                                val (fps, vps) = metrics!!.lineSequence().take(2).map { it.toDouble() }.toList()
                                assertTrue("metrics returned invalid frame rates: $fps, $vps", vps > 0.0 && fps >= 0.0 && fps <= vps + 1.0)
                                CoreRuntime.setPerformanceMetricsEnabled(false, false)
                                assertTrue("disabled metrics retained their sample", CoreRuntime.performanceMetricsSnapshot() == null)
                            }
                            if (restart == 0 && index == 1) checkWidescreenPatch(context, check, frames)
                            assertTrue(CoreRuntime.saveState(state.absolutePath))
                            assertEquals("memory of the console with renderer $renderer, state of ${state.length()} bytes",
                                restart == 1, state.length() > 8L * 1024 * 1024)
                            val beforeReload = frames.get()
                            assertTrue(CoreRuntime.loadState(state.absolutePath))
                            val reloadDeadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(10)
                            while (frames.get() < beforeReload + 5 && System.nanoTime() < reloadDeadline)
                                Thread.sleep(5)
                            assertTrue("live state reload did not resume frame/audio output",
                                frames.get() >= beforeReload + 5)
                            CoreRuntime.pause()
                            assertTrue(CoreRuntime.isRunning())
                            assertTrue(CoreRuntime.saveState(state.absolutePath))
                            val paused = state.readBytes()
                            Thread.sleep(100)
                            assertTrue(CoreRuntime.saveState(check.absolutePath))
                            assertSameState("guest advanced while paused", paused, check.readBytes())
                            if (index == 0) repeat(3) {
                                assertTrue(CoreRuntime.restartWithRenderer(renderer))
                                assertTrue(CoreRuntime.saveState(check.absolutePath))
                                assertSameState("paused renderer restart advanced the guest", paused, check.readBytes())
                            }
                            if (index == 0) {
                                // As on a full storage: the state of the game can't be kept, so the game has to go on as it is.
                                val inTheWay = File(context.cacheDir, "renderer-switch.rstate/file")
                                assertTrue(inTheWay.parentFile!!.mkdirs() && inTheWay.createNewFile())
                                val session = CoreRuntime.sessionNumber
                                try {
                                    assertFalse(CoreRuntime.restartWithRenderer(renderer))
                                } finally {
                                    inTheWay.parentFile!!.deleteRecursively()
                                }
                                assertEquals("the session was replaced", session, CoreRuntime.sessionNumber)
                                assertTrue(CoreRuntime.saveState(check.absolutePath))
                                assertSameState("a refused renderer restart changed the game", paused, check.readBytes())
                                assertTrue(CoreRuntime.restartWithRenderer(renderer))
                                assertNotEquals("the achievements aren't told of the new session", session, CoreRuntime.sessionNumber)
                            }
                            check.writeBytes(byteArrayOf(0, 1, 2))
                            assertFalse(CoreRuntime.loadState(check.absolutePath))
                            assertTrue(CoreRuntime.saveState(check.absolutePath))
                            assertSameState("rejected load changed the paused state", paused, check.readBytes())
                            onUi { CoreRuntime.detachSurface() }
                            assertTrue(CoreRuntime.loadState(state.absolutePath))
                        } finally {
                            onUi { CoreRuntime.detachSurface() }
                            reader.setOnImageAvailableListener(null, null)
                            // Drain callbacks queued before releasing their reader.
                            val drained = CountDownLatch(1)
                            handler.post { drained.countDown() }
                            assertTrue(drained.await(5, TimeUnit.SECONDS))
                        }
                    }
                }
                val frameWorker = Thread.getAllStackTraces().keys.single {
                    it.name == "EmuCoreR-Frame"
                }
                if (restart == 0) {
                    // Cancellation of a lifecycle caller must not abandon the
                    // native owner or consume that caller's interrupt status.
                    Thread.currentThread().interrupt()
                    try {
                        CoreRuntime.shutdown()
                        assertTrue("shutdown swallowed caller interruption",
                            Thread.currentThread().isInterrupted)
                    } finally {
                        Thread.interrupted() // Leave the instrumentation runner clean.
                    }
                } else {
                    CoreRuntime.shutdown()
                }
                assertFalse("shutdown returned with a live frame worker", frameWorker.isAlive)
                assertFalse(CoreRuntime.isRunning())
                assertFalse(CoreRuntime.saveState(check.absolutePath))
            }
            // Three simultaneous launch requests must replace sessions in
            // sequence, never publish several workers over one native handle.
            val callers = Executors.newFixedThreadPool(3)
            val launch = CountDownLatch(1)
            try {
                val results = (0..2).map {
                    callers.submit(Callable {
                        launch.await()
                        CoreRuntime.start("", biosOnly = true)
                    })
                }
                launch.countDown()
                results.forEach { assertTrue(it.get(15, TimeUnit.SECONDS)) }
                assertTrue(CoreRuntime.isRunning())
                assertTrue("concurrent starts left multiple frame workers",
                    Thread.getAllStackTraces().keys.count { it.name == "EmuCoreR-Frame" } == 1)
                CoreRuntime.shutdown()
                assertFalse(Thread.getAllStackTraces().keys.any { it.name == "EmuCoreR-Frame" })
            } finally {
                callers.shutdown()
                assertTrue(callers.awaitTermination(15, TimeUnit.SECONDS))
            }
        } finally {
            CoreRuntime.setPerformanceMetricsEnabled(false, false)
            CoreRuntime.shutdown()
            CoreRuntime.dropSessionCoreOptions { _, _ -> }
            CoreRuntime.detachSurface()
            CoreRuntime.updateSetting("EmuCoreR", "Renderer", previousRenderer)
            CoreRuntime.settings.clear()
            CoreRuntime.settings.putAll(previousSettings)
            CoreRuntime.initialize(instrumentation.targetContext)
            consumer.quitSafely()
            consumer.join(5_000)
            rom.delete()
            state.delete()
            check.delete()
        }
    }

    /** From the files of the patches folder to the memory of the console: only the part for 16:9 of the right file. */
    private fun checkWidescreenPatch(context: Context, state: File, frames: AtomicInteger) {
        val directory = EmulatorStorage.patchesDir(context, AppPreferences(context).getEmulatorDataPathSync())
        fun codes(address: Int, words: List<Int>) = words.withIndex().joinToString("\n") { (index, word) ->
            "%08X %04X".format(0x80000000.toInt() or (address + index * 2), word)
        }
        fun runAndSave(): ByteArray {
            val until = frames.get() + 10
            val deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(10)
            while (frames.get() < until && System.nanoTime() < deadline) Thread.sleep(5)
            assertTrue(CoreRuntime.saveState(state.absolutePath))
            return state.readBytes()
        }
        fun ByteArray.has(words: List<Int>): Boolean {
            val bytes = words.flatMap { listOf(it.toByte(), (it shr 8).toByte()) }.toByteArray()
            return (0..size - bytes.size).any { at -> bytes.indices.all { this[at + it] == bytes[it] } }
        }
        val wide = listOf(0x7A31, 0x1C95, 0x5EE7, 0x2B4D)
        val fast = listOf(0x6D13, 0x3FA9, 0x4C71, 0x18E5)
        val otherRevision = listOf(0x59B3, 0x2E6F, 0x7D07, 0x34C1)
        val files = mapOf(
            "TEST-54321.cht" to "[60 FPS]\nType = Gameshark\n${codes(0x100000, fast)}\n" +
                "[16:9]\nType = Gameshark\nOverrideAspectRatio = 16:9\nDisableWidescreenRendering = true\n${codes(0x100100, wide)}\n",
            "TEST-54321_0123456789ABCDEF.cht" to
                "[16:9]\nType = Gameshark\nOverrideAspectRatio = 16:9\n${codes(0x100200, otherRevision)}\n"
        ).mapKeys { File(directory, it.key) }
        try {
            directory.mkdirs()
            files.forEach { (file, text) -> file.writeText(text) }
            var ui = EmulationUiState(widescreenPatches = false, aspectRatio = 1)
            val cheats = EmulationCheats(context, CoroutineScope(Dispatchers.IO), { PlayedGame(serial = "TEST-54321") },
                { ui }, {}, { true })
            runBlocking { cheats.sync() }
            assertFalse("a patch while they are off", runAndSave().has(wide))
            ui = ui.copy(widescreenPatches = true)
            runBlocking { cheats.sync() }
            assertEquals(1, cheats.activePatchCount)
            val patched = runAndSave()
            assertTrue("no patch in the memory of the console", patched.has(wide))
            assertFalse("the patch for 60 frames a second too", patched.has(fast))
            assertFalse("the patch of another revision too", patched.has(otherRevision))
            ui = ui.copy(widescreenPatches = false)
            runBlocking { cheats.sync() }
            assertEquals(0, cheats.activePatchCount)
        } finally {
            files.keys.forEach { it.delete() }
            CoreRuntime.clearCheats()
        }
    }

    // Names the part of the state that differs.
    private fun assertSameState(message: String, expected: ByteArray, actual: ByteArray) {
        if (expected.contentEquals(actual)) return
        val at = expected.indices.firstOrNull { it >= actual.size || expected[it] != actual[it] } ?: expected.size
        val sections = listOf("System", "CPU", "Bus", "DMA", "InterruptController", "GPU", "GPU-VRAM", "CDROM", "Pad",
            "Timers", "SPU", "MDEC", "SIO", "Events", "Overclock")
        val text = String(expected, 0, at, Charsets.ISO_8859_1)
        val section = sections.maxByOrNull { text.lastIndexOf("${it.length.toChar()}\u0000\u0000\u0000$it") }!!
        fun near(bytes: ByteArray) = (maxOf(0, at - 48) until minOf(bytes.size, at + 16))
            .joinToString("") { "%02x".format(bytes[it]) }
        fail("$message: sizes ${expected.size}/${actual.size}, first at $at after the marker of $section, " +
            "expected ${near(expected)}, actual ${near(actual)}")
    }
}
