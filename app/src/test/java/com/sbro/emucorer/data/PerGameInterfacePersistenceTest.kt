package com.sbro.emucorer.data

import android.content.Context
import kotlinx.coroutines.runBlocking
import org.json.JSONArray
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

@RunWith(RobolectricTestRunner::class)
@Config(manifest = Config.NONE, sdk = [35])
class PerGameInterfacePersistenceTest {
    private val context: Context = RuntimeEnvironment.getApplication()
    private val overrides = requireNotNull(
        PerGameInterfaceSettings(
            overlayScale = 130,
            leftStickSensitivity = 160,
            invertRightStick = true,
            fpsOverlayCorner = AppPreferences.FPS_OVERLAY_CORNER_BOTTOM_LEFT,
            autoSaveEnabled = true,
            autoSaveIntervalMinutes = 7
        ).overridesComparedWith(PerGameInterfaceSettings())
    )

    private fun profile(key: String, providedKeys: Set<String>? = null) = PerGameSettings(
        gameKey = key,
        gameTitle = "Interface $key",
        gamepadLeftStickSensitivity = 140,
        gamepadLeftStickCurve = 120,
        interfaceSettings = overrides,
        providedKeys = providedKeys
    )

    @Test fun repositoryRoundTripsInterfaceOverridesBesideStickTuning() {
        val repository = PerGameSettingsRepository(context)
        repository.save(profile("/games/full.iso"))
        val restored = repository.get("/games/full.iso")!!
        assertEquals(overrides, restored.interfaceSettings)
        // The existing per-game gamepad stick tuning is untouched by the interface overrides.
        assertEquals(140, restored.gamepadLeftStickSensitivity)
        assertEquals(120, restored.gamepadLeftStickCurve)
    }

    @Test fun sparseProfilesWriteInterfaceOnlyWhenOwned() {
        val repository = PerGameSettingsRepository(context)
        repository.save(profile("/games/sparse.iso", providedKeys = setOf("renderer", "interfaceSettings")))
        assertEquals(overrides, repository.get("/games/sparse.iso")!!.interfaceSettings)

        repository.save(profile("/games/unowned.iso", providedKeys = setOf("renderer")))
        assertNull(repository.get("/games/unowned.iso")!!.interfaceSettings)
    }

    @Test fun legacyAndEmptyProfilesInheritEverything() {
        val repository = PerGameSettingsRepository(context)
        repository.save(PerGameSettings(gameKey = "/games/legacy.iso", gameTitle = "Legacy"))
        assertNull(repository.get("/games/legacy.iso")!!.interfaceSettings)

        repository.save(
            PerGameSettings(
                gameKey = "/games/empty.iso",
                gameTitle = "Empty",
                interfaceSettings = PerGameInterfaceSettings()
            )
        )
        assertNull(repository.get("/games/empty.iso")!!.interfaceSettings)
    }

    @Test fun interfaceOverridesNestInsideTheProfileObject() {
        val repository = PerGameSettingsRepository(context)
        repository.save(profile("/games/nested.iso"))
        val exported = repository.exportJson()
        assertEquals(setOf("profiles"), exported.keys().asSequence().toSet())
        val item = exported.getJSONArray("profiles").getJSONObject(0)
        val nested = item.getJSONObject("interfaceSettings")
        assertEquals(130, nested.getInt("overlayScale"))
        assertFalse("interface keys must not leak to the profile's top level", item.has("overlayScale"))
    }

    @Test fun exportImportRoundTripsAndClampsHostileValues() {
        val repository = PerGameSettingsRepository(context)
        repository.save(profile("/games/export.iso"))
        val exported = repository.exportJson()
        repository.deleteAll()
        repository.importJson(exported)
        assertEquals(overrides, repository.get("/games/export.iso")!!.interfaceSettings)

        val hostile = JSONObject(exported.toString())
        hostile.getJSONArray("profiles").getJSONObject(0).getJSONObject("interfaceSettings")
            .put("overlayScale", 9999)
            .put("autoSaveIntervalMinutes", -4)
        repository.importJson(hostile)
        val clamped = repository.get("/games/export.iso")!!.interfaceSettings!!
        assertEquals(PerGameInterfaceSettings.OVERLAY_SCALE_MAX, clamped.overlayScale)
        assertEquals(PerGameInterfaceSettings.AUTO_SAVE_INTERVAL_MIN, clamped.autoSaveIntervalMinutes)
    }

    @Test fun localBackupCarriesInterfaceOverrides() = runBlocking {
        val preferences = AppPreferences(context)
        val repository = PerGameSettingsRepository(context)
        val backup = SettingsBackupRepository(context, preferences, repository, CheatRepository(context))
        repository.save(profile("/games/backup.iso"))
        val bytes = ByteArrayOutputStream().also { backup.writeBackup(it) }.toByteArray()

        repository.deleteAll()
        assertNull(repository.get("/games/backup.iso"))
        backup.restoreBackup(ByteArrayInputStream(bytes))
        assertEquals(overrides, repository.get("/games/backup.iso")!!.interfaceSettings)
    }

    @Test fun cloudProfileRoundTripKeepsInterfaceOverrides() {
        val repository = PerGameSettingsRepository(context)
        repository.save(profile("/games/cloud.iso"))
        // Firestore hands numbers back as Long and arrays as lists; mimic that round trip.
        val cloud = repository.exportJson().toFirestoreLike().toJsonObject()
        repository.deleteAll()
        repository.importJson(cloud)
        assertEquals(overrides, repository.get("/games/cloud.iso")!!.interfaceSettings)
        assertTrue(cloud.getJSONArray("profiles").getJSONObject(0).has("interfaceSettings"))
    }

    private fun JSONObject.toFirestoreLike(): Map<String, Any?> = buildMap {
        keys().forEach { key -> put(key, opt(key).toFirestoreLikeValue()) }
    }

    private fun Any?.toFirestoreLikeValue(): Any? = when (this) {
        null, JSONObject.NULL -> null
        is JSONObject -> toFirestoreLike()
        is JSONArray -> (0 until length()).map { opt(it).toFirestoreLikeValue() }
        is Int -> toLong()
        is Number -> toDouble()
        else -> this
    }

    private fun Map<*, *>.toJsonObject(): JSONObject = JSONObject().apply {
        forEach { (key, value) -> if (key is String) put(key, value.toJsonValue()) }
    }

    private fun Any?.toJsonValue(): Any = when (this) {
        null -> JSONObject.NULL
        is Map<*, *> -> toJsonObject()
        is List<*> -> JSONArray().apply { this@toJsonValue.forEach { put(it.toJsonValue()) } }
        else -> this
    }
}
