package com.sbro.emucorer.ui.settings

import androidx.compose.runtime.mutableStateOf
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.CustomTouchControl
import com.sbro.emucorer.data.CustomTouchControlLibrary
import com.sbro.emucorer.data.OverlayControlLayout
import com.sbro.emucorer.data.TouchLayoutDocument
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class ControlsEditorModelTest {
    private val calls = mutableListOf<String>()
    private var savedLibrary: CustomTouchControlLibrary? = null
    private val jump = CustomTouchControl(id = "jump", name = "Jump", actionId = "cross", secondaryActionId = "l1")
    private val fire = CustomTouchControl(id = "fire", name = "Fire", actionId = "square")

    private fun model(vararg custom: CustomTouchControl) = ControlsEditorModel(
        state = mutableStateOf(ControlsEditorState(customControls = CustomTouchControlLibrary(controls = custom.toList()))),
        host = mutableStateOf(
            ControlsEditorHost(
                onUpdateControlOffset = { id, offset -> calls += "offset $id ${offset.first} ${offset.second}" },
                onUpdateControlOffsets = { calls += "offsets ${it.keys.sorted()}" },
                onUpdateControlScale = { id, scale -> calls += "scale $id $scale" },
                onUpdateControlWidthScale = { id, scale -> calls += "width $id $scale" },
                onUpdateControlOpacity = { id, opacity -> calls += "opacity $id $opacity" },
                onUpdateControlCombo = { id, action -> calls += "combo $id $action" },
                onSetControlVisible = { id, visible -> calls += "visible $id $visible" },
                onSetStickSurfaceMode = { id, enabled -> calls += "surface $id $enabled" },
                onResetLayout = { calls += "reset" },
                onCustomControlsChange = { savedLibrary = it },
                onRestoreLayout = { _, _ -> calls += "restore" }
            )
        ),
        selectedId = mutableStateOf(null),
        showGrid = mutableStateOf(false),
        snapToGrid = mutableStateOf(false)
    )

    @Test
    fun `a drag reaches the host only when it ends`() {
        val model = model()
        model.moveControl("cross", 5f to 6f)
        model.moveControl("cross", 7f to 8f)
        assertTrue(calls.isEmpty())
        model.commitPosition("cross")
        assertEquals(listOf("offset cross 7.0 8.0"), calls)
    }

    @Test
    fun `values are kept inside their limits`() {
        val model = model()
        model.setScale("cross", 100_000)
        model.setOpacity("cross", -5)
        model.setWidthScale("left_stick", 1)
        val layouts = model.controlLayouts
        assertEquals(AppPreferences.OVERLAY_CONTROL_SCALE_MAX, layouts.getValue("cross").scale)
        assertEquals(AppPreferences.OVERLAY_CONTROL_OPACITY_MIN, layouts.getValue("cross").opacity)
        assertEquals(StickPanelWidthMin, layouts.getValue("left_stick").widthScale)
    }

    @Test
    fun `showing the d-pad face hides its stick`() {
        val model = model()
        val stick = if (AppPreferences.DEFAULT_STICK_TOGGLE_TARGET == AppPreferences.STICK_TOGGLE_LEFT) {
            "left_stick"
        } else {
            "right_stick"
        }
        model.select("dpad_toggle")
        model.toggleSelectedVisibility()
        assertEquals(listOf("visible dpad_toggle true", "visible $stick false"), calls)
        assertTrue(model.controlLayouts.getValue("dpad_toggle").visible)
        assertFalse(model.controlLayouts.getValue(stick).visible)
    }

    @Test
    fun `resetting a group resets every member`() {
        val model = model()
        val before = model.controlLayouts
        ActionControlIds.forEach { model.setScale(it, 150) }
        model.select(ControlGroupActions)
        model.resetSelected()
        ActionControlIds.forEach { assertEquals(before[it], model.controlLayouts[it]) }
    }

    @Test
    fun `a copy lies right after its source and becomes selected`() {
        val model = model(jump, fire)
        model.select(customControlSelectionId("jump"))
        model.duplicateSelected("Jump copy")
        val saved = savedLibrary!!.controls
        assertEquals(listOf("Jump", "Jump copy", "Fire"), saved.map { it.name })
        assertEquals("l1", saved[1].secondaryActionId)
        assertEquals(customControlSelectionId(saved[1].id), model.selectedId)
    }

    @Test
    fun `a standard button is copied only when it is on the canvas`() {
        val model = model()
        model.select("triangle")
        assertFalse(model.canDuplicateSelected)
        model.selectedGeometry = EditorControlGeometry(0.4f, 0.4f, 60, 50)
        assertTrue(model.canDuplicateSelected)
        model.duplicateSelected("Copy")
        val copy = savedLibrary!!.controls.single()
        assertEquals("triangle", copy.actionId)
        assertEquals(60 to 50, copy.widthDp to copy.heightDp)
        assertTrue(copy.positionX > 0.4f && copy.usesVectorStyle)

        model.select("left_stick")
        assertFalse(model.canDuplicateSelected)
    }

    @Test
    fun `no more buttons than the library holds`() {
        val full = Array(CustomTouchControlLibrary.MAX_CONTROLS) { fire.copy(id = "fire$it") }
        val model = model(*full)
        assertFalse(model.canAddControl)
        model.createCustomControl("One more", "cross", null)
        assertNull(savedLibrary)
    }

    @Test
    fun `a button cannot be combined with itself`() {
        val model = model(jump)
        model.setSecondaryAction("cross", "cross")
        assertNull(model.secondaryActionOf("cross"))
        model.setCustomCombo(jump, "circle", "circle")
        assertNull(model.customControl("jump")?.secondaryActionId)
    }

    @Test
    fun `selecting another control closes the panel of the previous one`() {
        val model = model()
        model.select(ControlGroupActions)
        model.showAdjustPanel = true
        val factors = mutableListOf<Float>()
        model.groupScaleAction = { factors += it }
        model.scaleGroupTo(110)
        model.select(ControlGroupActions)
        assertTrue(model.showAdjustPanel)
        assertEquals(110, model.groupScalePercent)
        assertEquals(listOf(1.1f), factors)

        model.select("cross")
        assertFalse(model.showAdjustPanel)
        assertEquals(100, model.groupScalePercent)
        assertNull(model.groupScaleAction)
    }

    @Test
    fun `a restored layout drops the selection of a button it does not have`() {
        val model = model(jump)
        model.select(customControlSelectionId("jump"))
        val layouts = mapOf("cross" to OverlayControlLayout(scale = 140))
        model.apply(TouchLayoutDocument(name = "", controlLayouts = layouts, customControls = CustomTouchControlLibrary.Empty))
        assertNull(model.selectedId)
        assertEquals(layouts, model.controlLayouts)
        assertTrue(model.history.canUndo)
        model.undo()
        assertEquals(listOf("jump"), model.customControls.controls.map { it.id })
        assertEquals(listOf("restore", "restore"), calls)
    }

    @Test
    fun `moving a control does not touch what the tools show`() {
        val model = model()
        model.select("cross")
        val shown = model.selectedLayout
        model.moveControl("cross", 30f to 40f)
        assertEquals(shown, model.selectedLayout)
    }
}
