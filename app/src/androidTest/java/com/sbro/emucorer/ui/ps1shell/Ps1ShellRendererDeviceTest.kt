package com.sbro.emucorer.ui.ps1shell

import android.graphics.Bitmap
import android.graphics.Color
import android.opengl.EGL14
import android.opengl.EGLConfig
import android.opengl.EGLContext
import android.opengl.EGLDisplay
import android.opengl.EGLSurface
import android.opengl.GLES30
import android.os.SystemClock
import android.view.InputDevice
import android.view.MotionEvent
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import com.sbro.emucorer.ps1ui.Ps1ShellHost
import com.sbro.emucorer.ps1ui.Ps1ShellNative
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.CopyOnWriteArrayList

/** The shell's renderer without its screen: it draws into an off-screen surface on the test's own thread. */
@RunWith(AndroidJUnit4::class)
class Ps1ShellRendererDeviceTest {

    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val display: EGLDisplay = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY)
    private var surface: EGLSurface = EGL14.EGL_NO_SURFACE
    private var glContext: EGLContext = EGL14.EGL_NO_CONTEXT
    private val launches = CopyOnWriteArrayList<Pair<String, Int?>>()
    private val deleted = CopyOnWriteArrayList<String>()

    @Before
    fun start() {
        EGL14.eglInitialize(display, IntArray(1), 0, IntArray(1), 0)
        val configs = arrayOfNulls<EGLConfig>(1)
        EGL14.eglChooseConfig(
            display,
            intArrayOf(
                EGL14.EGL_RENDERABLE_TYPE, 0x40, EGL14.EGL_SURFACE_TYPE, EGL14.EGL_PBUFFER_BIT,
                EGL14.EGL_RED_SIZE, 8, EGL14.EGL_GREEN_SIZE, 8, EGL14.EGL_BLUE_SIZE, 8, EGL14.EGL_NONE
            ), 0, configs, 0, 1, IntArray(1), 0
        )
        surface = EGL14.eglCreatePbufferSurface(
            display, configs[0], intArrayOf(EGL14.EGL_WIDTH, WIDTH, EGL14.EGL_HEIGHT, HEIGHT, EGL14.EGL_NONE), 0
        )
        glContext = EGL14.eglCreateContext(
            display, configs[0], EGL14.EGL_NO_CONTEXT, intArrayOf(EGL14.EGL_CONTEXT_CLIENT_VERSION, 3, EGL14.EGL_NONE), 0
        )
        assertTrue(EGL14.eglMakeCurrent(display, surface, surface, glContext))

        Ps1ShellHost.setGameLaunchListener { launches += it to null }
        Ps1ShellHost.setSaveLaunchListener { path, slot -> launches += path to slot }
        Ps1ShellHost.setDeleteSaveListener { deleted += it }
        Ps1ShellNative.nativeSetRecentGames(emptyArray())
        games(emptyList())
        saves(emptyList())
        assertTrue(Ps1ShellNative.nativeInit())
        Ps1ShellNative.nativeResize(WIDTH, HEIGHT)
        Ps1ShellNative.nativeTriggerTransition(1)
    }

    @After
    fun stop() {
        games(emptyList())
        saves(emptyList())
        Ps1ShellNative.nativeShutdown()
        Ps1ShellHost.setGameLaunchListener(null)
        Ps1ShellHost.setSaveLaunchListener(null)
        Ps1ShellHost.setDeleteSaveListener(null)
        EGL14.eglMakeCurrent(display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT)
        EGL14.eglDestroySurface(display, surface)
        EGL14.eglDestroyContext(display, glContext)
    }

    private class Game(val path: String, val cover: String = "", val discs: List<String> = listOf(path), val saveSlot: Int = -1, val savePath: String = "")

    private fun games(list: List<Game>) = Ps1ShellNative.nativeSetGames(
        titles = Array(list.size) { "Game ${list[it].path}" },
        paths = Array(list.size) { list[it].path },
        serials = Array(list.size) { "SCES-00000" },
        covers = Array(list.size) { list[it].cover },
        sizes = Array(list.size) { "1 MB" },
        dates = Array(list.size) { "" },
        saveCounts = IntArray(list.size) { if (list[it].saveSlot >= 0) 1 else 0 },
        latestSaveSlots = IntArray(list.size) { list[it].saveSlot },
        latestSavePaths = Array(list.size) { list[it].savePath },
        discCounts = IntArray(list.size) { list[it].discs.size },
        discLabelsPacked = Array(list.size) { i -> list[i].discs.indices.joinToString("\n") { "Disc ${it + 1}" } },
        discPathsPacked = Array(list.size) { list[it].discs.joinToString("\n") }
    )

    private fun saves(list: List<Pair<String, String>>) = Ps1ShellNative.nativeSetSaves(
        titles = Array(list.size) { "Save $it" },
        slots = Array(list.size) { "Slot" },
        slotNums = IntArray(list.size) { it + 1 },
        dates = Array(list.size) { "" },
        sizes = Array(list.size) { "" },
        serials = Array(list.size) { "" },
        previews = Array(list.size) { "" },
        savePaths = Array(list.size) { list[it].first },
        gamePaths = Array(list.size) { list[it].second }
    )

    private fun draw(ms: Long = 0) {
        val end = SystemClock.uptimeMillis() + ms
        do {
            Ps1ShellNative.nativeDraw()
            GLES30.glFinish()
        } while (SystemClock.uptimeMillis() < end)
    }

    private fun key(vararg keys: Int) = keys.forEach { Ps1ShellNative.nativeKey(it) }

    /** Draws until [done]; the launch animation alone takes over a second. */
    private fun drawUntil(what: String, done: () -> Boolean) {
        val end = SystemClock.uptimeMillis() + 15_000
        while (!done()) {
            assertTrue(what, SystemClock.uptimeMillis() < end)
            draw()
            instrumentation.waitForIdleSync()
        }
    }

    private class Place(val screen: Int, val tab: Int, val saveSlot: Int, val game: String)

    private fun place(): Place {
        draw()
        val path = arrayOf("")
        val at = Ps1ShellNative.nativeGetPlace(path)!!
        return Place(at[0], at[2], at[3], path[0])
    }

    private val library = List(60) { Game("/g/%02d".format(it)) }

    @Test
    fun comesBackToTheSameGameThoughTheLibraryLoadsLater() {
        Ps1ShellNative.nativeSetRecentGames(arrayOf("/g/05", "/g/33"))
        Ps1ShellNative.nativeSetPlace(1, 0, 0, 0, "/g/33")
        assertEquals("kept while there is no library", "/g/33", place().game)
        games(library)
        place().let {
            assertEquals(1, it.screen)
            assertEquals("the All tab", 0, it.tab)
            assertEquals("/g/33", it.game)
        }
        // The order of the recent games changes after a game; the focus stays.
        Ps1ShellNative.nativeSetRecentGames(arrayOf("/g/33", "/g/05"))
        assertEquals("/g/33", place().game)

        Ps1ShellNative.nativeSetPlace(1, 0, 1, 0, "/g/05")
        place().let {
            assertEquals("the Recent tab", 1, it.tab)
            assertEquals("/g/05", it.game)
        }
        // A game that is not among the recent ones is found in the whole library.
        Ps1ShellNative.nativeSetPlace(1, 0, 1, 0, "/g/40")
        place().let {
            assertEquals(0, it.tab)
            assertEquals("/g/40", it.game)
        }
    }

    @Test
    fun continuesOnTheDiscTheSaveBelongsTo() {
        games(listOf(Game("/g/set1", discs = listOf("/g/set1", "/g/set2"), saveSlot = 3, savePath = "/g/set2")))
        Ps1ShellNative.nativeSetPlace(1, 0, 0, 0, "/g/set1")
        draw()
        key(Ps1ShellHost.KEY_SECONDARY)
        drawUntil("launched") { launches.isNotEmpty() }
        assertEquals(listOf<Pair<String, Int?>>("/g/set2" to 3), launches.toList())
    }

    @Test
    fun theSaveThatWasAskedAboutIsTheOneDeleted() {
        saves(listOf("/s/a" to "/g/1", "/s/b" to "/g/1"))
        Ps1ShellNative.nativeSetPlace(2, 1, 0, 0, "")
        draw()
        key(Ps1ShellHost.KEY_SECONDARY)
        // A new save lands in front of it while the question is on screen.
        saves(listOf("/s/new" to "/g/1", "/s/a" to "/g/1", "/s/b" to "/g/1"))
        draw()
        key(Ps1ShellHost.KEY_LEFT, Ps1ShellHost.KEY_CONFIRM)
        instrumentation.waitForIdleSync()
        assertEquals(listOf("/s/a"), deleted.toList())
    }

    @Test
    fun theSavesOfEveryDiscAreAmongTheGamesSavesAndThePadReachesTheNextPage() {
        games(listOf(Game("/g/set1", discs = listOf("/g/set1", "/g/set2"))))
        saves(List(18) { "/s/$it" to if (it == 17) "/g/set2" else "/g/set1" } + ("/s/other" to "/g/x"))
        Ps1ShellNative.nativeSetPlace(1, 0, 0, 0, "/g/set1")
        draw()
        // Options, then "Saves" (no Continue here: start, saves, ...).
        key(Ps1ShellHost.KEY_OPTIONS, Ps1ShellHost.KEY_DOWN, Ps1ShellHost.KEY_CONFIRM)
        assertEquals(2, place().screen)
        // Three rows to a page.
        repeat(3) { key(Ps1ShellHost.KEY_DOWN) }
        key(Ps1ShellHost.KEY_RIGHT, Ps1ShellHost.KEY_RIGHT)
        draw()
        // The third save of the second page is the one of disc 2, the last of the game.
        key(Ps1ShellHost.KEY_SECONDARY, Ps1ShellHost.KEY_LEFT, Ps1ShellHost.KEY_CONFIRM)
        instrumentation.waitForIdleSync()
        assertEquals(listOf("/s/17"), deleted.toList())
    }

    @Test
    fun aSlowTapStillTapsAndALongPressOpensTheOptions() {
        games(library)
        Ps1ShellNative.nativeSetPlace(0, 0, 0, 0, "")
        draw()
        // The first row of the main menu, held for longer than a long press takes: nothing is there for one.
        val x = 0.15f
        val y = 0.28f
        Ps1ShellNative.nativeTouchDown(x, y)
        Ps1ShellNative.nativeTouchLongPress(x, y)
        Ps1ShellNative.nativeTouchUp(x, y)
        assertEquals("the games screen is open", 1, place().screen)
        // The third row of the list; the finger going up must not launch it.
        Ps1ShellNative.nativeTouchDown(0.3f, 0.49f)
        Ps1ShellNative.nativeTouchLongPress(0.3f, 0.49f)
        Ps1ShellNative.nativeTouchUp(0.3f, 0.49f)
        val held = place().game
        assertTrue(held, held != "/g/00")
        draw(1800)
        instrumentation.waitForIdleSync()
        assertTrue("nothing is launched: $launches", launches.isEmpty())
        // The options are open: the first one starts the game.
        key(Ps1ShellHost.KEY_CONFIRM)
        drawUntil("launched") { launches.isNotEmpty() }
        assertEquals(held, launches.single().first)
    }

    @Test
    fun theListGoesOnAfterAFlickAndAFingerStopsIt() {
        games(library)
        Ps1ShellNative.nativeSetPlace(1, 0, 0, 0, "/g/00")
        draw()
        fun rowUnder(): String {
            // The first tap may only stop the list, the second one picks the row.
            repeat(2) {
                Ps1ShellNative.nativeTouchDown(0.3f, 0.5f)
                Ps1ShellNative.nativeTouchUp(0.3f, 0.5f)
            }
            return place().game
        }
        Ps1ShellNative.nativeTouchDown(0.3f, 0.8f)
        var y = 0.8f
        repeat(12) {
            y -= 0.03f
            Ps1ShellNative.nativeTouchMove(0.3f, y)
            draw()
            SystemClock.sleep(8)
        }
        Ps1ShellNative.nativeTouchUp(0.3f, y)
        draw(700)
        // The finger moved the list by 195 px, 3.3 rows; the row under the middle was about the third.
        val after = rowUnder().removePrefix("/g/").toInt()
        assertTrue("row $after", after >= 9)
        assertTrue("$launches", launches.isEmpty())
        draw(500)
        assertEquals("stopped", after, rowUnderAgain())
    }

    private fun rowUnderAgain(): Int = place().game.removePrefix("/g/").toInt()

    @Test
    fun aCoverAppearsWithoutHoldingAFrame() {
        val file = File(instrumentation.targetContext.cacheDir, "ps1-cover-test.png")
        file.outputStream().use {
            Bitmap.createBitmap(1400, 1400, Bitmap.Config.ARGB_8888).apply { eraseColor(Color.GREEN) }
                .compress(Bitmap.CompressFormat.PNG, 100, it)
        }
        try {
            games(listOf(Game("/g/1", cover = file.path)))
            Ps1ShellNative.nativeSetPlace(1, 0, 0, 0, "/g/1")
            drawUntil("the cover is on screen") { green() > 500 }
            // Without the file it cannot be read again: it is kept, not decoded for every frame.
            assertTrue(file.delete())
            draw(300)
            assertTrue(green() > 500)
        } finally {
            file.delete()
        }
    }

    private fun green(): Int {
        val pixels = ByteBuffer.allocateDirect(WIDTH * HEIGHT * 4).order(ByteOrder.nativeOrder())
        Ps1ShellNative.nativeDraw()
        GLES30.glReadPixels(0, 0, WIDTH, HEIGHT, GLES30.GL_RGBA, GLES30.GL_UNSIGNED_BYTE, pixels)
        var count = 0
        for (i in 0 until WIDTH * HEIGHT) {
            val r = pixels.get(i * 4).toInt() and 0xFF
            val g = pixels.get(i * 4 + 1).toInt() and 0xFF
            val b = pixels.get(i * 4 + 2).toInt() and 0xFF
            if (g > 230 && r < 60 && b < 60) count++
        }
        return count
    }

    @Test
    fun aHeldHatRepeatsUntilItIsLetGo() {
        val keys = CopyOnWriteArrayList<Int>()
        fun hat(y: Float) = instrumentation.runOnMainSync {
            val now = SystemClock.uptimeMillis()
            val pointer = MotionEvent.PointerProperties().apply { id = 0 }
            val at = MotionEvent.PointerCoords().apply { setAxisValue(MotionEvent.AXIS_HAT_Y, y) }
            val event = MotionEvent.obtain(
                now, now, MotionEvent.ACTION_MOVE, 1, arrayOf(pointer), arrayOf(at), 0, 0, 1f, 1f, 0, 0,
                InputDevice.SOURCE_JOYSTICK, 0
            )
            Ps1ShellHost.handleMotionEvent(event)
            event.recycle()
        }
        try {
            instrumentation.runOnMainSync { Ps1ShellHost.setKeyListener { keys += it } }
            hat(1f)
            assertEquals(listOf(Ps1ShellHost.KEY_DOWN), keys.toList())
            SystemClock.sleep(1000)
            assertTrue("${keys.size}", keys.size in 4..8)
            hat(0f)
            val count = keys.size
            SystemClock.sleep(500)
            assertEquals(count, keys.size)

            hat(-1f)
            instrumentation.runOnMainSync { Ps1ShellHost.releaseAxis() }
            SystemClock.sleep(600)
            assertEquals(count + 1, keys.size)
            assertEquals(Ps1ShellHost.KEY_UP, keys.last())
        } finally {
            instrumentation.runOnMainSync { Ps1ShellHost.setKeyListener(null) }
        }
    }

    private companion object {
        const val WIDTH = 1280
        const val HEIGHT = 720
    }
}
