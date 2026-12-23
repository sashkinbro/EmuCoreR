package com.sbro.emucorer.ui.emulation

import android.content.Intent
import androidx.activity.compose.setContent
import androidx.compose.material3.MaterialTheme
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.semantics.SemanticsActions
import androidx.compose.ui.test.SemanticsMatcher
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.junit4.v2.createEmptyComposeRule
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performSemanticsAction
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import com.sbro.emucorer.RuntimeTestActivity
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Test
import org.junit.Rule
import org.junit.runner.RunWith

/** A slider of the game menu saves the number it shows. */
@RunWith(AndroidJUnit4::class)
class LiveSliderRowInstrumentedTest {
    @get:Rule val compose = createEmptyComposeRule()
    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private var activity: RuntimeTestActivity? = null
    private var saved by mutableIntStateOf(100)

    private fun show(range: ClosedFloatingPointRange<Float>, steps: Int) {
        val launched = instrumentation.startActivitySync(
            Intent(instrumentation.targetContext, RuntimeTestActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        ) as RuntimeTestActivity
        activity = launched
        instrumentation.runOnMainSync {
            launched.setContent {
                MaterialTheme {
                    LiveSliderRow(
                        title = "Slider",
                        valueLabelForValue = { "$it%" },
                        value = saved.toFloat(),
                        range = range,
                        steps = steps,
                        onValueChange = { saved = it }
                    )
                }
            }
        }
    }

    private fun moveTo(value: Float) {
        compose.onNode(SemanticsMatcher.keyIsDefined(SemanticsActions.SetProgress))
            .performSemanticsAction(SemanticsActions.SetProgress) { it(value) }
        compose.waitForIdle()
    }

    @After fun finish() {
        activity?.let { instrumentation.runOnMainSync { it.finish() } }
        instrumentation.waitForIdleSync()
    }

    @Test fun everyStepOfASensitivityCanBeChosen() {
        show(50f..200f, steps = 149)
        for (percent in 50..200) {
            moveTo(percent.toFloat())
            assertEquals(percent, saved)
        }
    }

    @Test fun aSliderWithoutStepsSavesWhatItShows() {
        show(0f..100f, steps = 0)
        moveTo(57.8f)
        compose.onNodeWithText("58%").assertIsDisplayed()
        assertEquals(58, saved)
    }
}
