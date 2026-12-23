package com.sbro.emucorer.core

import android.app.Application
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(manifest = Config.NONE, sdk = [35], application = Application::class)
class CrashLoggerTest {
    private var before: Thread.UncaughtExceptionHandler? = null

    @Before
    fun remember() {
        before = Thread.getDefaultUncaughtExceptionHandler()
    }

    @After
    fun restore() = Thread.setDefaultUncaughtExceptionHandler(before)

    @Test
    fun aCrashIsPassedOnOnceHoweverOftenTheLogIsSetUp() {
        var passedOn = 0
        Thread.setDefaultUncaughtExceptionHandler { _, _ -> passedOn++ }

        val context = RuntimeEnvironment.getApplication()
        repeat(3) { CrashLogger.init(context) }
        Thread.getDefaultUncaughtExceptionHandler()!!.uncaughtException(Thread.currentThread(), IllegalStateException("test"))

        assertEquals(1, passedOn)
    }

    @Test
    fun aHandlerPutAroundTheLogIsAskedOnce() {
        var asked = 0
        Thread.setDefaultUncaughtExceptionHandler(null)
        val context = RuntimeEnvironment.getApplication()
        CrashLogger.init(context)
        val log = Thread.getDefaultUncaughtExceptionHandler()
        Thread.setDefaultUncaughtExceptionHandler { thread, throwable ->
            asked++
            log?.uncaughtException(thread, throwable)
        }
        CrashLogger.init(context)
        Thread.getDefaultUncaughtExceptionHandler()!!.uncaughtException(Thread.currentThread(), IllegalStateException("test"))

        assertEquals(1, asked)
    }
}
