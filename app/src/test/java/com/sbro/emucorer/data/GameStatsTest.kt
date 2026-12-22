package com.sbro.emucorer.data

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import java.time.LocalDate
import java.time.LocalTime
import java.time.ZoneOffset

class GameStatsPeriodsTest {

    @Test
    fun `iso week keys match the cloud function`() {
        assertEquals("W_2026-W01", GameStatsPeriods.weekKey(utc(2025, 12, 29, 12)))
        assertEquals("W_2026-W01", GameStatsPeriods.weekKey(utc(2026, 1, 1, 0)))
        assertEquals("W_2026-W01", GameStatsPeriods.weekKey(utc(2026, 1, 4, 23)))
        assertEquals("W_2026-W02", GameStatsPeriods.weekKey(utc(2026, 1, 5, 0)))
        assertEquals("W_2026-W40", GameStatsPeriods.weekKey(utc(2026, 10, 3, 0)))
        assertEquals("W_2026-W53", GameStatsPeriods.weekKey(utc(2026, 12, 31, 0)))
        assertEquals("W_2026-W53", GameStatsPeriods.weekKey(utc(2027, 1, 1, 0)))
    }

    @Test
    fun `month keys are zero padded`() {
        assertEquals("M_2026-01", GameStatsPeriods.monthKey(utc(2026, 1, 31, 23)))
        assertEquals("M_2026-10", GameStatsPeriods.monthKey(utc(2026, 10, 3, 0)))
        assertEquals("M_2026-12", GameStatsPeriods.monthKey(utc(2026, 12, 1, 0)))
    }

    @Test
    fun `expire timestamps are after the period end`() {
        val weekExpire = GameStatsPeriods.weekExpireAtMs(utc(2026, 10, 3, 0))
        assertTrue(weekExpire > utc(2026, 10, 5, 0))
        val monthExpire = GameStatsPeriods.monthExpireAtMs(utc(2026, 10, 3, 0))
        assertTrue(monthExpire > utc(2026, 11, 1, 0))
    }

    @Test
    fun `period document id uses the counter key`() {
        assertEquals(
            "SCUS-94163_W_2026-W40",
            GameStatsPeriods.periodStatDocId("SCUS-94163", "W_2026-W40")
        )
    }

    private fun utc(year: Int, month: Int, day: Int, hour: Int): Long {
        return LocalDate.of(year, month, day)
            .atTime(LocalTime.of(hour, 0))
            .toInstant(ZoneOffset.UTC)
            .toEpochMilli()
    }
}

class GameStatsKeyTest {

    @Test
    fun `the keys of the player's profile are accepted`() {
        listOf("SCUS-94163", "SLES_00867", profilePlayTimeGameKey("slps 01204", "/a.bin")).forEach {
            assertTrue(it, isValidGameStatKey(it))
        }
    }

    @Test
    fun `other keys are not`() {
        listOf(null, "", "scus-94163", "SCUS 94163", "SCUS.94163", "A".repeat(33)).forEach {
            assertFalse("$it", isValidGameStatKey(it))
        }
    }

    @Test
    fun `a device key fits the rules whatever the chip is called`() {
        assertEquals("SNAPDRAGON_8_GEN_2", normalizeGameDeviceKey(" Snapdragon 8 Gen 2 "))
        assertEquals("UNKNOWN", normalizeGameDeviceKey(" ?? "))
        assertTrue(isValidGameStatKey(normalizeGameDeviceKey("Дуже довга назва чипа MediaTek Dimensity 9300 Plus Ultra")))
    }
}

@RunWith(RobolectricTestRunner::class)
@Config(manifest = Config.NONE, sdk = [29])
class GameStatsQueueTest {

    private val day = 1_800_000_000_000L

    private fun delta(ms: Long, at: Long, key: String = "SCUS-94163", first: Boolean = false, serial: String? = key) =
        GameStatsDelta(key, serial, "Game", ms, 1L, at, first)

    @Test
    fun `one game within a week and a month is sent at once`() {
        val merged = mergePendingGameStats(
            listOf(delta(1_000, day, first = true)),
            listOf(delta(2_000, day + 1_000, serial = null))
        )
        assertEquals(listOf(delta(3_000, day + 1_000, first = true).copy(sessions = 2L)), merged)
    }

    @Test
    fun `another period or game stays separate`() {
        assertEquals(2, mergePendingGameStats(listOf(delta(1, day)), listOf(delta(1, day + 40L * 86_400_000L))).size)
        assertEquals(2, mergePendingGameStats(listOf(delta(1, day)), listOf(delta(1, day, key = "SLUS-1"))).size)
    }

