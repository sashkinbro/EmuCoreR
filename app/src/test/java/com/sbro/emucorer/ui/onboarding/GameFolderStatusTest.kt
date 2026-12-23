package com.sbro.emucorer.ui.onboarding

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class GameFolderStatusTest {
    @Test
    fun `an empty folder does not stop the setup`() {
        val status = GameFolderStatus.of(anyChosen = true, anyOpens = true, hasGames = false)
        assertEquals(GameFolderStatus.NO_GAMES, status)
        assertTrue(status.canContinue)
    }

    @Test
    fun `the user may go on while games are still being looked for`() {
        val status = GameFolderStatus.of(anyChosen = true, anyOpens = true, hasGames = null)
        assertEquals(GameFolderStatus.CHECKING, status)
        assertTrue(status.canContinue)
    }

    @Test
    fun `a folder with games is ready`() {
        val status = GameFolderStatus.of(anyChosen = true, anyOpens = true, hasGames = true)
        assertEquals(GameFolderStatus.READY, status)
        assertTrue(status.canContinue)
    }

    @Test
    fun `a folder is still required and has to open`() {
        assertFalse(GameFolderStatus.of(anyChosen = false, anyOpens = false, hasGames = null).canContinue)
        val lost = GameFolderStatus.of(anyChosen = true, anyOpens = false, hasGames = null)
        assertEquals(GameFolderStatus.UNREACHABLE, lost)
        assertFalse(lost.canContinue)
    }
}
