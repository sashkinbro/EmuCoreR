package com.sbro.emucorer.ui.emulation

import com.sbro.emucorer.data.PerformanceOverlayMetrics
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class PerformanceOverlayLayoutTest {

    @Test
    fun versionHeaderIsShownOnlyWhenVersionMetricIsSelected() {
        val header = "EmuCoreR-1.4|119|v3.0"
        val shown = buildPerformanceOverlayLayout("FPS: 60", PerformanceOverlayMetrics.VERSION, header)
        val hidden = buildPerformanceOverlayLayout("FPS: 60", PerformanceOverlayMetrics.FPS, header)

        assertEquals(listOf(header), shown.mainLines)
        assertEquals(listOf("FPS:60"), hidden.mainLines)
    }

    @Test
    fun blankHeaderNeverAddsALine() {
        val layout = buildPerformanceOverlayLayout("FPS: 60", PerformanceOverlayMetrics.ALL, " ")

        assertEquals(listOf("FPS:60"), layout.mainLines)
    }

    @Test
    fun threadLoadsStandWithTheCpuAndGoWithIt() {
        val text = "FPS:60.0\nCPU:Host\nCore:99.2% | Video:46.0%\nGPU:Host | 7.3%"
        val shown = buildPerformanceOverlayLayout(text, PerformanceOverlayMetrics.HOST_CPU)
        val hidden = buildPerformanceOverlayLayout(text, PerformanceOverlayMetrics.FPS)

        assertEquals(listOf("CPU:Host", "Core:99.2%|Video:46.0%", "GPU:Host|7.3%"), shown.mainLines)
        assertEquals(listOf("FPS:60.0"), hidden.mainLines)
    }

    @Test
    fun bothFrameRatesCanBeChosenByThemselves() {
        val text = "FPS:30.0 | VPS:60.0 | Speed:100.0% | Target:60.00"
        val vps = buildPerformanceOverlayLayout(text, PerformanceOverlayMetrics.VPS)
        val fps = buildPerformanceOverlayLayout(text, PerformanceOverlayMetrics.FPS)
        val both = buildPerformanceOverlayLayout(text, PerformanceOverlayMetrics.DEFAULT)

        assertEquals(listOf("VPS:60.0"), vps.mainLines)
        assertEquals(listOf("FPS:30.0"), fps.mainLines)
        assertEquals(listOf("FPS:30.0|VPS:60.0|Speed:100.0%"), both.mainLines)
    }

    @Test
    fun versionMetricIsPartOfTheDefaultMask() {
        assertTrue(PerformanceOverlayMetrics.isEnabled(PerformanceOverlayMetrics.DEFAULT, PerformanceOverlayMetrics.VERSION))
        assertFalse(PerformanceOverlayMetrics.isEnabled(PerformanceOverlayMetrics.DEFAULT, PerformanceOverlayMetrics.AUDIO))
    }
}
