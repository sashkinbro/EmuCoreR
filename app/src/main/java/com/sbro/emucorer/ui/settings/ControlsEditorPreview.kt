// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.size
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.unit.DpOffset
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.dp
import com.sbro.emucorer.data.CustomTouchControl
import com.sbro.emucorer.ui.common.CustomControlVisual
import com.sbro.emucorer.ui.common.OverlayCanvasButtonSpec
import com.sbro.emucorer.ui.common.OverlayDpadClusterArrowScale
import com.sbro.emucorer.ui.common.VectorOverlayButton
import com.sbro.emucorer.ui.common.actionDrawableRes
import com.sbro.emucorer.ui.common.composeShape
import com.sbro.emucorer.ui.theme.neon.neonShape
import kotlin.math.roundToInt

internal val EditorGridStep = 24.dp

/** The controls over the game picture: dragged and selected here, drawn as the game draws them. */
@Composable
internal fun ControlsEditorPreview(
    model: ControlsEditorModel,
    insets: OverlaySafeInsets,
    modifier: Modifier = Modifier
) {
    val density = LocalDensity.current
    // Sub-cell drag remainder per control, kept between drag events so snapping
    // never swallows slow movements. The drag gesture reports selection on every
    // event, so the remainder is only cleared when a gesture actually ends.
    val snapResiduals = remember { mutableMapOf<String, Pair<Float, Float>>() }
    BoxWithConstraints(modifier = modifier.fillMaxSize()) {
        if (model.showGrid) LayoutGrid()

        fun newCanvas() = ControlsEditorCanvas(model, density, maxWidth, maxHeight, insets, snapResiduals)
        val canvas = newCanvas()
        val selectedId = model.selectedId
        val controlLayouts = model.controlLayouts

        // A group is scaled from the button of a panel, possibly twice before the next composition,
        // and that needs the places its members have at that moment.
        LaunchedEffect(selectedId, density, maxWidth, maxHeight, insets) {
            model.groupScaleAction = when (selectedId) {
                ControlGroupDpad -> { factor -> newCanvas().run { scaleGroup(dpadGroup, factor) } }
                ControlGroupActions -> { factor -> newCanvas().run { scaleGroup(actionGroup, factor) } }
                else -> null
            }
        }
        LaunchedEffect(selectedId, canvas.layout, controlLayouts, model.customControls) {
            model.selectedGeometry = selectedId?.let(canvas::geometryOf)
        }

        ButtonGroup(model, canvas, ControlGroupDpad, canvas.dpadGroup)
        ButtonGroup(model, canvas, ControlGroupActions, canvas.actionGroup)

        canvas.visibleButtons.forEach { spec ->
            PreviewCanvasButton(
                spec = spec,
                visualStyle = model.state.touchControlVisualStyle,
                pressEffect = model.state.touchControlPressEffect,
                selected = selectedId == spec.id,
                onSelectControl = model::select,
                onMoveControlBy = { _, delta -> canvas.moveButton(spec, delta) },
                onCommitControlPosition = canvas::commit,
                baseZIndex = when (spec.id) {
                    "select", "left_input_toggle", "pressure", "start", "l3", "r3" -> 3f
                    else -> 1f
                }
            )
        }

        ExtraDpad(model, canvas)

        // The stick-toggle D-pad represents the switched stick. It is edited as that
        // stick, so a single position is stored no matter which face is active.
        val toggleDpad = canvas.layout.toggleDpad?.takeIf { it.visible }
        val replacedStickId = toggleDpad?.replacesStickId
        toggleDpad?.let { spec ->
            val targetStick = replacedStickId?.let(canvas.layout::stick)
            PreviewCanvasDpadCluster(
                spec = spec,
                visualStyle = model.state.touchControlVisualStyle,
                pressEffect = model.state.touchControlPressEffect,
                selected = selectedId == (replacedStickId ?: spec.id),
                onSelectControl = { id -> model.select(replacedStickId ?: id) },
                onMoveControlBy = { _, delta -> targetStick?.let { canvas.moveStick(it, delta) } },
                onCommitControlPosition = { id -> canvas.commit(replacedStickId ?: id) },
                baseZIndex = 2.5f,
                selectedZBoost = 10f
            )
        }

        // Hidden controls stay on the canvas (dimmed) so they can be re-enabled; while
        // hidden they sit below active controls so they never steal their touches.
        listOfNotNull(canvas.layout.leftStick, canvas.layout.rightStick).forEach { spec ->
            if (spec.id != replacedStickId) {
                PreviewCanvasStick(
                    spec = spec,
                    visualStyle = model.state.touchControlVisualStyle,
                    pressEffect = model.state.touchControlPressEffect,
                    selected = selectedId == spec.id,
                    surfaceOnly = canvas.stickSurfaceMode(spec.id),
                    panelWidth = canvas.stickPanelWidth(spec),
                    panelX = canvas.stickPanelX(spec),
                    baseZIndex = if (spec.visible) 2f else 0.5f,
                    onSelectControl = model::select,
                    onMoveControlBy = { _, delta -> canvas.moveStick(spec, delta) },
                    onCommitControlPosition = canvas::commit
                )
            }
        }

        model.customControls.controls.forEach { control -> CustomButton(model, canvas, control) }
    }
}

