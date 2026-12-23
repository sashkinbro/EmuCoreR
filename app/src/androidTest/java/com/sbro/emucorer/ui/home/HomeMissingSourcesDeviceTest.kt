package com.sbro.emucorer.ui.home

import android.app.Application
import android.content.Context
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import com.sbro.emucorer.data.AppPreferences
import java.io.File
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.launch
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.withTimeout
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assume.assumeTrue
import org.junit.Test
import org.junit.runner.RunWith

/** A card that is mounted after the app has started. Changes the settings, so it runs in the test app only. */
@RunWith(AndroidJUnit4::class)
class HomeMissingSourcesDeviceTest {
    private val context: Context = InstrumentationRegistry.getInstrumentation().targetContext

    @Test
    fun foldersThatAppearLaterAreFoundWithoutARestart() = runBlocking {
        assumeTrue(context.packageName.endsWith(".smoke"))
        val preferences = AppPreferences(context)
        val games = preferences.gamePaths.first()
        val bios = preferences.biosPath.first()
        val card = File(context.cacheDir, "late-card").apply { deleteRecursively() }
        try {
            preferences.setGamePaths(listOf(File(card, "games").path))
            preferences.setBiosPath(File(card, "bios").path)
            val model = HomeViewModel(context.applicationContext as Application)
            val watching = launch(Dispatchers.Main) { model.watchMissingSources() }
            withTimeout(10_000) { model.uiState.first { !it.isBootstrapping } }
            assertFalse(model.uiState.value.gameFolderSet)
            assertFalse(model.uiState.value.biosValid)

            File(card, "games").mkdirs()
            File(card, "bios").mkdirs()
            File(card, "bios/scph1001.bin").writeBytes(ByteArray(512 * 1024))
            withTimeout(20_000) { model.uiState.first { it.gameFolderSet && it.biosValid } }
            watching.cancel()
            assertEquals(listOf(File(card, "games").path), preferences.gamePaths.first())
        } finally {
            preferences.setGamePaths(games)
            bios?.let { preferences.setBiosPath(it) }
            card.deleteRecursively()
        }
    }
}
