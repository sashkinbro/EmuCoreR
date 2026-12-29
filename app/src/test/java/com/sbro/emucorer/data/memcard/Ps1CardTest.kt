// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.data.memcard

import java.io.File
import java.io.IOException
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class Ps1CardTest {
    @get:Rule val folder = TemporaryFolder()

    private fun card(): File = folder.newFile().also { Ps1Card.format(it) }

    private fun save(name: String, blocks: Int, title: String = "ＴＥＳＴ　１", flag: Int = 0x12): CardSave {
        val data = ByteArray(blocks * 8192) { (it / 8192 + 1).toByte() }
        data.fill(0, 0, 0x200)
        data[0] = 'S'.code.toByte(); data[1] = 'C'.code.toByte(); data[2] = flag.toByte(); data[3] = blocks.toByte()
        title.toByteArray(charset("Shift_JIS")).copyInto(data, 4)
        // Colour 1 is red, colour 2 is black that is seen.
        data[0x62] = 0x1F; data[0x65] = 0x80.toByte()
        data[0x80] = 0x21
        return CardSave(name, data)
    }

    @Test fun `a formatted card is empty and signed`() {
        val file = card()
        assertEquals(131072L, file.length())
        assertEquals(15, Ps1Card.open(file).freeBlocks)
        assertTrue(Ps1Card.open(file).saves().isEmpty())
        val bytes = file.readBytes()
        for (frame in 0..63) {
            var sum = 0
            for (i in 0 until 127) sum = sum xor bytes[frame * 128 + i].toInt()
            assertEquals("frame $frame", sum.toByte(), bytes[frame * 128 + 127])
        }
        assertFalse(Ps1Card.isNew(file))
    }

    @Test fun `saves come back as they were written`() {
        val file = card()
        val one = save("BASLUS-00594GAME01", 1)
        val three = save("BESLES-01234A", 3)
        Ps1Card.open(file).write(listOf(one, three))
        val read = Ps1Card.open(file)
        assertEquals(listOf(one.name, three.name), read.saves().map { it.name })
        assertArrayEquals(three.data, read.saves()[1].data)
        assertEquals(11, read.freeBlocks)
        assertEquals("TEST 1", read.saves()[0].title)
    }

    @Test fun `a save fits into scattered blocks and replaces its older self`() {
        val file = card()
        Ps1Card.open(file).write((1..15).map { save("BASLUS-0000$it", 1) })
        Ps1Card.open(file).delete(listOf("BASLUS-00002", "BASLUS-00007", "BASLUS-000012"))
        val big = save("BASLUS-99999", 3)
        Ps1Card.open(file).write(listOf(big))
        assertArrayEquals(big.data, Ps1Card.open(file).saves().first { it.name == big.name }.data)
        Ps1Card.open(file).write(listOf(save("BASLUS-99999", 2)))
        assertEquals(1, Ps1Card.open(file).freeBlocks)
        assertEquals(13, Ps1Card.open(file).saves().size)
    }

    @Test fun `a full card stays as it was`() {
        val file = card()
        Ps1Card.open(file).write(listOf(save("BASLUS-00001", 14)))
        val before = file.readBytes()
        assertThrows(CardFullException::class.java) { Ps1Card.open(file).write(listOf(save("BASLUS-00002", 1), save("BASLUS-00003", 1))) }
        assertArrayEquals(before, file.readBytes())
    }

    @Test fun `a broken chain hides only its own save`() {
        val file = card()
        Ps1Card.open(file).write(listOf(save("BASLUS-00001", 2), save("BASLUS-00002", 1)))
        val bytes = file.readBytes()
        bytes[2 * 128 + 8] = 0; bytes[2 * 128 + 9] = 0
        file.writeBytes(bytes)
        assertEquals(listOf("BASLUS-00002"), Ps1Card.open(file).saves().map { it.name })
        Ps1Card.open(file).delete(listOf("BASLUS-00001"))
        assertEquals(listOf("BASLUS-00002"), Ps1Card.open(file).saves().map { it.name })
    }

    @Test fun `files of other programs are read`() {
        val save = save("BASLUS-00594GAME01", 2)
        for ((bytes, name) in listOf(save.toMcs() to "any.mcs", save.data to save.name)) {
            val read = CardSave.of(bytes, name)
            assertEquals(save.name, read.name)
            assertArrayEquals(save.data, read.data)
        }
        assertThrows(IOException::class.java) { CardSave.of(ByteArray(8192), "BASLUS-00594") }
        assertThrows(IOException::class.java) { CardSave.of(ByteArray(0), "BASLUS-00594") }
        assertThrows(IOException::class.java) { CardSave.of(ByteArray(300) { 0x51 }, "x.mcs") }
    }

    @Test fun `the icon has its frames and colours`() {
        val icon = save("BASLUS-00594", 1).icon!!
        assertEquals(2, icon.frames.size)
        assertEquals(0xFFFF0000.toInt(), icon.frames[0][0])
        assertEquals(0xFF000000.toInt(), icon.frames[0][1])
        assertEquals(0, icon.frames[0][2])
        assertEquals(null, save("BASLUS-00594", 1, flag = 0).icon)
    }

    @Test fun `serials are found in names`() {
        assertEquals("SLUS00594", Ps1Card.serialOf("BASLUS-00594GAME01"))
        assertEquals("SCPS10031", Ps1Card.serialOf("BISCPS-10031"))
        assertEquals("SLPS01234", Ps1Card.serialOf("BISLPSP01234"))
        assertEquals(null, Ps1Card.serialOf("SOMETHING"))
        assertEquals("SLUS00594", Ps1Card.plainSerial("slus-005.94"))
    }
}
