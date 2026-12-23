package com.sbro.emucorer.ui.emulation

import android.content.Intent
import androidx.activity.compose.setContent
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.test.SemanticsNodeInteraction
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.hasAnyDescendant
import androidx.compose.ui.test.hasClickAction
import androidx.compose.ui.test.hasContentDescription
import androidx.compose.ui.test.hasText
import androidx.compose.ui.test.isFocusable
import androidx.compose.ui.test.isFocused
import androidx.compose.ui.test.junit4.v2.createEmptyComposeRule
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.unit.dp
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import com.sbro.emucorer.R
import com.sbro.emucorer.RuntimeTestActivity
import com.sbro.emucorer.data.GameMenuLayoutStyle
import org.junit.After
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith

/** The chosen tab of the game menu can be seen in every layout, also when the shoulder buttons choose it. */
@RunWith(AndroidJUnit4::class)
class GameMenuLayoutInstrumentedTest {
    @get:Rule val compose = createEmptyComposeRule()
    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val tabs = EmulationMenuTab.entries
    private var activity: RuntimeTestActivity? = null
    private var selected by mutableStateOf(EmulationMenuTab.Session)

    private fun show(style: GameMenuLayoutStyle, first: EmulationMenuTab) {
        selected = first
        instrumentation.setInTouchMode(false)  // as with a gamepad; a button takes no focus after a touch
        val launched = instrumentation.startActivitySync(
            Intent(instrumentation.targetContext, RuntimeTestActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        ) as RuntimeTestActivity
        activity = launched
        val requesters = tabs.associateWith { FocusRequester() }
        instrumentation.runOnMainSync {
            launched.setContent {
                MaterialTheme {
                    GameMenuLayoutHost(
                        style = style,
                        modifier = Modifier.width(360.dp),
                        menuTabs = tabs,
                        selectedMenuTab = selected,
                        selectedTabScrollState = rememberScrollState(),
                        railFocusRequesters = requesters,
                        contentBottomPadding = 0.dp,
                        rightInset = 0.dp,
                        sectionSpacing = 8.dp,
                        onSelectTab = { selected = it },
                        onClose = {},
                        content = { Text("content of $selected", Modifier.fillMaxWidth().testTag("content")) }
                    )
                }
            }
        }
        compose.waitForIdle()
    }

    private fun lastTab(): SemanticsNodeInteraction {
        val label = instrumentation.targetContext.getString(R.string.achievements_title)
        val isLabel = hasText(label) or hasContentDescription(label)
        return compose.onNode(isFocused() and (isLabel or hasAnyDescendant(isLabel)), useUnmergedTree = true)
    }

    private fun choosesTheLastTab(style: GameMenuLayoutStyle) {
        show(style, EmulationMenuTab.Session)
        instrumentation.runOnMainSync { selected = EmulationMenuTab.Achievements }
        compose.waitForIdle()
        compose.onNodeWithText("content of Achievements").assertIsDisplayed()
        lastTab().assertIsDisplayed()
    }

    @Test fun compactRowFollowsTheChosenTab() = choosesTheLastTab(GameMenuLayoutStyle.COMPACT)
    @Test fun commandCenterRowFollowsTheChosenTab() = choosesTheLastTab(GameMenuLayoutStyle.COMMAND_CENTER)

    /** Upright: every tab can be hit with a finger, and the settings keep a usable width. */
    private fun fitsAnUprightPhone(style: GameMenuLayoutStyle) {
        show(style, EmulationMenuTab.Session)
        tabs.forEach { tab ->
            instrumentation.runOnMainSync { selected = tab }
            compose.waitForIdle()
            val density = instrumentation.targetContext.resources.displayMetrics.density
            val tiles = compose.onAllNodes(isFocusable() and hasClickAction(), useUnmergedTree = true).fetchSemanticsNodes()
            assertTrue("no tabs", tiles.size >= 2)
            tiles.forEach { tile ->
                assertTrue("a tab of ${tile.size.width / density} dp in $style", tile.size.width / density >= 40f)
            }
            val content = compose.onNodeWithTag("content").fetchSemanticsNode().size.width / density
            assertTrue("$content dp for the settings in $style", content >= 200f)
        }
    }

    @Test fun sidebarFitsAnUprightPhone() = fitsAnUprightPhone(GameMenuLayoutStyle.SIDEBAR)
    @Test fun dashboardFitsAnUprightPhone() = fitsAnUprightPhone(GameMenuLayoutStyle.DASHBOARD)
    @Test fun commandCenterFitsAnUprightPhone() = fitsAnUprightPhone(GameMenuLayoutStyle.COMMAND_CENTER)
    @Test fun compactFitsAnUprightPhone() = fitsAnUprightPhone(GameMenuLayoutStyle.COMPACT)

    @After fun close() {
        instrumentation.setInTouchMode(true)
        activity?.let { shown -> instrumentation.runOnMainSync { shown.finish() } }
        activity = null
    }
}
