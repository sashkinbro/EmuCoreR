package com.sbro.emucorer.ui.common

import android.view.KeyEvent
import androidx.compose.foundation.ScrollState
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.BasicTextField
import androidx.compose.foundation.verticalScroll
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.focus.onFocusChanged
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.input.InputMode
import androidx.compose.ui.input.InputModeManager
import androidx.compose.ui.platform.LocalInputModeManager
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.test.click
import androidx.compose.ui.test.junit4.v2.createComposeRule
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.performTouchInput
import androidx.compose.ui.unit.dp
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith

/** How a gamepad gets around the screens of the app. */
@RunWith(AndroidJUnit4::class)
class GamepadNavigationInstrumentedTest {
    @get:Rule val compose = createComposeRule()

    private val target = FocusRequester()
    private val elsewhere = FocusRequester()
    private lateinit var inputMode: InputModeManager
    private var focused = ""

    private fun show(content: @Composable () -> Unit) = compose.setContent {
        inputMode = LocalInputModeManager.current
        ProvideGamepadUiNavigation()
        content()
    }

    private fun Modifier.item(name: String) = onFocusChanged { if (it.isFocused) focused = name }.clickable {}.size(60.dp)

    private fun press(key: Int) = compose.runOnIdle { val _ = GamepadUiInputRouter.handleKeyEvent(KeyEvent(KeyEvent.ACTION_DOWN, key)) }

    private fun focus(on: FocusRequester = target) = compose.runOnIdle {
        inputMode.requestInputMode(InputMode.Keyboard)
        val _ = on.requestFocus()
    }

    private fun assertFocused(name: String) = compose.runOnIdle { assertEquals(name, focused) }

    /** A gamepad can't type, so its stick goes over a text field and never gets lost in it. */
    @Test
    fun aTextFieldIsSteppedOver() {
        show {
            Column {
                Box(Modifier.focusRequester(target).item("above"))
                BasicTextField("text", {}, Modifier.onFocusChanged { if (it.isFocused) focused = "field" })
                Box(Modifier.item("below"))
            }
        }
        focus()
        assertFocused("above")
        press(KeyEvent.KEYCODE_DPAD_DOWN)
        assertFocused("below")
        press(KeyEvent.KEYCODE_DPAD_UP)
        assertFocused("above")
    }

    /** After a touch the first press shows where the gamepad is; it doesn't move on from there yet. */
    @Test
    fun theFirstPressAfterATouchStartsAtTheCurrentItem() {
        var panelOpen by mutableStateOf(false)
        show {
            Column {
                for (name in listOf("page 1", "page 2")) Box(Modifier.item(name))
                if (panelOpen) {
                    ProvideGamepadFirstFocus(target)
                    Box(Modifier.item("item 1"))
                    Box(Modifier.focusRequester(target).item("current item"))
                    Box(Modifier.item("item 3"))
                }
            }
        }
        compose.runOnIdle { panelOpen = true }
        InstrumentationRegistry.getInstrumentation().setInTouchMode(true)
        compose.waitUntil { compose.runOnIdle { inputMode.inputMode } == InputMode.Touch }
        press(KeyEvent.KEYCODE_DPAD_DOWN)
        assertFocused("current item")
        press(KeyEvent.KEYCODE_DPAD_DOWN)
        assertFocused("item 3")
    }

    /** Left and right belong to the slider while it has the focus, even with something beside it. */
    @Test
    fun aFocusedSliderIsChanged() {
        var value by mutableFloatStateOf(50f)
        val saved = ArrayList<Float>()
        show {
            Row {
                SyncedSlider(
                    value = value, onValueChange = { value = it }, onValueChangeFinished = { saved += value },
                    valueRange = 0f..100f, steps = 9, modifier = Modifier.focusRequester(target).size(200.dp, 48.dp)
                )
                Box(Modifier.focusRequester(elsewhere).item("beside"))
            }
        }
        focus()
        press(KeyEvent.KEYCODE_DPAD_RIGHT)
        press(KeyEvent.KEYCODE_DPAD_RIGHT)
        press(KeyEvent.KEYCODE_DPAD_LEFT)
        compose.runOnIdle { assertEquals(listOf(60f, 70f, 60f), saved) }
        assertFocused("")
        repeat(9) { press(KeyEvent.KEYCODE_DPAD_RIGHT) }
        compose.runOnIdle { assertEquals(100f, value, 0f); saved.clear() }
        focus(elsewhere)
        press(KeyEvent.KEYCODE_DPAD_RIGHT)
        compose.runOnIdle { assertEquals("left alone without the focus", emptyList<Float>(), saved) }
    }

    /** What lies past the last button of a page is still reached. */
    @Test
    fun aPageScrollsWhereThereIsNothingToStopAt() {
        lateinit var scroll: ScrollState
        show {
            scroll = rememberScrollState()
            Column(Modifier.fillMaxSize().verticalScroll(scroll)) {
                Box(Modifier.focusRequester(target).item("only"))
                Box(Modifier.fillMaxWidth().height(5000.dp))
            }
        }
        focus()
        press(KeyEvent.KEYCODE_DPAD_DOWN)
        compose.runOnIdle { assertTrue("${scroll.value}", scroll.value > 0) }
        repeat(3) { press(KeyEvent.KEYCODE_DPAD_UP) }
        compose.runOnIdle { assertEquals(0, scroll.value) }
    }

    /** The dimmed area around a menu shows nothing, so the gamepad never stops there; a tap still closes the menu. */
    @Test
    fun theDimmedAreaIsNoPlaceToStop() {
        var closed = 0
        var stops = 0
        show {
            Box(Modifier.size(300.dp)) {
                Box(Modifier.testTag("around").matchParentSize().onFocusChanged { if (it.isFocused) stops++ }.clickableBackdrop { closed++ })
                Column(Modifier.padding(80.dp)) {
                    Box(Modifier.focusRequester(target).item("item 1"))
                    Box(Modifier.item("item 2"))
                }
            }
        }
        // Nothing has the focus yet, so it goes to the first thing that takes it.
        compose.runOnIdle { val _ = inputMode.requestInputMode(InputMode.Keyboard) }
        press(KeyEvent.KEYCODE_DPAD_DOWN)
        compose.runOnIdle { assertEquals(0, stops) }
        focus()
        for (key in listOf(KeyEvent.KEYCODE_DPAD_LEFT, KeyEvent.KEYCODE_DPAD_RIGHT, KeyEvent.KEYCODE_DPAD_UP)) {
            press(key)
            assertFocused("item 1")
        }
        press(KeyEvent.KEYCODE_DPAD_DOWN)
        assertFocused("item 2")
        compose.onNodeWithTag("around").performTouchInput { click(Offset(width - 5f, height - 5f)) }
        compose.runOnIdle {
            assertEquals(1, closed)
            assertEquals(0, stops)
        }
    }
}
