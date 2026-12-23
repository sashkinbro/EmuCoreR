package com.sbro.emucorer.navigation

import android.os.Looper
import androidx.activity.ComponentActivity
import androidx.activity.compose.BackHandler
import androidx.activity.compose.setContent
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config

/** System back must still reach the app's BackHandlers once it is routed through [UniformInAppBack]. */
@RunWith(RobolectricTestRunner::class)
@Config(manifest = Config.NONE, sdk = [35])
class UniformInAppBackTest {
    private fun idle() = shadowOf(Looper.getMainLooper()).idle()

    @Test
    fun systemBackReachesBackHandlerOnlyWhileItIsEnabled() {
        val activity = Robolectric.buildActivity(ComponentActivity::class.java).setup().get()
        var enabled by mutableStateOf(true)
        var outer = 0
        var inner = 0
        activity.setContent {
            UniformInAppBack(activity) {
                BackHandler { outer++ }
                BackHandler(enabled = enabled) { inner++ }
            }
        }
        idle()

        assertTrue(activity.onBackPressedDispatcher.hasEnabledCallbacks())
        activity.onBackPressedDispatcher.onBackPressed()
        idle()
        assertEquals("the innermost enabled handler takes back", 1, inner)
        assertEquals(0, outer)

        enabled = false
        idle()
        activity.onBackPressedDispatcher.onBackPressed()
        idle()
        assertEquals(1, inner)
        assertEquals("a disabled handler passes back to the next one", 1, outer)
    }

    @Test
    fun noEnabledHandlerLeavesBackToTheSystem() {
        val activity = Robolectric.buildActivity(ComponentActivity::class.java).setup().get()
        activity.setContent {
            UniformInAppBack(activity) {
                BackHandler(enabled = false) { }
            }
        }
        idle()

        assertFalse(activity.onBackPressedDispatcher.hasEnabledCallbacks())
    }
}
