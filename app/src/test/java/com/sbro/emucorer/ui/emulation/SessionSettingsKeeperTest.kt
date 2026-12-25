package com.sbro.emucorer.ui.emulation

import android.content.Context
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.KeyboardMouseSettings
import com.sbro.emucorer.data.PerGameSettings
import com.sbro.emucorer.data.PerGameSettingsRepository
import com.sbro.emucorer.data.PerGameSettingsStore
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.withTimeout
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import java.io.File

/** What the player changes in the menu of a game, from the switch to the file. */
@RunWith(RobolectricTestRunner::class)
@Config(manifest = Config.NONE, sdk = [35])
class SessionSettingsKeeperTest {
    @get:Rule
    val folder = TemporaryFolder()

    private val writer = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private val state = MutableStateFlow(EmulationUiState())
    private var game = PlayedGame(path = "/games/crash.cue", title = "Crash", serial = "SCUS-94900")
    private val file by lazy { File(folder.root, "games.json") }

    private val context: Context = RuntimeEnvironment.getApplication()
    private val preferences = AppPreferences(context)
    private val profiles by lazy { PerGameSettingsRepository(PerGameSettingsStore(file) { it.run() }) }
    private val keeper by lazy {
        SessionSettingsKeeper(context, preferences, profiles, state, { game }, writer)
    }
    private val settings by lazy { EmulationSettings(writer, state, keeper, { game }, syncCheats = {}, onSessionReplaced = {}) }

    /** As the app reads it after a restart. */
    private fun stored(): PerGameSettings? =
        PerGameSettingsRepository(PerGameSettingsStore(file) { it.run() }).get("/games/crash.cue")

    private fun saved() = runBlocking { withTimeout(20_000) { keeper.awaitSaved() } }

    @After
    fun stop() = writer.cancel()

    @Test
    fun `two changes in a row are both shown and both stored`() {
        settings.setAudioVolume(35)
        settings.setAspectRatio(2)
        assertEquals(35, state.value.audioVolume)
        assertEquals(2, state.value.aspectRatio)
        assertTrue(state.value.gameSettingsProfileActive)
        saved()
        assertEquals(35, stored()!!.audioVolume)
        assertEquals(2, stored()!!.aspectRatio)
    }

    @Test
    fun `changes from many threads all reach the profile`() {
        val threads = List(8) { thread ->
            Thread { repeat(25) { keeper.changeCoreOption("ecr_test_${thread}_$it", "$it") } }.apply { start() }
        }
        threads.forEach { it.join() }
        saved()
        assertEquals(200, stored()!!.coreOptions.size)
        assertEquals(200, state.value.perGameCoreOptions.size)
    }

    @Test
    fun `the core options of a game are there at its next start, those with a setting of the app are not`() {
        keeper.changeCoreOption("ecr_Display_CropMode", "None")
        keeper.changeCoreOption("ecr_Console_Region", "PAL")
        keeper.changeCoreOption("ecr_GPU_ResolutionScale", "9")
        saved()
        state.value = EmulationUiState()
        runBlocking { withTimeout(20_000) { keeper.load(ownProfile = true) } }
        assertEquals(mapOf("ecr_Display_CropMode" to "None", "ecr_Console_Region" to "PAL"), state.value.perGameCoreOptions)
    }

    @Test
    fun `the buttons of a game outlive a change of something else`() {
        settings.changeGamepadBindings(0) { it + ("l2" to 316) + ("r2" to 317) }
        saved()
        settings.setAudioVolume(50)
        saved()
        assertEquals(mapOf("l2" to 316, "r2" to 317), stored()!!.gamepadBindingsByPad[0])

        // And the next start of the game shows them again.
        state.value = EmulationUiState()
        runBlocking { withTimeout(20_000) { keeper.load(ownProfile = true) } }
        assertEquals(mapOf("l2" to 316, "r2" to 317), state.value.gamepadBindingsByPad[0])
        settings.changeGamepadBindings(0) { emptyMap() }
        saved()
        assertTrue(stored()!!.gamepadBindingsByPad[0].isNullOrEmpty())
    }

    @Test
    fun `keyboard and mouse of a game leave everything else to the app`() {
        settings.setKeyboardMouse(KeyboardMouseSettings())
        saved()
        val whatGameItIs = setOf("gameKey", "gameTitle", "gameSerial", "updatedAt")
        assertEquals(setOf("keyboardMouse"), stored()!!.providedKeys!! - whatGameItIs)
        settings.setKeyboardMouse(null)
        saved()
        assertNull(stored()!!.keyboardMouse)
    }

    @Test
    fun `with only the BIOS running the app's own settings change`() {
        game = PlayedGame()
        settings.setAudioVolume(42)
        saved()
        assertEquals(42, runBlocking { withTimeout(20_000) { preferences.audioVolume.first() } })
        assertFalse(state.value.gameSettingsProfileActive)
        assertFalse(file.exists())
    }

    @Test
    fun `a change made right before leaving is still written`() {
        settings.setAudioVolume(12)
        keeper.close()
        saved()
        assertEquals(12, stored()!!.audioVolume)
        settings.setAudioVolume(80)
        saved()
        assertEquals(12, stored()!!.audioVolume)
    }
}
