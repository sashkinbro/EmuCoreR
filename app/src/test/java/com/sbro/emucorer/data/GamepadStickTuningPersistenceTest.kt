package com.sbro.emucorer.data

import android.content.Context
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.runBlocking
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(manifest = Config.NONE, sdk = [35])
class GamepadStickTuningPersistenceTest {
    private val context: Context = RuntimeEnvironment.getApplication()

    private val tuningKeys = listOf(
        "gamepadLeftStickNegativeDeadzone",
        "gamepadRightStickNegativeDeadzone",
        "gamepadLeftStickAntiDeadzone",
        "gamepadRightStickAntiDeadzone",
        "gamepadLeftStickCurve",
        "gamepadRightStickCurve"
    )

    private suspend fun AppPreferences.applyCustomTuning() {
        setGamepadLeftStickNegativeDeadzone(7)
        setGamepadRightStickNegativeDeadzone(8)
        setGamepadLeftStickAntiDeadzone(9)
        setGamepadRightStickAntiDeadzone(10)
        setGamepadLeftStickCurve(120)
        setGamepadRightStickCurve(110)
    }

    private suspend fun AppPreferences.assertCustomTuning() {
        val snapshot = settingsSnapshot.first()
        assertEquals(7, snapshot.gamepadLeftStickNegativeDeadzone)
        assertEquals(8, snapshot.gamepadRightStickNegativeDeadzone)
        assertEquals(9, snapshot.gamepadLeftStickAntiDeadzone)
        assertEquals(10, snapshot.gamepadRightStickAntiDeadzone)
        assertEquals(120, snapshot.gamepadLeftStickCurve)
        assertEquals(110, snapshot.gamepadRightStickCurve)
    }

    private suspend fun AppPreferences.resetTuning() {
        setGamepadLeftStickNegativeDeadzone(AppPreferences.DEFAULT_GAMEPAD_STICK_NEGATIVE_DEADZONE)
        setGamepadRightStickNegativeDeadzone(AppPreferences.DEFAULT_GAMEPAD_STICK_NEGATIVE_DEADZONE)
        setGamepadLeftStickAntiDeadzone(AppPreferences.DEFAULT_GAMEPAD_STICK_ANTI_DEADZONE)
        setGamepadRightStickAntiDeadzone(AppPreferences.DEFAULT_GAMEPAD_STICK_ANTI_DEADZONE)
        setGamepadLeftStickCurve(AppPreferences.DEFAULT_GAMEPAD_STICK_CURVE)
        setGamepadRightStickCurve(AppPreferences.DEFAULT_GAMEPAD_STICK_CURVE)
    }

    @Test
    fun exportImportRoundTripsStickTuning() = runBlocking {
        val preferences = AppPreferences(context)
        preferences.applyCustomTuning()
        val exported = preferences.exportJson()
        tuningKeys.forEach { assertTrue("export lacks $it", exported.has(it)) }

        preferences.resetTuning()
        assertEquals(AppPreferences.DEFAULT_GAMEPAD_STICK_CURVE, preferences.gamepadLeftStickCurve.first())

        preferences.importJson(exported)
        preferences.assertCustomTuning()
    }

    @Test
    fun importClampsOutOfRangeStickTuning() = runBlocking {
        val preferences = AppPreferences(context)
        val hostile = preferences.exportJson().apply {
            put("gamepadLeftStickNegativeDeadzone", 999)
            put("gamepadRightStickAntiDeadzone", -5)
            put("gamepadLeftStickCurve", 10)
            put("gamepadRightStickCurve", 9999)
        }
        preferences.importJson(hostile)
        assertEquals(AppPreferences.GAMEPAD_STICK_NEGATIVE_DEADZONE_MAX, preferences.gamepadLeftStickNegativeDeadzone.first())
        assertEquals(0, preferences.gamepadRightStickAntiDeadzone.first())
        assertEquals(AppPreferences.GAMEPAD_STICK_CURVE_MIN, preferences.gamepadLeftStickCurve.first())
        assertEquals(AppPreferences.GAMEPAD_STICK_CURVE_MAX, preferences.gamepadRightStickCurve.first())
    }

    @Test
    fun cloudProfileCarriesStickTuning() = runBlocking {
        val preferences = AppPreferences(context)
        preferences.applyCustomTuning()
        val cloud = preferences.exportEmulatorCloudJson()
        tuningKeys.forEach { assertTrue("cloud profile lacks $it", cloud.has(it)) }

        preferences.resetTuning()
        preferences.importEmulatorCloudJson(JSONObject(cloud.toString()))
        preferences.assertCustomTuning()
    }

    @Test
    fun perGameProfileRoundTripsStickTuning() {
        val repository = PerGameSettingsRepository(context)
        val profile = PerGameSettings(
            gameKey = "content://games/stick-tuning.iso",
            gameTitle = "Stick Tuning",
            gamepadLeftStickNegativeDeadzone = 7,
            gamepadRightStickNegativeDeadzone = 8,
            gamepadLeftStickAntiDeadzone = 9,
            gamepadRightStickAntiDeadzone = 10,
            gamepadLeftStickCurve = 120,
            gamepadRightStickCurve = 110
        )
        repository.save(profile)
        val restored = repository.get(profile.gameKey)!!
        assertEquals(7, restored.gamepadLeftStickNegativeDeadzone)
        assertEquals(8, restored.gamepadRightStickNegativeDeadzone)
        assertEquals(9, restored.gamepadLeftStickAntiDeadzone)
        assertEquals(10, restored.gamepadRightStickAntiDeadzone)
        assertEquals(120, restored.gamepadLeftStickCurve)
        assertEquals(110, restored.gamepadRightStickCurve)
    }
}
