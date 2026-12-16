package com.sbro.emucorer.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import kotlin.math.abs

class PerformanceHintTargetTest {
    @Test
    fun ntscAndPalFramesTargetOneFramePeriod() {
        assertNear(16_683_350L, performanceHintTargetNanos(frameLimitEnabled = true, frameRate = 59.94))
        assertNear(20_000_000L, performanceHintTargetNanos(frameLimitEnabled = true, frameRate = 50.0))
    }

    @Test
    fun manualTargetRateIsFollowed() {
        assertNear(8_333_333L, performanceHintTargetNanos(frameLimitEnabled = true, frameRate = 120.0))
        assertNear(33_333_333L, performanceHintTargetNanos(frameLimitEnabled = true, frameRate = 30.0))
    }

    @Test
    fun noSessionWithoutPacing() {
        assertEquals(0L, performanceHintTargetNanos(frameLimitEnabled = false, frameRate = 59.94))
        assertEquals(0L, performanceHintTargetNanos(frameLimitEnabled = true, frameRate = 0.0))
        assertEquals(0L, performanceHintTargetNanos(frameLimitEnabled = true, frameRate = 1.0))
        assertEquals(0L, performanceHintTargetNanos(frameLimitEnabled = true, frameRate = -60.0))
        assertEquals(0L, performanceHintTargetNanos(frameLimitEnabled = true, frameRate = Double.NaN))
        assertEquals(0L, performanceHintTargetNanos(frameLimitEnabled = true, frameRate = Double.POSITIVE_INFINITY))
    }

    private fun assertNear(expected: Long, actual: Long) {
        assertTrue("expected ~$expected but was $actual", abs(expected - actual) <= 2L)
    }
}
