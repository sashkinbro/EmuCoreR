package com.sbro.emucorer.ui.settings

import androidx.compose.runtime.mutableStateOf
import androidx.compose.ui.unit.Density
import androidx.compose.ui.unit.dp
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.CustomTouchControl
import com.sbro.emucorer.data.CustomTouchControlLibrary
import com.sbro.emucorer.data.OverlayControlLayout
import kotlin.math.abs
import kotlin.math.roundToInt
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class ControlsEditorCanvasTest {
    private fun model(
        layouts: Map<String, OverlayControlLayout> = AppPreferences.defaultOverlayControlLayouts(),
        custom: List<CustomTouchControl> = emptyList(),
        snap: Boolean = false
    ) = ControlsEditorModel(
        state = mutableStateOf(
            ControlsEditorState(
                controlLayouts = layouts,
                customControls = CustomTouchControlLibrary(controls = custom)
            )
        ),
        host = mutableStateOf(
            ControlsEditorHost({ _, _ -> }, {}, { _, _ -> }, { _, _ -> }, { _, _ -> }, { _, _ -> }, { _, _ -> }, { _, _ -> }, {}, {}, null)
        ),
        selectedId = mutableStateOf(null),
        showGrid = mutableStateOf(false),
        snapToGrid = mutableStateOf(snap)
    )

    private fun canvas(model: ControlsEditorModel) = ControlsEditorCanvas(
        model, Density(1f), 1280.dp, 720.dp, OverlaySafeInsets(0.dp, 0.dp, 0.dp, 0.dp), mutableMapOf()
    )

    private fun assertOnGrid(position: Float) {
        val cells = position / EditorGridStep.value
        assertTrue("$position is not on the grid", abs(cells - cells.roundToInt()) < 0.01f)
    }

    @Test
    fun `moves between two compositions add up`() {
        val model = model(custom = listOf(CustomTouchControl(id = "a", positionX = 0.5f, positionY = 0.5f)))
        val canvas = canvas(model)
        val spec = canvas.layout.button("l1")!!
        val before = model.offsetOf("l1")
        repeat(3) { canvas.moveButton(spec, 10f to 5f) }
        assertEquals(before.first + 30f, model.offsetOf("l1").first, 0.01f)
        assertEquals(before.second + 15f, model.offsetOf("l1").second, 0.01f)

        val travel = canvas.travel(48.dp, 48.dp)
        repeat(3) { canvas.moveCustomControl("a", travel, 10f to 0f) }
        assertEquals(0.5f + 30f / travel.x, model.customControl("a")!!.positionX, 0.0001f)
    }

    @Test
    fun `a control stops at the edge of the screen`() {
        val model = model()
        val canvas = canvas(model)
        canvas.moveButton(canvas.layout.button("l1")!!, -5000f to -5000f)
        val spec = canvas(model).layout.button("l1")!!
        assertEquals(0f, spec.x.value, 0.01f)
        assertEquals(0f, spec.y.value, 0.01f)
    }

    @Test
    fun `slow moves reach the grid`() {
        val model = model(snap = true)
        val canvas = canvas(model)
        val spec = canvas.layout.button("l1")!!
        repeat(30) { canvas.moveButton(spec, 3f to -2f) }
        val moved = canvas(model).layout.button("l1")!!
        assertOnGrid(moved.x.value)
        assertOnGrid(moved.y.value)
        assertEquals(spec.x.value + 90f, moved.x.value, EditorGridStep.value)
        assertEquals(spec.y.value - 60f, moved.y.value, EditorGridStep.value)
    }

    @Test
    fun `an arrow of the extra d-pad lands on the grid from any place`() {
        val defaults = AppPreferences.defaultOverlayControlLayouts()
        val arrow = (defaults["dpad_up"] ?: OverlayControlLayout()).copy(offset = 13f to 7f)
        val extra = (defaults["dpad_cluster"] ?: OverlayControlLayout()).copy(visible = true)
        val model = model(layouts = defaults + mapOf("dpad_up" to arrow, "dpad_cluster" to extra), snap = true)
        val canvas = canvas(model)
        val cluster = canvas.layout.dpadCluster!!
        val slot = dpadClusterArrowSlots(cluster.size).first { it.controlId == "dpad_up" }
        canvas.moveDpadClusterArrow(cluster, slot, 40f to -30f)
        val offset = model.offsetOf("dpad_up")
        assertOnGrid((cluster.x + slot.default.first).value + offset.first)
        assertOnGrid((cluster.y + slot.default.second).value + offset.second)
    }

    @Test
    fun `a group keeps its shape against the edge`() {
        val model = model()
        val canvas = canvas(model)
        fun shape(specs: ControlsEditorCanvas) =
            specs.actionGroup.map { (it.x - specs.actionGroup[0].x).value to (it.y - specs.actionGroup[0].y).value }
        val before = shape(canvas)
        repeat(2) { canvas.moveGroup(canvas.actionGroup, 700f to 700f) }
        val after = canvas(model)
        shape(after).zip(before).forEach { (a, b) ->
            assertEquals(b.first, a.first, 0.01f)
            assertEquals(b.second, a.second, 0.01f)
        }
        assertEquals(1280f, after.actionGroup.maxOf { (it.x + it.width).value }, 0.01f)
        assertEquals(720f, after.actionGroup.maxOf { (it.y + it.height).value }, 0.01f)
    }
}
