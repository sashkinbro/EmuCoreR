package com.sbro.emucorer.data

import android.content.Context
import com.sbro.emucorer.core.EcrOptions
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.runBlocking
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream

/** Widescreen had a second switch among the core options once; what players stored there is not lost. */
@RunWith(RobolectricTestRunner::class)
@Config(manifest = Config.NONE, sdk = [35])
class WidescreenSwitchCarryOverTest {
    private val context: Context = RuntimeEnvironment.getApplication()
    private val preferences = AppPreferences(context)

    @Test
    fun theStoredCoreOptionMovesToTheSwitchOnce() = runBlocking {
        listOf(true, false).forEach { stored ->
            EcrOptions.initialize(context)
            preferences.setEnableWidescreenPatches(!stored)
            EcrOptions.set(KEY, stored.toString())

            preferences.adoptWidescreenCoreOption()
            assertEquals(stored, preferences.enableWidescreenPatches.first())
            // Gone from the file too, so it can't decide after a restart.
            EcrOptions.initialize(context)
            assertNull(EcrOptions.value(KEY))
            assertFalse(KEY in EcrOptions.persistedEntries())

            preferences.setEnableWidescreenPatches(!stored)
            preferences.adoptWidescreenCoreOption()
            assertEquals("The player's later choice stays", !stored, preferences.enableWidescreenPatches.first())
        }
    }

    @Test
    fun withoutAStoredCoreOptionTheSwitchStays() = runBlocking {
        EcrOptions.initialize(context)
        EcrOptions.remove(KEY)
        listOf(true, false).forEach { chosen ->
            preferences.setEnableWidescreenPatches(chosen)
            preferences.adoptWidescreenCoreOption()
            assertEquals(chosen, preferences.enableWidescreenPatches.first())
        }
    }

    @Test
    fun aBackupOfAnEarlierVersionTurnsTheSwitchOn() = runBlocking {
        val backup = SettingsBackupRepository(
            context, preferences, PerGameSettingsRepository(context), CheatRepository(context)
        )
        preferences.setEnableWidescreenPatches(false)
        val settings = preferences.exportJson()
        val bytes = ByteArrayOutputStream().also { output ->
            ZipOutputStream(output).use { zip ->
                mapOf(
                    "settings.json" to settings,
                    "core-options.json" to JSONObject().put("swanstation_GPU_WidescreenHack", "true")
                ).forEach { (name, json) ->
                    zip.putNextEntry(ZipEntry(name))
                    zip.write(json.toString().toByteArray())
                    zip.closeEntry()
                }
            }
        }.toByteArray()

        backup.restoreBackup(ByteArrayInputStream(bytes))

        assertTrue(preferences.enableWidescreenPatches.first())
        assertNull(EcrOptions.value(KEY))
    }

    @Test
    fun theCoreOptionOfAGameMovesToTheSwitchOfTheGame() {
        listOf("ecr_", "swanstation_").forEach { prefix ->
            listOf(true, false).forEach { stored ->
                val old = JSONObject()
                    .put("gameKey", "crash.cue")
                    .put("gameTitle", "Crash")
                    // The core option was given to the core last, so it won over this one.
                    .put("enableWidescreenPatches", !stored)
                    .put(
                        "coreOptions",
                        JSONObject().put(prefix + "GPU_WidescreenHack", stored.toString()).put("ecr_GPU_MSAA", "4")
                    )
                assertCarried(old, stored)
                old.remove("enableWidescreenPatches")
                assertCarried(old, stored)
            }
        }
        val untouched = JSONObject().put("gameKey", "crash.cue").put("gameTitle", "Crash").toPerGameSettings()
        assertFalse("Such a game follows the app", "enableWidescreenPatches" in untouched.providedKeys.orEmpty())
    }

    private fun assertCarried(old: JSONObject, stored: Boolean) {
        val profile = old.toPerGameSettings()
        assertEquals(stored, profile.enableWidescreenPatches)
        assertTrue("enableWidescreenPatches" in profile.providedKeys.orEmpty())
        assertEquals(mapOf("ecr_GPU_MSAA" to "4"), profile.coreOptions)

        val written = profile.toJson()
        assertEquals(stored, written.getBoolean("enableWidescreenPatches"))
        assertFalse(written.getJSONObject("coreOptions").has(KEY))
    }

    private companion object {
        const val KEY = "ecr_GPU_WidescreenHack"
    }
}
