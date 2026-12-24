package com.sbro.emucorer.data

import android.content.Context
import com.sbro.emucorer.core.EmulatorStorage
import java.io.File
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.runBlocking
import org.json.JSONObject
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream

@RunWith(RobolectricTestRunner::class)
@Config(manifest = Config.NONE, sdk = [35])
class InputRemapBackupTest {
    private val context: Context = RuntimeEnvironment.getApplication()
    private val feel = ControlFeelOverride(floatingLeft = true, deadzonePercent = 12, autoDimSeconds = 3)

    @Test fun exportImportRoundTripsAndSanitizes() = runBlocking {
        val repository = InputRemapRepository(context)
        repository.setGameFeel("SLUS-20946", feel)
        val exported = repository.exportJson()
        repository.setGameFeel("SLUS-20946", null)
        assertNull(repository.read().feel["SLUS-20946"])

        repository.importJson(exported)
        assertEquals(feel, repository.read().feel["SLUS-20946"])

        // Out-of-range values from a hand-edited or foreign backup are clamped, never trusted.
        val hostile = JSONObject(exported.toString())
        hostile.getJSONObject("feel").getJSONObject("SLUS-20946").put("deadzonePercent", 9999)
        repository.importJson(hostile)
        assertTrue(repository.read().feel.getValue("SLUS-20946").deadzonePercent <= AppPreferences.MAX_TOUCH_STICK_DEADZONE)
    }

    @Test fun localBackupCarriesRemapAndOldBackupsKeepIt() = runBlocking {
        val preferences = AppPreferences(context)
        val backup = SettingsBackupRepository(
            context, preferences, PerGameSettingsRepository(context), CheatRepository(context)
        )
        val repository = InputRemapRepository(context)
        repository.setGameFeel("SCUS-94163", feel)
        val bytes = ByteArrayOutputStream().also { backup.writeBackup(it) }.toByteArray()

        repository.setGameFeel("SCUS-94163", null)
        backup.restoreBackup(ByteArrayInputStream(bytes))
        assertEquals(feel, repository.read().feel["SCUS-94163"])
    }

    private fun backup() = SettingsBackupRepository(
        context, AppPreferences(context), PerGameSettingsRepository(context), CheatRepository(context)
    )

    private fun card(name: String) =
        File(EmulatorStorage.memoryCardsDir(context, AppPreferences(context).getEmulatorDataPathSync()), name)

    private fun cardOf(byte: Int) = ByteArray(PS1_MEMORY_CARD_SIZE_BYTES.toInt()) { byte.toByte() }

    @Test fun aDamagedBackupLeavesCardsAndSettingsAlone() = runBlocking {
        val mine = card("Tekken 3 (2).mcd").apply { writeBytes(cardOf(1)) }
        val bytes = ByteArrayOutputStream().also { backup().writeBackup(it) }.toByteArray()
        mine.writeBytes(cardOf(2))
        AppPreferences(context).setShowRecentGames(false)

        // Cut in the middle of the archive, as after a download that stopped.
        val cut = ByteArrayInputStream(bytes.copyOf(bytes.size * 2 / 3))
        assertTrue(runCatching { backup().restoreBackup(cut) }.isFailure)
        assertArrayEquals(cardOf(2), mine.readBytes())
        assertEquals(false, AppPreferences(context).showRecentGames.first())

        backup().restoreBackup(ByteArrayInputStream(bytes))
        assertArrayEquals(cardOf(1), mine.readBytes())
    }

    @Test fun aFileThatIsNoBackupIsRefused() = runBlocking {
        assertTrue(runCatching { backup().restoreBackup(ByteArrayInputStream("no archive".toByteArray())) }.isFailure)
        val other = ByteArrayOutputStream().also { out ->
            ZipOutputStream(out).use { it.putNextEntry(ZipEntry("photo.jpg")); it.write(1); it.closeEntry() }
        }
        assertTrue(runCatching { backup().restoreBackup(ByteArrayInputStream(other.toByteArray())) }.isFailure)
    }

    @Test fun foldersOfAnotherPhoneDoNotReplaceThoseOfThisOne() = runBlocking {
        val preferences = AppPreferences(context)
        val here = File(context.filesDir, "games").apply { mkdirs() }
        preferences.setBiosPath(here.path)
        // Nothing can be made below a file: as good as a card that is out.
        val missingCard = File(File(here, "file").apply { writeText("") }, "data").path
        val bytes = ByteArrayOutputStream().also { out ->
            ZipOutputStream(out).use { zip ->
                zip.putNextEntry(ZipEntry("settings.json"))
                zip.write(preferences.exportJson().put("biosPath", "content://other.phone/tree/bios")
                    .put("emulatorDataPath", missingCard).toString().toByteArray())
                zip.closeEntry()
            }
        }.toByteArray()
        backup().restoreBackup(ByteArrayInputStream(bytes))
        val restored = preferences.exportJson()
        assertEquals(here.path, restored.optString("biosPath"))
        assertEquals("", restored.optString("emulatorDataPath").takeIf { it != "null" }.orEmpty())
    }

    @Test fun newControlOptionsTravelWithCloudProfiles() {
        listOf(
            "touchStickDeadzone", "overlayAutoDimSeconds", "gamepadHotkeys", "gameMenuEdgeHandle",
            "gameMenuHandleStyle", "gameMenuHandleGestures", "quickDockActions"
        ).forEach { assertTrue(it, it in EMULATOR_CLOUD_KEYS) }
    }
}
