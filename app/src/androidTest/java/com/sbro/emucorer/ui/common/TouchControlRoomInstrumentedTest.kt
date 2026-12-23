package com.sbro.emucorer.ui.common

import android.graphics.Bitmap
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.size
import androidx.compose.material3.MaterialTheme
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.asAndroidBitmap
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.test.captureToImage
import androidx.compose.ui.test.junit4.createComposeRule
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.performTouchInput
import androidx.compose.ui.unit.dp
import androidx.test.ext.junit.runners.AndroidJUnit4
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith

/** A see-through control is drawn into a picture of its own; what reaches past the control must not be cut off there. */
@RunWith(AndroidJUnit4::class)
class TouchControlRoomInstrumentedTest {

    @get:Rule
    val compose = createComposeRule()

    private fun room() = compose.onNodeWithTag("room")

    /** Pixels lit outside the middle [part] of the room. */
    private fun litOutside(part: Float): Int {
        val shot = room().captureToImage().asAndroidBitmap().copy(Bitmap.Config.ARGB_8888, false)
        val from = (shot.width * (1f - part) / 2f).toInt() - 1
        val to = shot.width - from
        var lit = 0
        for (y in 0 until shot.height) for (x in 0 until shot.width) {
            if (x in from until to && y in from until to) continue
            if (shot.getPixel(x, y) and 0xFF > 24) lit++
        }
        return lit
    }

    @Test
    fun thumbAtFullTiltIsNotCutOff() {
        var alpha by mutableStateOf(1f)
        var tilt = 0f to 0f
        compose.setContent {
            MaterialTheme {
                Box(Modifier.size(300.dp).background(Color.Black).testTag("room"), contentAlignment = Alignment.Center) {
                    VectorAnalogStick(analogSize = 140.dp, alpha = alpha, onValueChange = { x, y -> tilt = x to y })
                }
            }
        }
        for ((x, y) in listOf(1f to 0f, -1f to 0f, 0f to 1f, 0f to -1f)) {
            fun held(a: Float): Int {
                alpha = a
                compose.waitForIdle()
                room().performTouchInput {
                    down(center)
                    moveTo(center + Offset(x, y) * (width / 2f - 4f))
                }
                compose.waitForIdle()
                assertEquals("the touch still tilts the stick", x to y, tilt)
                return litOutside(140f / 300f).also { room().performTouchInput { up() }; compose.waitForIdle() }
            }
            val solid = held(1f)
            val seeThrough = held(0.8f)
            assertTrue("$x,$y: the solid thumb reaches out ($solid px)", solid > 100)
            assertTrue("$x,$y: $seeThrough of $solid px outside", seeThrough > solid * 0.8f)
        }
    }

    @Test
    fun pressedArrowIsNotCutOffAndTheTouchAreaIsTheSame() {
        var alpha by mutableStateOf(1f)
        var directions = emptySet<OverlayDpadDirection>()
        compose.setContent {
            MaterialTheme {
                Box(Modifier.size(300.dp).background(Color.Black).testTag("room"), contentAlignment = Alignment.Center) {
                    VectorDpadCluster(size = 150.dp, alpha = alpha, onDirectionsChange = { directions = it })
                }
            }
        }
        fun press(a: Float, at: Float): Int {
            alpha = a
            compose.waitForIdle()
            room().performTouchInput { down(center - Offset(at * density, 0f)) }
            compose.waitForIdle()
            return litOutside(0.5f).also { room().performTouchInput { up() }; compose.waitForIdle() }
        }
        val solid = press(1f, 60f)
        val seeThrough = press(0.8f, 60f)
        assertTrue("the solid arrow reaches out ($solid px)", solid > 20)
        assertTrue("$seeThrough of $solid px outside", seeThrough > solid * 0.8f)

        fun touched(at: Float): Set<OverlayDpadDirection> {
            room().performTouchInput { down(center - Offset(at * density, 0f)) }
            compose.waitForIdle()
            return directions.also { room().performTouchInput { up() }; compose.waitForIdle() }
        }
        assertEquals(setOf(OverlayDpadDirection.Left), touched(70f))
        // In the added room, but not on the control.
        assertEquals(emptySet<OverlayDpadDirection>(), touched(82f))
    }
}