@Composable
private fun LayoutGrid() {
    Box(
        modifier = Modifier
            .fillMaxSize()
            .drawBehind {
                val stepPx = EditorGridStep.toPx()
                if (stepPx <= 0f) return@drawBehind
                val color = Color.White.copy(alpha = 0.14f)
                var x = stepPx
                while (x < size.width) {
                    drawLine(color, start = Offset(x, 0f), end = Offset(x, size.height), strokeWidth = 1f)
                    x += stepPx
                }
                var y = stepPx
                while (y < size.height) {
                    drawLine(color, start = Offset(0f, y), end = Offset(size.width, y), strokeWidth = 1f)
                    y += stepPx
                }
            }
    )
}

@Composable
private fun ButtonGroup(
    model: ControlsEditorModel,
    canvas: ControlsEditorCanvas,
    id: String,
    specs: List<OverlayCanvasButtonSpec>
) {
    val bounds = canvas.groupBounds(specs) ?: return
    PreviewCanvasButtonGroup(
        id = id,
        bounds = bounds,
        selected = model.selectedId == id,
        onSelectControl = model::select,
        onMoveGroupBy = { delta -> canvas.moveGroup(specs, delta) },
        onCommitGroupPosition = { canvas.commitGroup(specs) }
    )
}

@Composable
private fun ExtraDpad(model: ControlsEditorModel, canvas: ControlsEditorCanvas) {
    val spec = canvas.layout.dpadCluster ?: return
    PreviewCanvasDpadCluster(
        spec = spec,
        visualStyle = model.state.touchControlVisualStyle,
        pressEffect = model.state.touchControlPressEffect,
        selected = model.selectedId == spec.id,
        onSelectControl = model::select,
        onMoveControlBy = { _, delta -> canvas.moveDpadCluster(spec, delta) },
        onCommitControlPosition = canvas::commit,
        showDirections = !canvas.showIndependentDpad,
        baseZIndex = if (canvas.showIndependentDpad) 0.5f else 1.5f,
        selectedZBoost = if (canvas.showIndependentDpad) 0.5f else 10f
    )
    if (!canvas.showIndependentDpad) return
    // Individual D-pad arrows stay draggable even outside the base square: the
    // block surface expands around them so nothing becomes unreachable.
    dpadClusterArrowSlots(spec.size).forEach { slot ->
        val arrowSpec = canvas.layout.button(slot.controlId) ?: return@forEach
        val offset = spec.directionOffsets[slot.direction] ?: DpOffset.Zero
        PreviewCanvasButton(
            spec = arrowSpec.copy(
                width = spec.size * OverlayDpadClusterArrowScale,
                height = spec.size * OverlayDpadClusterArrowScale,
                shape = neonShape(8.dp),
                baseX = spec.x + slot.default.first,
                baseY = spec.y + slot.default.second,
                x = spec.x + slot.default.first + offset.x,
                y = spec.y + slot.default.second + offset.y,
                opacity = spec.opacity,
                visible = true
            ),
            visualStyle = model.state.touchControlVisualStyle,
            pressEffect = model.state.touchControlPressEffect,
            selected = model.selectedId == slot.controlId,
            onSelectControl = model::select,
            onMoveControlBy = { _, delta -> canvas.moveDpadClusterArrow(spec, slot, delta) },
            onCommitControlPosition = canvas::commit,
            baseZIndex = 5f
        )
    }
}

@Composable
private fun CustomButton(model: ControlsEditorModel, canvas: ControlsEditorCanvas, control: CustomTouchControl) {
    val selectionId = customControlSelectionId(control.id)
    val selected = model.selectedId == selectionId
    val travel = canvas.travel(control.widthDp.dp, control.heightDp.dp)
    DraggableControl(
        id = selectionId,
        selected = selected,
        onSelectControl = model::select,
        onMoveControlBy = { _, delta -> canvas.moveCustomControl(control.id, travel, delta) },
        onCommitControlPosition = { canvas.commitCustomControl(control.id) },
        baseZIndex = 4f,
        modifier = Modifier.offset {
            IntOffset(travel.leftOf(control.positionX).roundToInt(), travel.topOf(control.positionY).roundToInt())
        }
    ) {
        val vectorDrawable = control.takeIf { it.usesVectorStyle }?.let { actionDrawableRes(it.actionId) }
        if (vectorDrawable != null) {
            VectorOverlayButton(
                drawableRes = vectorDrawable,
                width = control.widthDp.dp,
                height = control.heightDp.dp,
                shape = control.composeShape(),
                alpha = if (control.enabled) control.opacity / 100f else 0.38f,
                selected = selected,
                visualStyle = model.state.touchControlVisualStyle,
                pressEffect = model.state.touchControlPressEffect,
                modifier = Modifier.testTag("controls_editor_custom_${control.id}")
            )
        } else {
            CustomControlVisual(
                control = control,
                pressed = selected,
                selected = selected,
                modifier = Modifier
                    .size(control.widthDp.dp, control.heightDp.dp)
                    .graphicsLayer(alpha = if (control.enabled) 1f else 0.38f)
                    .testTag("controls_editor_custom_${control.id}")
            )
        }
    }
}
