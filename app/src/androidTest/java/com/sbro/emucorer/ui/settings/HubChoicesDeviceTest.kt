package com.sbro.emucorer.ui.settings

import android.content.Context
import android.graphics.Bitmap
import android.graphics.Color
import androidx.compose.foundation.layout.Column
import androidx.compose.material3.MaterialTheme
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.graphics.asAndroidBitmap
import androidx.compose.ui.test.assertIsNotSelected
import androidx.compose.ui.test.assertIsSelected
import androidx.compose.ui.test.junit4.createComposeRule
import androidx.compose.ui.test.onAllNodesWithText
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import com.sbro.emucorer.R
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.HomeBackgroundType
import com.sbro.emucorer.data.TouchControlVisualStyle
import com.sbro.emucorer.data.store.StoreApplier
import com.sbro.emucorer.data.store.StoreApplyResult
import com.sbro.emucorer.data.store.StoreInstalls
import com.sbro.emucorer.data.store.StoreKind
import com.sbro.emucorer.data.store.StoreWallpapers
import com.sbro.emucorer.ui.common.AppliedControlSkin
import com.sbro.emucorer.ui.common.rememberAppliedControlSkin
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.runBlocking
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assume.assumeTrue
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File

/** Changes the app's settings, so it runs only in the test copy of the app, never in the player's own. */
@RunWith(AndroidJUnit4::class)
class HubChoicesDeviceTest {

    @get:Rule
    val compose = createComposeRule()

    private val context: Context = InstrumentationRegistry.getInstrumentation().targetContext.applicationContext
    private val preferences = AppPreferences(context)
    private val installs = StoreInstalls.getInstance(context)

    private fun picture(file: File, color: Int) = file.outputStream().use {
        Bitmap.createBitmap(64, 64, Bitmap.Config.ARGB_8888).apply { eraseColor(color) }.compress(Bitmap.CompressFormat.PNG, 100, it)
    }

    private fun install(kind: StoreKind, id: String, manifest: String, fill: (File) -> Unit) {
        val directory = File(StoreInstalls.kindDirectory(context, kind), id).apply { mkdirs() }
        File(directory, manifest).writeText(
            """{"formatVersion":1,"id":"$id","version":1,"skin":{"images":{"cross":"cross.png"}}}"""
        )
        fill(directory)
    }

    @Before
    fun installPackages() {
        assumeTrue(context.packageName.endsWith(".smoke"))
        install(StoreKind.CONTROLS, SKIN, "controls.json") { picture(File(it, "cross.png"), Color.RED) }
        install(StoreKind.WALLPAPER, WALLPAPER, "wallpaper.json") { picture(File(it, "wallpaper.png"), Color.GREEN) }
        install(StoreKind.WALLPAPER, OTHER_WALLPAPER, "wallpaper.json") { picture(File(it, "wallpaper.png"), Color.BLUE) }
        installs.refresh()
        runBlocking {
            preferences.setTouchControlSkinPack(null)
            preferences.setTouchControlVisualStyle(TouchControlVisualStyle.CLASSIC)
        }
    }

    @After
    fun removePackages() {
        if (!context.packageName.endsWith(".smoke")) return
        runBlocking {
            listOf(SKIN, WALLPAPER, OTHER_WALLPAPER).forEach { installs.remove(it) }
            preferences.setTouchControlSkinPack(null)
        }
    }

    private fun waitFor(text: String) = compose.waitUntil(10_000) { compose.onAllNodesWithText(text).fetchSemanticsNodes().isNotEmpty() }

    @Test
    fun skinStandsInTheRowIsAppliedAndLeavesWithABuiltInStyle() {
        var style by mutableStateOf(TouchControlVisualStyle.CLASSIC)
        compose.setContent {
            MaterialTheme {
                Column {
                    TouchControlStyleChoice(style) {
                        style = it
                        runBlocking { preferences.setTouchControlVisualStyle(it); preferences.setTouchControlSkinPack(null) }
                    }
                }
            }
        }
        val classic = context.getString(R.string.settings_customization_touch_style_classic)
        waitFor("Test skin")
        compose.onNodeWithText("Test skin").assertIsNotSelected()
        compose.onNodeWithText(classic).assertIsSelected()

        compose.onNodeWithText("Test skin").performClick()
        compose.waitUntil(5_000) { runBlocking { preferences.touchControlSkinPack.first() } == SKIN }
        compose.waitForIdle()
        compose.onNodeWithText("Test skin").assertIsSelected()
        compose.onNodeWithText(classic).assertIsNotSelected()

        compose.onNodeWithText(classic).performScrollTo().performClick()
        compose.waitForIdle()
        assertNull(runBlocking { preferences.touchControlSkinPack.first() })
    }

    @Test
    fun ordinaryControlsAreNeverShownBeforeTheSkin() {
        runBlocking { preferences.setTouchControlSkinPack(SKIN) }
        val seen = mutableListOf<AppliedControlSkin>()
        compose.setContent { rememberAppliedControlSkin().let { if (seen.lastOrNull() !== it) seen += it } }
        compose.waitUntil(10_000) { seen.lastOrNull()?.loaded == true }
        assertFalse("the first frame waits", seen.first().loaded)
        seen.filter { it.loaded }.forEach { assertNotNull(it.bitmaps) }
        val art = seen.last().bitmaps!!.images.getValue("cross").asAndroidBitmap().copy(Bitmap.Config.ARGB_8888, false)
        assertEquals(Color.RED, art.getPixel(art.width / 2, art.height / 2))
    }

    @Test
    fun theWallpaperInUseIsFoundByItsPicture() = runBlocking {
        val applier = StoreApplier(context)
        assertEquals(StoreApplyResult.APPLIED, applier.applyChoice(WALLPAPER, null))
        assertEquals(HomeBackgroundType.IMAGE, preferences.homeBackgroundType.first())
        assertEquals(WALLPAPER, StoreWallpapers.appliedId(context, HomeBackgroundType.IMAGE))
        assertEquals(StoreApplyResult.APPLIED, applier.applyChoice(OTHER_WALLPAPER, null))
        assertEquals(OTHER_WALLPAPER, StoreWallpapers.appliedId(context, HomeBackgroundType.IMAGE))
        assertNull(StoreWallpapers.appliedId(context, HomeBackgroundType.BUILT_IN))
        assertEquals(StoreApplyResult.NOT_INSTALLED, applier.applyChoice("not-there", null))
    }

    private companion object {
        const val SKIN = "test-skin"
        const val WALLPAPER = "test-wallpaper"
        const val OTHER_WALLPAPER = "test-wallpaper-two"
    }
}
