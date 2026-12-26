// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.ui.unit.Density
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.DpOffset
import androidx.compose.ui.unit.dp
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.CustomTouchControl
import com.sbro.emucorer.data.OverlayControlLayout
import com.sbro.emucorer.ui.common.OverlayCanvasButtonSpec
import com.sbro.emucorer.ui.common.OverlayCanvasDpadClusterSpec
import com.sbro.emucorer.ui.common.OverlayCanvasLayout
import com.sbro.emucorer.ui.common.OverlayCanvasStickSpec
import com.sbro.emucorer.ui.common.OverlayDpadClusterArrowScale
import com.sbro.emucorer.ui.common.OverlayDpadDirection
import com.sbro.emucorer.ui.common.OverlayGroupScaleMember
import com.sbro.emucorer.ui.common.buildOverlayCanvasLayout
import com.sbro.emucorer.ui.common.overlayDpadArrowDefault
import com.sbro.emucorer.ui.common.scaleOverlayControlGroup
import com.sbro.emucorer.ui.common.snapOverlayDragDelta
import kotlin.math.roundToInt

internal data class PreviewGroupBounds(
    val x: Dp,
    val y: Dp,
    val width: Dp,
    val height: Dp
)

// Mirrors VectorDpadCluster's internal arrow layout so the editor can place the
// per-direction drag handles exactly where the runtime draws them.
internal data class DpadClusterArrowSlot(
    val controlId: String,
    val direction: OverlayDpadDirection,
    val default: Pair<Dp, Dp>
)

internal fun dpadClusterArrowSlots(clusterSize: Dp): List<DpadClusterArrowSlot> =
    OverlayDpadDirection.entries.map { direction ->
        val controlId = when (direction) {
            OverlayDpadDirection.Up -> "dpad_up"
            OverlayDpadDirection.Down -> "dpad_down"
            OverlayDpadDirection.Left -> "dpad_left"
            OverlayDpadDirection.Right -> "dpad_right"
        }
        val arrowDefault = overlayDpadArrowDefault(direction, clusterSize)
        DpadClusterArrowSlot(controlId, direction, arrowDefault.x to arrowDefault.y)
    }

// The extra D-pad spec already carries the current offset in x/y, so drag clamping must
// start from the un-offset base; otherwise the offset is counted twice and the reachable
// travel is roughly halved.
internal fun dpadClusterDragBase(spec: OverlayCanvasDpadClusterSpec): Pair<Dp, Dp> =
    (spec.baseX + spec.surface.offset.x) to (spec.baseY + spec.surface.offset.y)

internal data class NormalizedPositionRange(
    val min: Float,
    val max: Float
)

// Custom controls store normalized positions relative to the safe area. Extending the
// range beyond [0, 1] lets the editor park a control over the camera cutout while every
// existing value keeps rendering in exactly the same place.
internal fun normalizedPositionRange(
    safeStartPx: Float,
    safeEndPx: Float,
    travelPx: Float
): NormalizedPositionRange {
    val travel = travelPx.coerceAtLeast(1f)
    return NormalizedPositionRange(
        min = -safeStartPx / travel,
        max = 1f + safeEndPx / travel
    )
}

/** How far a control of some size can travel inside the safe area, and how far past it the screen lets it go. */
internal class ControlTravel(
    private val originX: Float,
    private val originY: Float,
    val x: Float,
    val y: Float,
    private val rangeX: NormalizedPositionRange,
    private val rangeY: NormalizedPositionRange
) {
    fun leftOf(positionX: Float): Float = originX + x * positionX
    fun topOf(positionY: Float): Float = originY + y * positionY
    fun positionXOf(left: Float): Float = clampX((left - originX) / x)
    fun positionYOf(top: Float): Float = clampY((top - originY) / y)
    fun clampX(positionX: Float): Float = positionX.coerceIn(rangeX.min, rangeX.max)
    fun clampY(positionY: Float): Float = positionY.coerceIn(rangeY.min, rangeY.max)
}

