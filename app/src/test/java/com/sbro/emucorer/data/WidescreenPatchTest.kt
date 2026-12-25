package com.sbro.emucorer.data

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class WidescreenPatchTest {
    private fun codes(patch: WidescreenPatch?) = patch?.blocks?.flatMap { it.lines }

    @Test
    fun onlyTheWidePictureIsTakenFromAFileWithManyPatches() {
        val patch = WidescreenPatch.read(MANY)
        assertEquals(listOf("90012000 00000001", "D0012004 0001", "80012008 0002"), codes(patch))
        assertEquals("Somebody", patch!!.blocks.single().author)
        assertTrue(patch.replacesCoreWidescreen)
    }

    @Test
    fun otherLineEndsAndMarkAtTheBeginningChangeNothing() {
        assertEquals(codes(WidescreenPatch.read(MANY)), codes(WidescreenPatch.read("\uFEFF" + MANY.replace("\n", "\r\n"))))
    }

    @Test
    fun aFixThatNeedsMoreMemoryComesOnlyWithIt() {
        val text = MANY + "\n[Bigger buffers]\nType = Gameshark\nEnableWithWidescreen = true\nOverrideRAMSize = 8MB\n80012100 0001\n"
        assertEquals(3, codes(WidescreenPatch.read(text))!!.size)
        assertEquals("80012100 0001", codes(WidescreenPatch.read(text, bigMemory = true))!!.last())
    }

    @Test
    fun whatAPatchRequiresComesWithIt() {
        fun file(required: String) = "[16:9]\nOverrideAspectRatio = 16:9\nRequires = Base\n80012000 0001\n$required"
        assertEquals(
            listOf("80012000 0001", "80012004 0002", "80012008 0003"),
            codes(WidescreenPatch.read(file("[Base]\nRequires = Core\n80012004 0002\n[Core]\nRequires = Base\n80012008 0003\n")))
        )
        assertNull(WidescreenPatch.read(file("")))
        assertNull(WidescreenPatch.read(file("[Base]\nOverrideRAMSize = 8MB\n80012004 0002\n")))
    }

    @Test
    fun aPatchThatCannotRunNowIsLeftOut() {
        fun file(line: String) = "[16:9]\nOverrideAspectRatio = 16:9\n$line\n80012000 0001\n"
        assertNotNull(WidescreenPatch.read(file("")))
        assertNull(WidescreenPatch.read(file("RequiresRestart = true")))
        assertNull(WidescreenPatch.read(file("Type = Assembly")))
        assertNull(WidescreenPatch.read(file("DisallowForAchievements = true"), hardcore = true))
        assertNotNull(WidescreenPatch.read(file("DisallowForAchievements = true")))
        assertNull(WidescreenPatch.read("[21:9]\nOverrideAspectRatio = 21:9\n80012000 0001\n"))
        assertNull(WidescreenPatch.read("[16:9]\nOverrideAspectRatio = 16:9\n"))
    }

    @Test
    fun fixesForTheViewOfTheCoreStandAlone() {
        val text = "[60 FPS]\n80012000 0001\n[Widescreen Fix]\nEnableWithWidescreen = true\n80012004 0002\n"
        assertNull(WidescreenPatch.read(text))
        assertEquals(listOf("80012004 0002"), codes(WidescreenPatch.readFixes(text)))
        assertFalse(WidescreenPatch.readFixes(text)!!.replacesCoreWidescreen)
        assertNull(WidescreenPatch.readFixes(MANY))
    }

    @Test
    fun onlyFilesForAWidePictureAreKept() {
        assertTrue(isWidescreenPatchFile("SLUS-00594.cht", MANY))
        assertFalse(isWidescreenPatchFile("SLUS-00594.cht", "[60 FPS]\n80012000 0001\n"))
        assertTrue(isWidescreenPatchFile("SLUS-00594_ws.cht", "[Codes]\n80012000 0001\n"))
        assertFalse(isWidescreenPatchFile("SLUS-00594_ws.cht", "[21:9]\nOverrideAspectRatio = 21:9\n80012000 0001\n"))
        assertFalse(isWidescreenPatchFile("SLUS-00594_flaws.cht", "[Codes]\n80012000 0001\n"))
    }

    @Test
    fun aFileForOneRevisionIsNotForAnother() {
        val names = listOf(
            "SCUS-94194_EB6969139DF1F660.cht", "SCUS-94194_1111111111111111.cht", "SCUS-94194.cht", "SCUS-941945.cht",
            "SCUS-94194_ws.pnach", "SCUS-94194.txt", "SLUS-00594.cht"
        )
        assertEquals(
            listOf("SCUS-94194_EB6969139DF1F660.cht", "SCUS-94194.cht", "SCUS-94194_ws.pnach"),
            selectPatchFiles(names, "SCUS-94194", null) { "eb6969139df1f660" }
        )
        assertEquals(
            listOf("SCUS-94194.cht", "SCUS-94194_ws.pnach"),
            selectPatchFiles(names, "SCUS_941.94", null) { null }
        )
        // Some names have lost their zeros at the front.
        assertEquals(
            listOf("SCES-01706_A7DFBB7F6FD2C.cht"),
            selectPatchFiles(listOf("SCES-01706_A7DFBB7F6FD2C.cht"), "SCES-01706", null) { "000A7DFBB7F6FD2C" }
        )
    }

    @Test
    fun theDiscIsReadOnlyForFilesThatNeedIt() {
        assertEquals(listOf("SLUS-00594.cht"), selectPatchFiles(listOf("SLUS-00594.cht"), "SLUS-00594", null) { error("not needed") })
        assertEquals(emptyList<String>(), selectPatchFiles(listOf("SLUS-00594.cht"), null, null) { error("not needed") })
        assertEquals(emptyList<String>(), selectPatchFiles(listOf("SLUS-00594.cht"), "", "") { error("not needed") })
    }

    private companion object {
        val MANY = """
            ; Patches of a game
            [60 FPS]
            Type = Gameshark
            Activation = EndFrame
            OverrideRAMSize = 8MB
            80013000 0001

            [Widescreen (21:9)]
            Type = Gameshark
            OverrideAspectRatio = 21:9
            90012000 00000009

            [Widescreen (16:9)] ; the usual one
            Type = Gameshark
            Activation = EndFrame
            Author = Somebody
            Description = Wide; and more
            OverrideAspectRatio = 16:9
            DisableWidescreenRendering = true
            90012000 00000001 ; the view
            # 80019999 0009
            // 80019998 0009
            D0012004 0001 # if
            80012008 0002

            [120 FPS]
            Type = Gameshark
            80013000 0002
        """.trimIndent()
    }
}
