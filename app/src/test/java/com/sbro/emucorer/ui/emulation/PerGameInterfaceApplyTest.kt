package com.sbro.emucorer.ui.emulation

import android.content.Context
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.PerGameInterfaceSettings
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertEquals
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(manifest = Config.NONE, sdk = [35])
class PerGameInterfaceApplyTest {
    private val context: Context = RuntimeEnvironment.getApplication()

    private val global = PerGameInterfaceSettings(
        overlayShow = true,
        overlayScale = 110,
        overlayOpacity = 60,
        hideOverlayOnGamepad = false,
        keepScreenOn = true,
        leftStickSensitivity = 120,
        rightStickSensitivity = 90,
        invertLeftStick = false,
        invertRightStick = true,
        invertLeftStickHorizontal = false,
        invertRightStickHorizontal = true,
        fpsOverlayCorner = AppPreferences.FPS_OVERLAY_CORNER_TOP_LEFT,
        fpsOverlayScale = 90,
        fpsOverlayMetrics = 3,
        autoSaveEnabled = false,
        autoSaveIntervalMinutes = 2
    )

    @Test fun stateMapsEveryInterfaceSetting() {
        val state = EmulationUiState().withInterfaceSettings(global)
        assertEquals(global, state.toInterfaceSettings())
    }

    @Test fun gameOverridesApplyAndRestoreTheGlobalValuesAfterwards() {
        val game = requireNotNull(
            global.copy(overlayScale = 140, keepScreenOn = false, autoSaveEnabled = true, autoSaveIntervalMinutes = 9)
                .overridesComparedWith(global)
        )
        val before = EmulationUiState().withInterfaceSettings(global)

        val playing = before.withInterfaceSettings(game.resolveAgainst(global))
        assertEquals(140, playing.overlayScale)
        assertEquals(false, playing.keepScreenOn)
        assertEquals(true, playing.autoSaveEnabled)
        assertEquals(9, playing.autoSaveIntervalMinutes)
        // Values the game does not own keep following the app settings.
        assertEquals(global.overlayOpacity, playing.overlayOpacity)
        assertEquals(global.rightStickSensitivity, playing.rightStickSensitivity)

        // Leaving the game drops its overrides: the state returns to exactly the global values.
        val after = playing.withInterfaceSettings(global)
        assertEquals(before, after)
    }

    @Test fun globalChangesWhilePlayingDoNotBeatTheGameOverride() {
        val game = requireNotNull(global.copy(overlayOpacity = 20).overridesComparedWith(global))
        val newGlobal = global.copy(overlayOpacity = 95, fpsOverlayScale = 150)
        val resolved = game.resolveAgainst(newGlobal)
        assertEquals(20, resolved.overlayOpacity)
        assertEquals(150, resolved.fpsOverlayScale)
    }

    @Test fun globalInterfaceSettingsReadTheAppPreferences() = runBlocking {
        val preferences = AppPreferences(context)
        preferences.setOverlayShow(false)
        preferences.setOverlayScale(120)
        preferences.setOverlayOpacity(45)
        preferences.setHideOverlayOnGamepad(false)
        preferences.setKeepScreenOn(false)
        preferences.setLeftStickSensitivity(150)
        preferences.setRightStickSensitivity(70)
        preferences.setInvertLeftStick(true)
        preferences.setInvertRightStickHorizontal(true)
        preferences.setFpsOverlayCorner(AppPreferences.FPS_OVERLAY_CORNER_BOTTOM_RIGHT)
        preferences.setFpsOverlayScale(125)
        preferences.setAutoSaveEnabled(true)
        preferences.setAutoSaveIntervalMinutes(12)

        val read = preferences.readInterfaceSettings()
        assertEquals(false, read.overlayShow)
        assertEquals(120, read.overlayScale)
        assertEquals(45, read.overlayOpacity)
        assertEquals(false, read.hideOverlayOnGamepad)
        assertEquals(false, read.keepScreenOn)
        assertEquals(150, read.leftStickSensitivity)
        assertEquals(70, read.rightStickSensitivity)
        assertEquals(true, read.invertLeftStick)
        assertEquals(true, read.invertRightStickHorizontal)
        assertEquals(AppPreferences.FPS_OVERLAY_CORNER_BOTTOM_RIGHT, read.fpsOverlayCorner)
        assertEquals(125, read.fpsOverlayScale)
        assertEquals(true, read.autoSaveEnabled)
        assertEquals(12, read.autoSaveIntervalMinutes)
        assertEquals(emptySet<String>(), read.providedKeys)
    }
}
