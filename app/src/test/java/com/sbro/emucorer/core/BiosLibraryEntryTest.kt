package com.sbro.emucorer.core

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class BiosLibraryEntryTest {
    private fun hidden(name: String, size: Long) =
        BiosValidator.isLikelyBiosLibraryEntry(fileName = name, title = name.substringBeforeLast('.'), serial = null, fileSize = size)

    @Test
    fun `a game with the console in its name stays in the library`() {
        assertFalse(hidden("Crash Bandicoot [PSX].bin", 550L * 1024 * 1024))
        assertFalse(hidden("Tekken 3 (PS1).bin", 480L * 1024 * 1024))
    }

    @Test
    fun `a BIOS is not a game`() {
        assertTrue(hidden("scph5501.bin", 512L * 1024))
        assertTrue(hidden("psx bios.bin", 0L))
    }
}
