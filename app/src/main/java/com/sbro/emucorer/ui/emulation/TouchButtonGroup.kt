// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.graphics.Shape
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.dp
import com.sbro.emucorer.core.AndroidTouchHaptics.ButtonPhase
import com.sbro.emucorer.data.CustomTouchControl
import com.sbro.emucorer.data.TouchControlPressEffect
import com.sbro.emucorer.data.TouchControlVisualStyle
import com.sbro.emucorer.ui.common.CustomControlVisual
import com.sbro.emucorer.ui.common.VectorOverlayButton
import com.sbro.emucorer.ui.common.actionDrawableRes
import kotlin.math.roundToInt

internal data class TouchButtonSpec(
    val id: String,
    val drawableRes: Int? = null,
    val width: Dp,
    val height: Dp,
    val x: Dp,
    val y: Dp,
    val shape: androidx.compose.ui.graphics.Shape,
    val opacity: Float = 1f,
    val customControl: CustomTouchControl? = null,
    val haptics: Boolean = true,
    val onPressChange: ((Boolean) -> Unit)? = null,
    val onClick: (() -> Unit)? = null,
    val tapToHold: Boolean = false,
    val actionIds: List<String> = emptyList()
)

private data class TouchButtonLayoutKey(
    val id: String,
    val width: Dp,
    val height: Dp,
    val x: Dp,
    val y: Dp,
    val tapToHold: Boolean,
    val actionIds: List<String>
)

