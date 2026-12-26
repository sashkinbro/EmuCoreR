// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.size
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.dp
import androidx.compose.ui.zIndex
import com.sbro.emucorer.data.TouchControlPressEffect
import com.sbro.emucorer.data.TouchControlVisualStyle
import com.sbro.emucorer.ui.common.OverlayCanvasButtonSpec
import com.sbro.emucorer.ui.common.OverlayCanvasDpadClusterSpec
import com.sbro.emucorer.ui.common.OverlayCanvasStickSpec
import com.sbro.emucorer.ui.common.VectorAnalogStick
import com.sbro.emucorer.ui.common.VectorDpadCluster
import com.sbro.emucorer.ui.common.VectorOverlayButton
import com.sbro.emucorer.ui.theme.neon.neonShape

@Composable
internal fun PreviewCanvasDpadCluster(
    spec: OverlayCanvasDpadClusterSpec,
    visualStyle: TouchControlVisualStyle,
    pressEffect: TouchControlPressEffect,
    selected: Boolean,
    onSelectControl: (String) -> Unit,
    onMoveControlBy: (String, Pair<Float, Float>) -> Unit,
    onCommitControlPosition: (String) -> Unit,
    showDirections: Boolean = true,
    baseZIndex: Float = 1.5f,
    selectedZBoost: Float = 10f
) {
    val surface = spec.surface
    DraggableControl(
        id = spec.id,
        selected = selected,
        onSelectControl = onSelectControl,
        onMoveControlBy = onMoveControlBy,
        onCommitControlPosition = onCommitControlPosition,
        modifier = Modifier.offset {
            IntOffset(
                (spec.x + surface.offset.x).roundToPx(),
                (spec.y + surface.offset.y).roundToPx()
            )
        },
        baseZIndex = baseZIndex,
        selectedZBoost = selectedZBoost
    ) {
        VectorDpadCluster(
            size = spec.size,
            alpha = if (spec.visible) spec.opacity / 100f else 0.38f,
            selected = selected,
            interactive = false,
            visualStyle = visualStyle,
            pressEffect = pressEffect,
            directionOffsets = spec.directionOffsets,
            surface = surface,
            showDirections = showDirections,
            previewOutline = true
        )
    }
}

@Composable
internal fun DraggableControl(
    id: String,
    selected: Boolean,
    onSelectControl: (String) -> Unit,
    onMoveControlBy: (String, Pair<Float, Float>) -> Unit,
    onCommitControlPosition: (String) -> Unit,
    modifier: Modifier = Modifier,
    baseZIndex: Float = 0f,
    selectedZBoost: Float = 10f,
    content: @Composable () -> Unit
) {
    val interactionSource = remember { MutableInteractionSource() }
    val currentOnSelectControl by rememberUpdatedState(onSelectControl)
    val currentOnMoveControlBy by rememberUpdatedState(onMoveControlBy)
    val currentOnCommitControlPosition by rememberUpdatedState(onCommitControlPosition)
    Box(
        modifier = modifier
            .zIndex(baseZIndex + if (selected) selectedZBoost else 0f)
            .clickable(
                interactionSource = interactionSource,
                indication = null
            ) {
                currentOnSelectControl(id)
            }
            .pointerInput(id) {
                detectDragGestures(
                    onDragStart = { currentOnSelectControl(id) },
                    onDragEnd = { currentOnCommitControlPosition(id) },
                    onDragCancel = { currentOnCommitControlPosition(id) }
                ) { change, dragAmount ->
                    change.consume()
                    currentOnSelectControl(id)
                    currentOnMoveControlBy(id, dragAmount.x to dragAmount.y)
                }
            }
    ) {
        content()
    }
}

@Composable
internal fun PreviewCanvasButton(
    spec: OverlayCanvasButtonSpec,
    visualStyle: TouchControlVisualStyle,
    pressEffect: TouchControlPressEffect,
    selected: Boolean,
    onSelectControl: (String) -> Unit,
    onMoveControlBy: (String, Pair<Float, Float>) -> Unit,
    onCommitControlPosition: (String) -> Unit,
    baseZIndex: Float = 0f
) {
    DraggableControl(
        id = spec.id,
        selected = selected,
        onSelectControl = onSelectControl,
        onMoveControlBy = onMoveControlBy,
        onCommitControlPosition = onCommitControlPosition,
        baseZIndex = baseZIndex,
        modifier = Modifier.offset {
            IntOffset(
                spec.x.roundToPx(),
                spec.y.roundToPx()
            )
        }
    ) {
        VectorOverlayButton(
            drawableRes = spec.drawableRes,
            width = spec.width,
            height = spec.height,
            shape = spec.shape,
            alpha = if (spec.visible) spec.opacity / 100f else 0.38f,
            selected = selected,
            visualStyle = visualStyle,
            pressEffect = pressEffect
        )
    }
}

@Composable
internal fun PreviewCanvasButtonGroup(
    id: String,
    bounds: PreviewGroupBounds,
    selected: Boolean,
    onSelectControl: (String) -> Unit,
    onMoveGroupBy: (Pair<Float, Float>) -> Unit,
    onCommitGroupPosition: () -> Unit
) {
    val shape = neonShape(22.dp)
    DraggableControl(
        id = id,
        selected = selected,
        onSelectControl = onSelectControl,
        onMoveControlBy = { _, delta -> onMoveGroupBy(delta) },
        onCommitControlPosition = { onCommitGroupPosition() },
        modifier = Modifier.offset {
            IntOffset(
                bounds.x.roundToPx(),
                bounds.y.roundToPx()
            )
        },
        baseZIndex = 0.2f,
        selectedZBoost = 0.4f
    ) {
        Box(
            modifier = Modifier
                .size(width = bounds.width, height = bounds.height)
                .clip(shape)
                .background(
                    if (selected) {
                        Color(0xFF7CC8FF).copy(alpha = 0.11f)
                    } else {
                        Color.White.copy(alpha = 0.04f)
                    }
                )
                .border(
                    width = 1.dp,
                    color = if (selected) {
                        Color(0xFF7CC8FF).copy(alpha = 0.72f)
                    } else {
                        Color.White.copy(alpha = 0.20f)
                    },
                    shape = shape
                )
        )
    }
}

@Composable
internal fun PreviewCanvasStick(
    spec: OverlayCanvasStickSpec,
    visualStyle: TouchControlVisualStyle,
    pressEffect: TouchControlPressEffect,
    selected: Boolean,
    surfaceOnly: Boolean = false,
    panelWidth: Dp = spec.size,
    panelX: Dp = spec.x,
    baseZIndex: Float = 2f,
    onSelectControl: (String) -> Unit,
    onMoveControlBy: (String, Pair<Float, Float>) -> Unit,
    onCommitControlPosition: (String) -> Unit
) {
    DraggableControl(
        id = spec.id,
        selected = selected,
        onSelectControl = onSelectControl,
        onMoveControlBy = onMoveControlBy,
        onCommitControlPosition = onCommitControlPosition,
        modifier = Modifier.offset {
            IntOffset(
                panelX.roundToPx(),
                spec.y.roundToPx()
            )
        },
        baseZIndex = baseZIndex
    ) {
        VectorAnalogStick(
            analogSize = spec.size,
            analogWidth = panelWidth,
            analogHeight = spec.size,
            alpha = if (spec.visible) spec.opacity / 100f else 0.38f,
            selected = selected,
            surfaceOnly = surfaceOnly,
            interactive = false,
            visualStyle = visualStyle,
            pressEffect = pressEffect
        )
    }
}
