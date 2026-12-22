package com.sbro.emucorer.data

import android.graphics.Bitmap
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.asAndroidBitmap
import androidx.compose.ui.test.captureToImage
import androidx.compose.ui.test.junit4.createComposeRule
import androidx.compose.ui.test.onAllNodesWithContentDescription
import androidx.compose.ui.test.onAllNodesWithText
import androidx.compose.ui.test.onFirst
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.onRoot
import androidx.compose.ui.test.performClick
import androidx.compose.ui.unit.dp
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import com.google.android.gms.tasks.Tasks
import com.google.firebase.FirebaseApp
import com.google.firebase.FirebaseOptions
import com.google.firebase.auth.FirebaseAuth
import com.google.firebase.firestore.DocumentSnapshot
import com.google.firebase.firestore.FirebaseFirestore
import com.sbro.emucorer.R
import com.sbro.emucorer.ui.profile.TopGamesUiState
import com.sbro.emucorer.ui.profile.topGamesTab
import com.sbro.emucorer.ui.theme.EmuCoreRTheme
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Assume.assumeTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File
import java.util.concurrent.TimeUnit

/**
 * The community top games against the Firebase emulators with the real rules. Runs only with
 * `-e firebaseEmulators true`, the ports 8080 and 9099 reversed to the PC, and the cloud function run
 * between [playTimeIsCounted] and [publishedListIsShown]. A demo project is used, so nothing can reach the real one.
 */
@RunWith(AndroidJUnit4::class)
class CommunityTopGamesDeviceTest {

    @get:Rule
    val compose = createComposeRule()

    private val context = InstrumentationRegistry.getInstrumentation().targetContext

    @Before
    fun useEmulators() {
        assumeTrue(InstrumentationRegistry.getArguments().getString("firebaseEmulators") == "true")
        if (connected) return
        FirebaseApp.getApps(context).forEach { it.delete() }
        FirebaseApp.initializeApp(
            context,
            FirebaseOptions.Builder().setProjectId("demo-emucorer").setApiKey("demo").setApplicationId("1:1:android:1").build()
        )
        FirebaseAuth.getInstance().useEmulator("127.0.0.1", 9099)
        FirebaseFirestore.getInstance().useEmulator("127.0.0.1", 8080)
        connected = true
    }

    private fun document(path: String): DocumentSnapshot =
        Tasks.await(FirebaseFirestore.getInstance().document(path).get(), 20, TimeUnit.SECONDS)

    private fun signUp(name: String): String =
        Tasks.await(FirebaseAuth.getInstance().createUserWithEmailAndPassword("$name@example.com", "test-password"), 20, TimeUnit.SECONDS)
            .user!!.uid

    private fun played(title: String, serial: String?, ms: Long, path: String = "/games/$title.chd") =
        PlayerPlayTimeDelta(path, title, serial, null, ms, 1L, System.currentTimeMillis())

    @Test
    fun playTimeIsCounted() = runBlocking {
        val profile = PlayerProfileRepository(context)
        val now = System.currentTimeMillis()
        val device = normalizeGameDeviceKey(ProfileDeviceInfoProvider.current(context).soc)

        val first = signUp("first")
        val batch = listOf(played("Final Fantasy VII (Disc 1)", FF7, 600_000L), played("Homebrew", null, 60_000L))
        profile.recordPlayTimeBatch(batch, "batch-1")
        // The confirmation got lost and the same batch comes again.
        profile.recordPlayTimeBatch(batch, "batch-1")
        assertEquals(660_000L, document("users/$first").getLong("totalPlayTimeMs"))
        assertEquals(600_000L, document("gamePlayTimeStats/$FF7").getLong("ms"))

        profile.recordPlayTimeBatch(listOf(played("Final Fantasy VII (Disc 1)", FF7, 60_000L)), "batch-2")
        val second = signUp("second")
        profile.recordPlayTimeBatch(
            listOf(played("Final Fantasy VII", FF7_EUROPE, 120_000L), played("Crash Bandicoot", "SCUS-94900", 900_000L), played("ff7", FF7, 30_000L)),
            "batch-1"
        )
        assertEquals(1_050_000L, document("users/$second").getLong("totalPlayTimeMs"))

        val allTime = document("gamePlayTimeStats/$FF7")
        assertEquals(690_000L, allTime.getLong("ms"))
        assertEquals(3L, allTime.getLong("n"))
        assertEquals(2L, allTime.getLong("p"))
        for (period in listOf(GameStatsPeriods.weekKey(now), GameStatsPeriods.monthKey(now))) {
            assertEquals(690_000L, document("gamePeriodStats/${FF7}_$period").getLong("ms"))
        }
        assertEquals(690_000L, document("gameDeviceStats/${FF7}_$device").getLong("ms"))
        assertTrue(
            Tasks.await(FirebaseFirestore.getInstance().collection("gamePlayTimeStats").get()).documents.none { it.id.startsWith("P_") }
        )
        // Nothing is left waiting.
        assertEquals("", context.getSharedPreferences("game_stats_sync", 0).getString("pending_deltas", "").orEmpty())
        // The unlocks of these players reached the cloud: reading a missing one is allowed now.
        assertTrue(
            Tasks.await(FirebaseFirestore.getInstance().collection("achievementUnlocks").whereEqualTo("uid", second).get()).size() > 0
        )
    }

