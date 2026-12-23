package com.sbro.emucorer.data.ps1

import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import com.sbro.emucorer.data.ps1.Ps1CatalogMatcher.Game
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith

/** Against the catalog and the title list that ship with the app. */
@RunWith(AndroidJUnit4::class)
class Ps1CatalogMatcherDeviceTest {

    private val matcher = Ps1CatalogMatcher(InstrumentationRegistry.getInstrumentation().targetContext)

    private fun nameOf(title: String, serial: String? = null) = Game(title, serial).let { matcher.match(listOf(it))[it]?.name }

    @Test
    fun sameNameWrittenDifferently() {
        assertEquals("Final Fantasy VII", nameOf("Final Fantasy VII (USA) (Disc 1)"))
        assertEquals("Final Fantasy VII", nameOf("Final Fantasy 7"))
        assertEquals("The Legend of Dragoon", nameOf("Legend of Dragoon, The"))
        assertEquals("MediEvil II", nameOf("MediEvil 2"))
    }

    @Test
    fun serialHelpsWhenTheFileIsCalledAnything() {
        assertEquals("Crash Bandicoot", nameOf("my game", "SCUS-94900"))
        assertEquals("Final Fantasy VII", nameOf("ff7", "SCES-00867"))
    }

    @Test
    fun similarGamesAreNotMixedUp() {
        assertEquals("MediEvil", nameOf("MediEvil"))
        assertEquals("Tekken 3", nameOf("Tekken 3"))
        assertNull(nameOf("Tekken 3 fan edition"))
        assertNull(nameOf("???", "XXXX-00000"))
    }

    @Test
    fun gamesTheCatalogCallsDifferently() {
        assertEquals("Crash Bandicoot: Warped", nameOf("Crash Bandicoot 3", "SCES-01420"))
        assertEquals("Crash Team Racing", nameOf("CTR - Crash Team Racing"))
        assertEquals("James Bond 007: Tomorrow Never Dies", nameOf("007 - Tomorrow Never Dies"))
        assertEquals("Disney's Tarzan", nameOf("Disneys Tarzan"))
        assertEquals("A Bug's Life", nameOf("Disney-Pixar A Bug's Life"))
    }

    /** A name mistyped in the list, or renamed in a newer catalog, would silently lose the cover. */
    @Test
    fun everyWrittenDownNameIsInTheCatalog() {
        val missing = Ps1CatalogAliases.names.filterNot { (title, name) ->
            title == normalizeIdentityTitle(title) && nameOf(title) == name
        }
        assertTrue(missing.toString(), missing.isEmpty())
    }

    @Test
    fun manyAtOnceGiveTheSameAnswersAndCatalogCovers() {
        val games = listOf(Game("Tekken 3", null), Game("nothing like this", null), Game("Gran Turismo", "SCUS-94194"))
        repeat(2) {
            val found = matcher.match(games)
            assertEquals(setOf(games[0], games[2]), found.keys)
            found.values.forEach { match ->
                assertTrue(match.coverUrl.orEmpty(), match.coverUrl!!.startsWith("https://images.igdb.com/igdb/image/upload/t_cover_big_2x/"))
            }
        }
    }
}