/**
 * The controls as they lie on the canvas, and the arithmetic of moving them. Made anew for every composition
 * of the preview. Several moves can come between two of them, so a move counts from the offset the model has
 * now and takes from here only what a move doesn't change: the slot of the control and its size.
 */
internal class ControlsEditorCanvas(
    private val model: ControlsEditorModel,
    private val density: Density,
    private val width: Dp,
    private val height: Dp,
    private val insets: OverlaySafeInsets,
    private val snapResiduals: MutableMap<String, Pair<Float, Float>>
) {
    private val state = model.state
    private val controlLayouts = model.controlLayouts
    private val snapToGrid = model.snapToGrid
    private val widthPx = width.px
    private val heightPx = height.px

    val layout: OverlayCanvasLayout = buildOverlayCanvasLayout(
        canvasWidth = width,
        canvasHeight = height,
        density = density,
        scaleFactor = state.overlayScale / 100f,
        stickScaleFactor = state.stickScale / 100f,
        dpadOffset = state.dpadOffset,
        lstickOffset = state.lstickOffset,
        rstickOffset = state.rstickOffset,
        actionOffset = state.actionOffset,
        lbtnOffset = state.lbtnOffset,
        rbtnOffset = state.rbtnOffset,
        centerOffset = state.centerOffset,
        controlLayouts = controlLayouts,
        safeLeftInset = insets.left,
        safeRightInset = insets.right,
        safeTopInset = insets.top,
        safeBottomInset = insets.bottom,
        previewMode = true,
        stickToggleTarget = state.stickToggleTarget
    )

    val showIndependentDpad = layout.dpadCluster?.visible == true

    val visibleButtons: List<OverlayCanvasButtonSpec> = run {
        val arrowsReplaced =
            layout.leftStick?.visible == true || showIndependentDpad || layout.toggleDpad?.visible == true
        if (arrowsReplaced) layout.allButtons.filter { it.id !in DpadControlIds } else layout.allButtons
    }
    val actionGroup = visibleButtons.filter { it.id in ActionControlIds }
    val dpadGroup = visibleButtons.filter { it.id in DpadControlIds }

    private val Dp.px: Float get() = with(density) { toPx() }

    /** Moves the control whose slot, before its own offset, is at [baseX], [baseY]. */
    private fun move(
        controlId: String,
        baseX: Dp,
        baseY: Dp,
        width: Dp,
        height: Dp,
        delta: Pair<Float, Float>,
        applySnap: Boolean = true
    ) {
        val baseXPx = baseX.px
        val baseYPx = baseY.px
        val offset = model.offsetOf(controlId)
        val currentX = baseXPx + offset.first
        val currentY = baseYPx + offset.second
        val step = if (applySnap) snapDelta(controlId, currentX, currentY, delta) else delta
        // Dragging only stops at the physical screen edge: users may deliberately
        // park a control over the camera cutout or the system bar strip.
        val nextX = (currentX + step.first).coerceIn(0f, (widthPx - width.px).coerceAtLeast(0f))
        val nextY = (currentY + step.second).coerceIn(0f, (heightPx - height.px).coerceAtLeast(0f))
        model.moveControl(controlId, (nextX - baseXPx) to (nextY - baseYPx))
    }

    // Snapping rounds the absolute on-screen position to the grid, not the drag
    // delta, so a control always lands on a grid intersection no matter where it
    // started. The shared residual keeps slow drags accumulating instead of being
    // rounded away on every event.
    private fun snapDelta(controlId: String, currentX: Float, currentY: Float, delta: Pair<Float, Float>): Pair<Float, Float> =
        snapOverlayDragDelta(
            residuals = snapResiduals,
            controlId = controlId,
            currentX = currentX,
            currentY = currentY,
            delta = delta,
            stepPx = EditorGridStep.px,
            enabled = snapToGrid
        )

    fun moveButton(spec: OverlayCanvasButtonSpec, delta: Pair<Float, Float>, applySnap: Boolean = true) =
        move(spec.id, spec.baseX, spec.baseY, spec.width, spec.height, delta, applySnap)

    fun stickSurfaceMode(controlId: String): Boolean =
        (controlLayouts[controlId] ?: AppPreferences.defaultOverlayControlLayouts(state.stickScale)[controlId])
            ?.surfaceOnly == true

    fun stickPanelWidth(spec: OverlayCanvasStickSpec): Dp =
        if (stickSurfaceMode(spec.id)) spec.size * (spec.widthScale / 100f) else spec.size

    private fun stickPanelLeft(spec: OverlayCanvasStickSpec, x: Dp): Dp =
        if (stickSurfaceMode(spec.id)) x - ((stickPanelWidth(spec) - spec.size) / 2f) else x

    fun stickPanelX(spec: OverlayCanvasStickSpec): Dp = stickPanelLeft(spec, spec.x)

    fun moveStick(spec: OverlayCanvasStickSpec, delta: Pair<Float, Float>) =
        move(spec.id, stickPanelLeft(spec, spec.baseX), spec.baseY, stickPanelWidth(spec), spec.size, delta)

    fun moveDpadCluster(spec: OverlayCanvasDpadClusterSpec, delta: Pair<Float, Float>) {
        val (baseX, baseY) = dpadClusterDragBase(spec)
        move(spec.id, baseX, baseY, spec.surface.width, spec.surface.height, delta)
    }

    // D-pad arrows can be moved anywhere inside the safe canvas; the block surface
    // follows them, so offsets are stored relative to the arrow's default slot.
    fun moveDpadClusterArrow(spec: OverlayCanvasDpadClusterSpec, slot: DpadClusterArrowSlot, delta: Pair<Float, Float>) {
        val arrowSize = spec.size * OverlayDpadClusterArrowScale
        move(
            controlId = slot.controlId,
            baseX = spec.x + slot.default.first,
            baseY = spec.y + slot.default.second,
            width = arrowSize,
            height = arrowSize,
            delta = delta
        )
    }

    fun groupBounds(specs: List<OverlayCanvasButtonSpec>): PreviewGroupBounds? {
        if (specs.isEmpty()) return null
        val padding = 10.dp
        val left = (specs.minOf { it.x } - padding).coerceAtLeast(0.dp)
        val top = (specs.minOf { it.y } - padding).coerceAtLeast(0.dp)
        val right = (specs.maxOf { it.x + it.width } + padding).coerceAtMost(width)
        val bottom = (specs.maxOf { it.y + it.height } + padding).coerceAtMost(height)
        return PreviewGroupBounds(
            x = left,
            y = top,
            width = (right - left).coerceAtLeast(1.dp),
            height = (bottom - top).coerceAtLeast(1.dp)
        )
    }

    fun moveGroup(specs: List<OverlayCanvasButtonSpec>, delta: Pair<Float, Float>) {
        if (specs.isEmpty()) return
        // Snap the whole block by its top-left corner so the members never spread apart.
        fun leftOf(spec: OverlayCanvasButtonSpec) = spec.baseX.px + model.offsetOf(spec.id).first
        fun topOf(spec: OverlayCanvasButtonSpec) = spec.baseY.px + model.offsetOf(spec.id).second
        val left = specs.minOf(::leftOf)
        val top = specs.minOf(::topOf)
        val snapped = snapDelta(specs.first().id, left, top, delta)
        val clamped = snapped.first.coerceIn(-left, widthPx - specs.maxOf { leftOf(it) + it.width.px }) to
            snapped.second.coerceIn(-top, heightPx - specs.maxOf { topOf(it) + it.height.px })
        specs.forEach { moveButton(it, clamped, applySnap = false) }
    }

    fun commit(controlId: String) {
        snapResiduals.clear()
        model.commitPosition(controlId)
    }

    fun commitGroup(specs: List<OverlayCanvasButtonSpec>) {
        snapResiduals.clear()
        model.commitPositions(specs.map { it.id })
    }

    fun scaleGroup(specs: List<OverlayCanvasButtonSpec>, factor: Float) {
        val results = scaleOverlayControlGroup(
            members = specs.map { spec ->
                val control = controlLayouts[spec.id] ?: OverlayControlLayout()
                OverlayGroupScaleMember(
                    controlId = spec.id,
                    baseX = spec.baseX.px,
                    baseY = spec.baseY.px,
                    offsetX = control.offset.first,
                    offsetY = control.offset.second,
                    scale = control.scale,
                    width = spec.width.px,
                    height = spec.height.px
                )
            },
            factor = factor,
            minScale = AppPreferences.OVERLAY_CONTROL_SCALE_MIN,
            maxScale = AppPreferences.OVERLAY_CONTROL_SCALE_MAX,
            canvasWidth = widthPx,
            canvasHeight = heightPx
        )
        results.forEach { model.setScale(it.controlId, it.scale) }
        model.setOffsets(results.associate { it.controlId to it.offset })
    }

    // Custom buttons keep a position from 0 to 1 inside the safe area.

    fun travel(width: Dp, height: Dp): ControlTravel {
        val left = insets.left.px
        val right = insets.right.px
        val top = insets.top.px
        val bottom = insets.bottom.px
        val x = (widthPx - left - right - width.px).coerceAtLeast(1f)
        val y = (heightPx - top - bottom - height.px).coerceAtLeast(1f)
        return ControlTravel(
            originX = left,
            originY = top,
            x = x,
            y = y,
            rangeX = normalizedPositionRange(left, right, x),
            rangeY = normalizedPositionRange(top, bottom, y)
        )
    }

    fun moveCustomControl(id: String, travel: ControlTravel, delta: Pair<Float, Float>) {
        val control = model.customControl(id) ?: return
        val snapped = snapDelta(
            customControlSelectionId(control.id),
            travel.leftOf(control.positionX),
            travel.topOf(control.positionY),
            delta
        )
        model.moveCustomControl(
            control.id,
            travel.clampX(control.positionX + snapped.first / travel.x),
            travel.clampY(control.positionY + snapped.second / travel.y)
        )
    }

    fun commitCustomControl(id: String) {
        snapResiduals.clear()
        model.commitCustomControl(id)
    }

    /** Where a button is and how big, in the terms of a custom button; null for sticks and groups. */
    fun geometryOf(selection: String): EditorControlGeometry? {
        selection.toCustomControlIdOrNull()?.let { customId ->
            return model.customControl(customId)?.let {
                EditorControlGeometry(it.positionX, it.positionY, it.widthDp, it.heightDp)
            }
        }
        val spec = layout.button(selection) ?: return null
        val cluster = layout.dpadCluster?.takeIf { showIndependentDpad }
        val slot = cluster?.let { dpadClusterArrowSlots(it.size) }?.firstOrNull { it.controlId == selection }
        if (cluster == null || slot == null) return geometryOf(spec.x, spec.y, spec.width, spec.height)
        val offset = cluster.directionOffsets[slot.direction] ?: DpOffset.Zero
        val arrowSize = cluster.size * OverlayDpadClusterArrowScale
        return geometryOf(
            cluster.x + slot.default.first + offset.x,
            cluster.y + slot.default.second + offset.y,
            arrowSize,
            arrowSize
        )
    }

    private fun geometryOf(x: Dp, y: Dp, width: Dp, height: Dp): EditorControlGeometry {
        val travel = travel(width, height)
        return EditorControlGeometry(
            positionX = travel.positionXOf(x.px),
            positionY = travel.positionYOf(y.px),
            widthDp = width.value.roundToInt().coerceIn(CustomTouchControl.MIN_SIZE_DP, CustomTouchControl.MAX_SIZE_DP),
            heightDp = height.value.roundToInt().coerceIn(CustomTouchControl.MIN_SIZE_DP, CustomTouchControl.MAX_SIZE_DP)
        )
    }
}