    @Test
    fun publishedListIsShown() {
        val repository = TopGamesRepository(context)
        val snapshot = runBlocking { repository.load(GameTopPeriod.AllTime) }
        assertEquals(listOf("Crash Bandicoot", "Final Fantasy VII"), snapshot.entries.map { it.title })
        val finalFantasy = snapshot.entries[1]
        assertEquals(810_000L, finalFantasy.totalPlayTimeMs)
        assertEquals(setOf(FF7, FF7_EUROPE), finalFantasy.groupKeys.toSet())
        assertEquals(3, snapshot.totalGames)
        assertEquals(1_710_000L, snapshot.totalPlayTimeMs)
        assertEquals(2, snapshot.totalPlayers)
        assertTrue(snapshot.updatedAtMs > 0L)
        val week = runBlocking { repository.load(GameTopPeriod.Week) }
        assertEquals(snapshot.entries.map { it.totalPlayTimeMs }, week.entries.map { it.totalPlayTimeMs })

        val devices = runBlocking { repository.loadDevices(finalFantasy) }
        assertEquals(listOf(810_000L), devices.map { it.totalPlayTimeMs })
        assertTrue(devices.single().isCurrent)

        var state by mutableStateOf(TopGamesUiState(snapshot = snapshot, hasLoaded = true))
        val clicks = ArrayList<String>()
        val own = listOf(PlayerGamePlayStat(gameKey = FF7_EUROPE, title = "x", serial = FF7_EUROPE, coverArtPath = null, totalPlayTimeMs = 120_000L, sessions = 1, lastPlayedAtMs = 1L))
        compose.setContent {
            EmuCoreRTheme {
                LazyColumn(modifier = Modifier.padding(8.dp)) {
                    topGamesTab(
                        state = state,
                        ownGames = own,
                        onPeriodChange = { clicks += it.name },
                        onQueryChange = { state = state.copy(query = it) },
                        onSortChange = { state = state.copy(sort = it) },
                        onRefresh = { clicks += "refresh" },
                        onDevicesClick = { clicks += "devices ${it.title}" },
                        onGameClick = { clicks += it.title }
                    )
                }
            }
        }
        compose.onNodeWithText("#1").assertExists()
        compose.onNodeWithText(context.getString(R.string.profile_top_games_your_time_format, "2m")).assertExists()
        // One cover by the serial, one of the catalog.
        compose.runOnIdle {
            state = state.copy(snapshot = snapshot.copy(entries = listOf(snapshot.entries[0], finalFantasy.copy(coverUrl = null))))
        }
        // The covers come from the network and may be missing without it.
        runCatching {
            compose.waitUntil(10_000) { compose.onAllNodesWithContentDescription("Final Fantasy VII").fetchSemanticsNodes().isNotEmpty() }
        }
        File(context.externalCacheDir, "top.png").outputStream().use {
            compose.onRoot().captureToImage().asAndroidBitmap().compress(Bitmap.CompressFormat.PNG, 100, it)
        }
        compose.runOnIdle { state = state.copy(query = "final") }
        compose.onNodeWithText("#1").assertDoesNotExist()
        compose.onNodeWithText("#2").assertExists()
        compose.onNodeWithText("Final Fantasy VII").performClick()
        compose.onAllNodesWithText(context.getString(R.string.profile_game_devices_button)).onFirst().performClick()
        compose.onNodeWithText(context.getString(R.string.profile_top_games_period_week)).performClick()
        assertEquals(listOf("Final Fantasy VII", "devices Final Fantasy VII", "Week"), clicks)
        compose.runOnIdle { state = state.copy(snapshot = week, query = "") }
        compose.onNodeWithText(context.getString(R.string.profile_top_games_sort_players)).assertDoesNotExist()
        compose.runOnIdle { state = state.copy(query = "nothing like it") }
        compose.onNodeWithText(context.getString(R.string.game_picker_no_results)).assertExists()
    }

    private companion object {
        const val FF7 = "SCUS-94163"
        const val FF7_EUROPE = "SCES-00867"
        var connected = false
    }
}