@Composable
internal fun TouchButtonGroup(
    specs: List<TouchButtonSpec>,
    inputWidth: Dp,
    inputHeight: Dp,
    touchscreenRightStick: Boolean,
    touchscreenRightStickSensitivity: Float,
    touchscreenLeftStick: Boolean = false,
    touchscreenLeftStickSensitivity: Float = 1f,
    invertRightStick: Boolean,
    invertRightStickHorizontal: Boolean,
    invertLeftStick: Boolean = false,
    invertLeftStickHorizontal: Boolean = false,
    onPadInput: (Int, Int, Boolean) -> Unit,
    visualStyle: TouchControlVisualStyle,
    pressEffect: TouchControlPressEffect,
    onTouchHaptic: (ButtonPhase) -> Unit,
    modifier: Modifier = Modifier
) {
    val density = LocalDensity.current
    val activeTargets = remember { mutableStateMapOf<Long, Set<String>>() }
    val downTargets = remember { mutableMapOf<Long, Set<String>>() }
    val latchedTargets = remember { mutableStateMapOf<String, Boolean>() }
    val specById = remember(specs) { specs.associateBy { it.id } }
    val currentSpecById by rememberUpdatedState(specById)
    val currentOnPadInput by rememberUpdatedState(onPadInput)
    val currentTouchscreenRightStickSensitivity by rememberUpdatedState(touchscreenRightStickSensitivity)
    val currentTouchscreenLeftStickSensitivity by rememberUpdatedState(touchscreenLeftStickSensitivity)
    val currentInvertRightStick by rememberUpdatedState(invertRightStick)
    val currentInvertRightStickHorizontal by rememberUpdatedState(invertRightStickHorizontal)
    val currentInvertLeftStick by rememberUpdatedState(invertLeftStick)
    val currentInvertLeftStickHorizontal by rememberUpdatedState(invertLeftStickHorizontal)
    // One independent pointer per gesture stick so both can be dragged at the same time.
    var leftGesturePointerId by remember { mutableStateOf<Long?>(null) }
    var rightGesturePointerId by remember { mutableStateOf<Long?>(null) }
    var leftGestureOrigin by remember { mutableStateOf(Offset.Zero) }
    var rightGestureOrigin by remember { mutableStateOf(Offset.Zero) }
    val gestureRadiusPx = with(density) { 96.dp.toPx() }
    val layoutKey = remember(specs) { specs.map { spec ->
        TouchButtonLayoutKey(
            id = spec.id,
            width = spec.width,
            height = spec.height,
            x = spec.x,
            y = spec.y,
            tapToHold = spec.tapToHold,
            actionIds = spec.actionIds
        )
    } }
    val rects = remember(layoutKey, density) {
        with(density) {
            specs.associate { spec ->
                spec.id to Rect(
                    left = spec.x.toPx(),
                    top = spec.y.toPx(),
                    right = spec.x.toPx() + spec.width.toPx(),
                    bottom = spec.y.toPx() + spec.height.toPx()
                )
            }
        }
    }
    val groupRect = remember(inputWidth, inputHeight, density) {
        with(density) {
            Rect(
                left = 0f,
                top = 0f,
                right = inputWidth.toPx(),
                bottom = inputHeight.toPx()
            )
        }
    }
    val groupWidth = inputWidth
    val groupHeight = inputHeight

    /** The buttons under a finger; [last] itself while it is still over the same ones, which is nearly every move. */
    fun hitTargets(x: Float, y: Float, last: Set<String> = emptySet()): Set<String> {
        val point = Offset(x, y)
        var same = true
        for (index in specs.indices) {
            val id = specs[index].id
            if (rects.getValue(id).contains(point) != (id in last)) {
                same = false
                break
            }
        }
        if (same) return last
        return specs.filter { rects.getValue(it.id).contains(point) }.mapTo(linkedSetOf()) { it.id }
    }

    // The coroutine that reads the touches outlives many compositions, so it needs the actions of the
    // current one. A button that is gone by now is released with what it did last.
    fun specOf(id: String): TouchButtonSpec? = currentSpecById[id] ?: specById[id]

    fun isTargetActive(targetId: String): Boolean = activeTargets.values.any { targetId in it }

    fun TouchButtonSpec.hasTapToHoldAction(): Boolean {
        return tapToHold && onPressChange != null
    }

    fun toggleLatchedTarget(spec: TouchButtonSpec) {
        val press = spec.onPressChange ?: return
        if (latchedTargets.remove(spec.id) == true) {
            press(false)
        } else {
            latchedTargets[spec.id] = true
            press(true)
        }
    }

    fun updatePointerTargets(pointerId: Long, newTargets: Set<String>, emitReleaseHaptic: Boolean = true) {
        val oldTargets = activeTargets[pointerId].orEmpty()
        if (oldTargets == newTargets) return

        val newlyPressed = (newTargets - oldTargets).filterNot(::isTargetActive)
        if (newTargets.isEmpty()) {
            activeTargets.remove(pointerId)
        } else {
            activeTargets[pointerId] = newTargets
        }
        val newlyReleased = (oldTargets - newTargets).filterNot(::isTargetActive)
        newlyReleased.forEach { targetId ->
            val spec = specOf(targetId)
            if (spec?.hasTapToHoldAction() != true) {
                spec?.onPressChange?.invoke(false)
            }
        }
        newlyPressed.forEach { targetId ->
            val spec = specOf(targetId)
            if (spec?.hasTapToHoldAction() != true) {
                spec?.onPressChange?.invoke(true)
            }
        }
        // A chord is one touch: emit at most one haptic per phase.
        if (newTargets.isEmpty() && emitReleaseHaptic && newlyReleased.any { specOf(it)?.haptics != false }) {
            onTouchHaptic(ButtonPhase.RELEASE)
        }
        if (newlyPressed.any { specOf(it)?.haptics != false }) {
            onTouchHaptic(ButtonPhase.PRESS)
        }
    }

    fun releaseTouchscreenStick(target: TouchscreenStickGestureTarget) {
        when (target) {
            TouchscreenStickGestureTarget.LEFT -> {
                updateLeftAnalogStick(
                    x = 0f,
                    y = 0f,
                    sensitivity = currentTouchscreenLeftStickSensitivity,
                    onPadInput = currentOnPadInput
                )
                leftGesturePointerId = null
            }
            TouchscreenStickGestureTarget.RIGHT -> {
                updateRightAnalogStick(
                    x = 0f,
                    y = 0f,
                    sensitivity = currentTouchscreenRightStickSensitivity,
                    onPadInput = currentOnPadInput
                )
                rightGesturePointerId = null
            }
            TouchscreenStickGestureTarget.NONE -> Unit
        }
    }

    fun releaseTouchscreenGestures() {
        releaseTouchscreenStick(TouchscreenStickGestureTarget.LEFT)
        releaseTouchscreenStick(TouchscreenStickGestureTarget.RIGHT)
    }

    DisposableEffect(layoutKey, touchscreenRightStick, touchscreenLeftStick) {
        onDispose {
            latchedTargets.keys.toList().forEach { targetId ->
                specById[targetId]?.onPressChange?.invoke(false)
            }
            activeTargets.values.flatten().toSet().forEach { targetId ->
                val spec = specById[targetId]
                if (spec?.hasTapToHoldAction() != true) {
                    spec?.onPressChange?.invoke(false)
                }
            }
            activeTargets.clear()
            downTargets.clear()
            latchedTargets.clear()
            releaseTouchscreenGestures()
        }
    }

    Box(
        modifier = modifier
            .offset {
                IntOffset(groupRect.left.roundToInt(), groupRect.top.roundToInt())
            }
            .size(groupWidth, groupHeight)
            .pointerInput(layoutKey, inputWidth, inputHeight, touchscreenRightStick, touchscreenLeftStick) {
                try {
                    awaitPointerEventScope {
                        while (true) {
                            val event = awaitPointerEvent()
                            event.changes.forEach { change ->
                                val pointerId = change.id.value
                                val x = change.position.x + groupRect.left
                                val y = change.position.y + groupRect.top

                                when {
                                    change.pressed && !change.previousPressed -> {
                                        val targets = hitTargets(x, y)
                                        if (targets.isNotEmpty()) {
                                            downTargets[pointerId] = targets
                                            updatePointerTargets(pointerId, targets)
                                            change.consume()
                                        } else if (!change.isConsumed) {
                                            val target = resolveTouchscreenStickGestureTarget(
                                                leftEnabled = touchscreenLeftStick,
                                                rightEnabled = touchscreenRightStick,
                                                startX = change.position.x,
                                                widthPx = groupRect.width
                                            )
                                            val targetFree = when (target) {
                                                TouchscreenStickGestureTarget.LEFT -> leftGesturePointerId == null
                                                TouchscreenStickGestureTarget.RIGHT -> rightGesturePointerId == null
                                                TouchscreenStickGestureTarget.NONE -> false
                                            }
                                            if (targetFree) {
                                                when (target) {
                                                    TouchscreenStickGestureTarget.LEFT -> {
                                                        leftGesturePointerId = pointerId
                                                        leftGestureOrigin = change.position
                                                    }
                                                    TouchscreenStickGestureTarget.RIGHT -> {
                                                        rightGesturePointerId = pointerId
                                                        rightGestureOrigin = change.position
                                                    }
                                                    TouchscreenStickGestureTarget.NONE -> Unit
                                                }
                                                change.consume()
                                            }
                                        }
                                    }

                                    change.pressed -> {
                                        if (downTargets.containsKey(pointerId)) {
                                            val targets = hitTargets(x, y, activeTargets[pointerId].orEmpty())
                                            updatePointerTargets(pointerId, targets)
                                            change.consume()
                                        } else if (pointerId == leftGesturePointerId) {
                                            val value = calculateRightStickGestureValue(
                                                deltaX = change.position.x - leftGestureOrigin.x,
                                                deltaY = change.position.y - leftGestureOrigin.y,
                                                radiusPx = gestureRadiusPx
                                            )
                                            updateLeftAnalogStick(
                                                x = if (currentInvertLeftStickHorizontal) -value.x else value.x,
                                                y = if (currentInvertLeftStick) -value.y else value.y,
                                                sensitivity = currentTouchscreenLeftStickSensitivity,
                                                onPadInput = currentOnPadInput
                                            )
                                            change.consume()
                                        } else if (pointerId == rightGesturePointerId) {
                                            val value = calculateRightStickGestureValue(
                                                deltaX = change.position.x - rightGestureOrigin.x,
                                                deltaY = change.position.y - rightGestureOrigin.y,
                                                radiusPx = gestureRadiusPx
                                            )
                                            updateRightAnalogStick(
                                                x = if (currentInvertRightStickHorizontal) -value.x else value.x,
                                                y = if (currentInvertRightStick) -value.y else value.y,
                                                sensitivity = currentTouchscreenRightStickSensitivity,
                                                onPadInput = currentOnPadInput
                                            )
                                            change.consume()
                                        }
                                    }

                                    change.previousPressed -> {
                                        val initialTargets = downTargets.remove(pointerId)
                                        if (initialTargets != null) {
                                            val upTargets = hitTargets(x, y)
                                            updatePointerTargets(pointerId, emptySet())
                                            (initialTargets intersect upTargets).forEach { targetId ->
                                                val downSpec = currentSpecById[targetId]
                                                if (downSpec?.hasTapToHoldAction() == true) {
                                                    toggleLatchedTarget(downSpec)
                                                } else {
                                                    downSpec?.onClick?.invoke()
                                                }
                                            }
                                            change.consume()
                                        } else if (pointerId == leftGesturePointerId) {
                                            releaseTouchscreenStick(TouchscreenStickGestureTarget.LEFT)
                                            change.consume()
                                        } else if (pointerId == rightGesturePointerId) {
                                            releaseTouchscreenStick(TouchscreenStickGestureTarget.RIGHT)
                                            change.consume()
                                        }
                                    }
                                }
                            }
                        }
                    }
                } finally {
                    activeTargets.keys.toList().forEach { pointerId ->
                        updatePointerTargets(pointerId, emptySet(), emitReleaseHaptic = false)
                    }
                    downTargets.clear()
                    releaseTouchscreenGestures()
                }
            }
    ) {
        specs.forEach { spec ->
            val controlModifier = Modifier.offset {
                    IntOffset(
                        (spec.x.roundToPx() - groupRect.left.roundToInt()),
                        (spec.y.roundToPx() - groupRect.top.roundToInt())
                    )
                }
            val pressed = isTargetActive(spec.id) || latchedTargets[spec.id] == true
            val vectorDrawable = spec.customControl
                ?.takeIf { it.usesVectorStyle }
                ?.let { actionDrawableRes(it.actionId) }
            if (spec.customControl != null && vectorDrawable == null) {
                CustomControlVisual(
                    control = spec.customControl,
                    pressed = pressed,
                    modifier = controlModifier.size(spec.width, spec.height)
                )
            } else {
                VectorOverlayButton(
                    drawableRes = vectorDrawable ?: requireNotNull(spec.drawableRes),
                    width = spec.width,
                    height = spec.height,
                    shape = spec.shape,
                    alpha = spec.opacity,
                    pressed = pressed,
                    visualStyle = visualStyle,
                    pressEffect = pressEffect,
                    modifier = controlModifier
                )
            }
        }
    }
}
