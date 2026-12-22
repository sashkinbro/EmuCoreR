package com.sbro.emucorer.ui.common

import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import androidx.compose.material3.MaterialTheme
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.asAndroidBitmap
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.test.assertHeightIsEqualTo
import androidx.compose.ui.test.assertWidthIsEqualTo
import androidx.compose.ui.test.captureToImage
import androidx.compose.ui.test.junit4.createComposeRule
import androidx.compose.ui.test.onNodeWithContentDescription
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File
import kotlin.math.abs

/** Covers come square (by the serial) and upright (from the catalog); neither may lose its edges. */
@RunWith(AndroidJUnit4::class)
class GameCoverThumbnailInstrumentedTest {

    @get:Rule
    val compose = createComposeRule()

    private val folder = File(InstrumentationRegistry.getInstrumentation().targetContext.cacheDir, "cover-test").apply { mkdirs() }

    /** A blue picture in a red frame, a tenth of the width thick. */
    private fun cover(width: Int, height: Int): String {
        val bitmap = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888)
        val edge = width / 10f
        Canvas(bitmap).run {
            drawColor(Color.RED)
            drawRect(edge, edge, width - edge, height - edge, Paint().apply { color = Color.BLUE })
        }
        return File(folder, "${System.nanoTime()}.png").apply {
            outputStream().use { bitmap.compress(Bitmap.CompressFormat.PNG, 100, it) }
        }.path
    }

    private fun assertShownWhole(coverPath: String?, fallbackPath: String?, height: Dp) {
        compose.setContent {
            MaterialTheme {
                GameCoverThumbnail(
                    coverPath = coverPath,
                    fallbackCoverPath = fallbackPath,
                    fallbackTitle = "cover",
                    width = 90.dp,
                    modifier = Modifier.testTag("cover")
                )
            }
        }
        compose.waitUntil(10_000) {
            runCatching { compose.onNodeWithContentDescription("cover").assertExists() }.isSuccess
        }
        compose.waitForIdle()
        compose.onNodeWithTag("cover").assertWidthIsEqualTo(90.dp).assertHeightIsEqualTo(height)
        val shown = compose.onNodeWithTag("cover").captureToImage().asAndroidBitmap().copy(Bitmap.Config.ARGB_8888, false)
        val inset = shown.width / 25
        val centerX = shown.width / 2
        val centerY = shown.height / 2
        listOf(
            inset to centerY, shown.width - 1 - inset to centerY, centerX to inset, centerX to shown.height - 1 - inset
        ).forEach { (x, y) -> assertColor(Color.RED, shown.getPixel(x, y), "$x,$y of ${shown.width}x${shown.height}") }
        assertColor(Color.BLUE, shown.getPixel(centerX, centerY), "center")
    }

    private fun assertColor(expected: Int, actual: Int, where: String) = assertTrue(
        "$where is ${Integer.toHexString(actual)}",
        abs(Color.red(expected) - Color.red(actual)) < 40 && abs(Color.blue(expected) - Color.blue(actual)) < 40
    )

    @Test
    fun squareCoverIsWhole() = assertShownWhole(cover(500, 500), null, 90.dp)

    @Test
    fun uprightCoverIsWhole() = assertShownWhole(cover(300, 400), null, 120.dp)

    @Test
    fun catalogCoverTakesThePlaceOfAMissingOne() = assertShownWhole("/no/such/cover.jpg", cover(300, 400), 120.dp)
}
