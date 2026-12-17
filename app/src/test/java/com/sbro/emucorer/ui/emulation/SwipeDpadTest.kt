package com.sbro.emucorer.ui.emulation

import org.junit.Assert.assertArrayEquals
import org.junit.Test

/** The second display's touchpad works as a D-pad in digital-pad games: up, right, down, left. */
class SwipeDpadTest {
    private fun dirs(dx: Float, dy: Float) = swipeDpadDirections(dx, dy, deadzone = 10f)

    @Test
    fun insideDeadzonePressesNothing() {
        assertArrayEquals(booleanArrayOf(false, false, false, false), dirs(6f, -5f))
    }

    @Test
    fun straightSwipesPressOneArrow() {
        assertArrayEquals(booleanArrayOf(true, false, false, false), dirs(0f, -30f))
        assertArrayEquals(booleanArrayOf(false, true, false, false), dirs(30f, 2f))
        assertArrayEquals(booleanArrayOf(false, false, true, false), dirs(-3f, 30f))
        assertArrayEquals(booleanArrayOf(false, false, false, true), dirs(-30f, 0f))
    }

    @Test
    fun diagonalSwipePressesTwoArrows() {
        assertArrayEquals(booleanArrayOf(true, true, false, false), dirs(20f, -20f))
        assertArrayEquals(booleanArrayOf(false, false, true, true), dirs(-25f, 15f))
    }
}
