package com.sbro.emucorer.ui.emulation

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class EmulationTextsTest {
    @Test
    fun `the numbers of the core become the overlay`() {
        val shown = parsePerformanceSnapshot(
            "29.97\n59.94\n100.0\nCPU:Host\nCore:43.1% | Video:12.0%\nGPU:Host | 7.3% | Res:256x224\nFrame:0.7 ms", "Cortex-X4", "Adreno 830"
        )!!
        assertEquals("30.0", shown.fps.replace(',', '.'))
        assertEquals("59.9", shown.vps.replace(',', '.'))
        assertEquals(100f, shown.speedPercent)
        assertEquals("CPU:Cortex-X4\nCore:43.1% | Video:12.0%\nGPU:Adreno 830 | 7.3% | Res:256x224\nFrame:0.7 ms", shown.text)
    }

    @Test
    fun `an unknown chip leaves the text as it is`() {
        val text = "CPU:Host\nCore:43.1%\nGPU:Host | 7.3%"
        assertEquals(text, parsePerformanceSnapshot("30\n60\n100\n$text", "Unknown", "")!!.text)
    }

    @Test
    fun `half a snapshot is not shown`() {
        assertNull(parsePerformanceSnapshot("", "", ""))
        assertNull(parsePerformanceSnapshot("30\n60\n100", "", ""))
        assertNull(parsePerformanceSnapshot("30\nsixty\n100\ntext", "", ""))
    }

    @Test
    fun `serials are written one way and tell the region`() {
        assertEquals("SCUS-94900", formatDiscSerial("scus_949.00"))
        assertEquals("AB-1", formatDiscSerial("AB-1"))
        assertEquals("NTSC", regionOfSerial("SLPM-86000"))
        assertEquals("PAL", regionOfSerial("sces_013.37"))
        assertNull(regionOfSerial(""))
        assertNull(regionOfSerial("HOMEBREW"))
    }

    @Test
    fun `the file name tells the region when the disc does not`() {
        assertEquals("NTSC", regionOfFileName("Crash Bandicoot (USA).chd"))
        assertEquals("NTSC", regionOfFileName("Ridge Racer (J).cue"))
        assertEquals("PAL", regionOfFileName("Rayman (Europe) (En,Fr,De).cue"))
        assertNull(regionOfFileName("Tekken 3.chd"))
    }
}