    @Test
    fun `a full queue keeps the newest`() {
        val merged = mergePendingGameStats(emptyList(), (0 until 80).map { delta(1, day, key = "K$it") })
        assertEquals((30 until 80).map { "K$it" }, merged.map { it.key })
    }

    @Test
    fun `the queue is stored without losses and a broken one is empty`() {
        val queue = listOf(delta(5, day, first = true), delta(7, day, key = "SLUS-1", serial = null))
        assertEquals(queue, decodeGameStats(encodeGameStats(queue)))
        assertEquals(emptyList<GameStatsDelta>(), decodeGameStats("{not json"))
        assertEquals(emptyList<GameStatsDelta>(), decodeGameStats(null))
    }
}

class TopGamesListTest {

    private fun game(key: String, ms: Long, title: String = key, sessions: Int = 1, players: Int = 1, last: Long? = null, catalogId: Long? = null) =
        TopGameStat(key, key, title, ms, sessions, players, last, catalogId)

    @Test
    fun `regional releases and discs become one line named by the most played`() {
        val grouped = groupTopGames(
            listOf(
                game("SLUS-1", 700, "Tekken 3", catalogId = 1),
                game("SCES-1", 500, "FF7 Europe", sessions = 2, last = 9, catalogId = 42),
                game("SCUS-1", 900, "Final Fantasy VII", sessions = 3, players = 2, last = 5, catalogId = 42)
            )
        )
        assertEquals(listOf("SCUS-1", "SLUS-1"), grouped.map { it.key })
        assertEquals(
            game("SCUS-1", 1_400, "Final Fantasy VII", sessions = 5, players = 3, last = 9, catalogId = 42)
                .copy(groupKeys = listOf("SCES-1", "SCUS-1")),
            grouped.first()
        )
    }

    @Test
    fun `games the catalog does not know are never joined`() {
        assertEquals(2, groupTopGames(listOf(game("A", 1, "Same"), game("B", 2, "Same"))).size)
    }

    @Test
    fun `a search keeps the places of the whole list`() {
        val games = listOf(game("A", 10, "Tekken 3"), game("B", 30, "Crash Bandicoot"), game("C", 20, "Tekken 2"))
        val found = rankTopGames(games, TopGamesSort.PlayTime, " tekken ")
        assertEquals(listOf(2 to "C", 3 to "A"), found.map { it.rank to it.game.key })
        assertEquals(listOf(1 to "B"), rankTopGames(games, TopGamesSort.PlayTime, "b").filter { it.game.key == "B" }.map { it.rank to it.game.key })
    }

    @Test
    fun `every order, with the time deciding between equals`() {
        val games = listOf(
            game("A", 10, sessions = 5, players = 1, last = 3),
            game("B", 30, sessions = 1, players = 1, last = null),
            game("C", 20, sessions = 1, players = 9, last = 7)
        )
        fun order(sort: TopGamesSort) = rankTopGames(games, sort, "").joinToString("") { it.game.key }
        assertEquals("BCA", order(TopGamesSort.PlayTime))
        assertEquals("CBA", order(TopGamesSort.Players))
        assertEquals("ABC", order(TopGamesSort.Sessions))
        assertEquals("CAB", order(TopGamesSort.Recent))
    }

    @Test
    fun `the week and the month offer only what they count`() {
        assertEquals(TopGamesSort.entries, topGamesSorts(GameTopPeriod.AllTime))
        assertEquals(listOf(TopGamesSort.PlayTime, TopGamesSort.Sessions), topGamesSorts(GameTopPeriod.Week))
        assertEquals(topGamesSorts(GameTopPeriod.Week), topGamesSorts(GameTopPeriod.Month))
    }

    @Test
    fun `a broken line of the published list is skipped, a poor one is not`() {
        assertNull(toTopGameStat("text"))
        assertNull(toTopGameStat(mapOf("k" to "bad key", "ms" to 5L)))
        assertEquals(
            TopGameStat("SLUS-1", null, "SLUS-1", 0L, 0, 0, null),
            toTopGameStat(mapOf("k" to "SLUS-1", "s" to "", "t" to "", "ms" to -5L, "lp" to 0L))
        )
        assertEquals(
            TopGameStat("SLUS-1", "SLUS-1", "Tekken", 5L, 2, 3, 4L),
            toTopGameStat(mapOf("k" to "SLUS-1", "s" to "SLUS-1", "t" to "Tekken", "ms" to 5L, "n" to 2L, "p" to 3L, "lp" to 4L))
        )
    }
}
