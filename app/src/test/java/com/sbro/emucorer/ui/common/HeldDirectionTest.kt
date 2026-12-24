package com.sbro.emucorer.ui.common

import android.os.Looper
import android.view.InputDevice
import android.view.MotionEvent
import com.sbro.emucorer.ps1ui.Ps1ShellHost
import java.time.Duration
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config

/** One push of a stick is one step, and a direction that is held goes on by itself. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
class HeldDirectionTest {
    private val steps = mutableListOf<Any>()
    private val token = Any()

    @After fun tidyUp() {
        GamepadUiInputRouter.unregisterNavigation(token)
        Ps1ShellHost.setKeyListener(null)
    }

    private fun pass(ms: Long) = shadowOf(Looper.getMainLooper()).idleFor(Duration.ofMillis(ms))

    private fun event(axis: Int, value: Float): MotionEvent {
        val pointer = MotionEvent.PointerProperties().apply { id = 0 }
        val at = MotionEvent.PointerCoords().apply { setAxisValue(axis, value) }
        return MotionEvent.obtain(
            0, 0, MotionEvent.ACTION_MOVE, 1, arrayOf(pointer), arrayOf(at), 0, 0, 1f, 1f, 0, 0,
            InputDevice.SOURCE_JOYSTICK, 0
        )
    }

    private fun screens(axis: Int, value: Float) = GamepadUiInputRouter.handleMotionEvent(event(axis, value))
    private fun shell(value: Float) = Ps1ShellHost.handleMotionEvent(event(MotionEvent.AXIS_Y, value))

    @Test fun aStickOnItsWayIsNotLeftToTheSystem() {
        GamepadUiInputRouter.registerNavigation(token, onMove = { steps += it; true })
        listOf(0.3f, 0.52f, 0.6f).forEach { assertTrue("$it", screens(MotionEvent.AXIS_Y, it)) }
        assertEquals(0, steps.size)
        listOf(0.7f, 1f, 0.9f, 0.5f).forEach { assertTrue("$it", screens(MotionEvent.AXIS_Y, it)) }
        assertEquals(listOf<Any>(GamepadUiDirection.Down), steps)
    }

    @Test fun aHeldHatGoesOnUntilItIsLetGo() {
        GamepadUiInputRouter.registerNavigation(token, onMove = { steps += it; true })
        screens(MotionEvent.AXIS_HAT_Y, 1f)
        pass(300)
        assertEquals(1, steps.size)
        pass(700)
        assertTrue("${steps.size}", steps.size in 4..7)
        screens(MotionEvent.AXIS_HAT_Y, 0f)
        val count = steps.size
        pass(1000)
        assertEquals(count, steps.size)

        screens(MotionEvent.AXIS_HAT_Y, 1f)
        GamepadUiInputRouter.releaseAxis()
        pass(1000)
        assertEquals(count + 1, steps.size)
    }

    @Test fun withoutAScreenTheSystemGetsTheStick() {
        assertFalse(screens(MotionEvent.AXIS_Y, 0.3f))
        assertFalse(screens(MotionEvent.AXIS_Y, 1f))
        pass(1000)
        assertFalse(screens(MotionEvent.AXIS_Y, 0f))
    }

    @Test fun theShellTakesOneStepForOnePush() {
        Ps1ShellHost.setKeyListener { steps += it }
        listOf(0.4f, 0.52f, 0.6f, 0.5f, 0.6f, 0.45f, 0.58f).forEach { assertTrue("$it", shell(it)) }
        assertEquals(listOf<Any>(Ps1ShellHost.KEY_DOWN), steps)
        shell(0.2f)
        shell(-1f)
        assertEquals(listOf<Any>(Ps1ShellHost.KEY_DOWN, Ps1ShellHost.KEY_UP), steps)
    }
}
