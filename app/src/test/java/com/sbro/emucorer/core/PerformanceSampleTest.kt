package com.sbro.emucorer.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class PerformanceSampleTest {
    private fun details(video: Double?) = PerformanceSample.Details(
        rendererName = "Vulkan", softwareRenderer = false, frameMs = 0.71, frameSize = (1024 shl 16) or 448,
        coreLoadPercent = 99.24, videoLoadPercent = video, audioRate = 48_000L, audioQueue = 7L
    )

    @Test
    fun `the numbers become the lines of the overlay`() {
        assertEquals(
            "60.000\n120.000\n200.000\nFPS:60.0 | VPS:120.0 | Speed:200.0% | Target:60.00\nVulkan HW\nCPU:Host\n" +
                "Core:99.2% | Video:46.0%\nGPU:Host | 7.5%\nRes:1024x448\nFrame:0.7 ms\nAudio:48000 Hz | queue 7",
            PerformanceSample(60.0, 120.0, 60.0, details(46.0)).text(7.5f)
        )
    }

    @Test
    fun `what is unknown is left out`() {
        val lines = PerformanceSample(30.0, 60.0, 60.0, details(null)).text(null).lines()
        assertEquals("Core:99.2%", lines[6])
        assertEquals("GPU:Host", lines[7])
        assertEquals("20.000\n60.000\n100.000\nFPS:20.0 | VPS:60.0 | Speed:100.0% | Target:60.00", PerformanceSample(20.0, 60.0, 60.0).text(null))
    }

    @Test
    fun `a thread that never rests shows a whole core`() {
        assertEquals(100.0, threadLoadPercent(5L, 1_000_000_005L, 1_000_000_000L)!!, 0.001)
        assertEquals(25.0, threadLoadPercent(1_000L, 250_001_000L, 1_000_000_000L)!!, 0.001)
        assertEquals(100.0, threadLoadPercent(1L, 1_002_000_001L, 1_000_000_000L)!!, 0.001)
    }

    @Test
    fun `no thread, or a new one, has no load`() {
        assertNull(threadLoadPercent(0L, 0L, 1_000L))
        assertNull(threadLoadPercent(0L, 500L, 1_000L))
        assertNull(threadLoadPercent(500L, 0L, 1_000L))
        assertNull(threadLoadPercent(500L, 20L, 1_000L))
        assertNull(threadLoadPercent(500L, 600L, 0L))
    }
}
