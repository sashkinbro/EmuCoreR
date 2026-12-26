// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.compose.material3.ColorScheme
import androidx.compose.ui.graphics.toArgb
import com.sbro.emucorer.data.CustomTouchControl
import com.sbro.emucorer.data.CustomTouchControlShape
import com.sbro.emucorer.data.TouchControlVisualStyle

internal enum class ControlShapeKind { FACE, DIRECTIONAL, ROUNDED }

internal data class ControlAppearance(
    val shape: CustomTouchControlShape,
    val cornerDp: Int,
    val fillColor: Int,
    val contentColor: Int,
    val borderColor: Int,
    val borderWidthDp: Float,
    val shadowElevationDp: Float,
    val opacity: Int
)

internal fun ControlAppearance.applyTo(control: CustomTouchControl): CustomTouchControl = control.copy(
    shape = shape,
    cornerDp = cornerDp,
    fillColor = fillColor,
    contentColor = contentColor,
    borderColor = borderColor,
    borderWidthDp = borderWidthDp,
    shadowElevationDp = shadowElevationDp,
    opacity = opacity
)

internal fun controlShapeKindForControlId(controlId: String): ControlShapeKind = when {
    controlId in ActionControlIds -> ControlShapeKind.FACE
    controlId in DpadControlIds -> ControlShapeKind.DIRECTIONAL
    else -> ControlShapeKind.ROUNDED
}

internal fun controlShapeKindForAction(actionId: String): ControlShapeKind = when (actionId) {
    "triangle", "cross", "square", "circle" -> ControlShapeKind.FACE
    "up", "down", "left", "right" -> ControlShapeKind.DIRECTIONAL
    else -> ControlShapeKind.ROUNDED
}

// New controls created from the layout editor must blend with the currently selected
// touch-control visual style; buttons made in the creator keep their custom look.
internal fun editorControlAppearance(
    style: TouchControlVisualStyle,
    kind: ControlShapeKind,
    scheme: ColorScheme
): ControlAppearance = when (style) {
    TouchControlVisualStyle.CLASSIC -> ControlAppearance(
        shape = if (kind == ControlShapeKind.FACE) {
            CustomTouchControlShape.CIRCLE
        } else {
            CustomTouchControlShape.ROUNDED
        },
        cornerDp = if (kind == ControlShapeKind.DIRECTIONAL) 8 else 10,
        fillColor = 0xFF121824.toInt(),
        contentColor = 0xFFFFFFFF.toInt(),
        borderColor = 0xFF6688FF.toInt(),
        borderWidthDp = 1.5f,
        shadowElevationDp = 0f,
        opacity = 90
    )
    TouchControlVisualStyle.LEGACY -> ControlAppearance(
        shape = if (kind == ControlShapeKind.FACE) {
            CustomTouchControlShape.CIRCLE
        } else {
            CustomTouchControlShape.ROUNDED
        },
        cornerDp = if (kind == ControlShapeKind.DIRECTIONAL) 12 else 16,
        fillColor = 0xFF2A2F38.toInt(),
        contentColor = 0xFFF3F5F8.toInt(),
        borderColor = 0x8AFFFFFF.toInt(),
        borderWidthDp = 1f,
        shadowElevationDp = 0f,
        opacity = 94
    )
    TouchControlVisualStyle.MODERN -> ControlAppearance(
        shape = CustomTouchControlShape.ROUNDED,
        cornerDp = when (kind) {
            ControlShapeKind.FACE -> 32
            ControlShapeKind.DIRECTIONAL -> 8
            ControlShapeKind.ROUNDED -> 10
        },
        fillColor = 0xFF141B28.toInt(),
        contentColor = 0xFFF2F6FF.toInt(),
        borderColor = scheme.primary.toArgb(),
        borderWidthDp = 1.5f,
        shadowElevationDp = 4f,
        opacity = 96
    )
    TouchControlVisualStyle.ARCADE -> ControlAppearance(
        shape = if (kind == ControlShapeKind.ROUNDED) {
            CustomTouchControlShape.ROUNDED
        } else {
            CustomTouchControlShape.CIRCLE
        },
        cornerDp = if (kind == ControlShapeKind.DIRECTIONAL) 14 else 12,
        fillColor = 0xFF3A1430.toInt(),
        contentColor = 0xFFFFFFFF.toInt(),
        borderColor = 0xFFFFE29A.toInt(),
        borderWidthDp = 2f,
        shadowElevationDp = 0f,
        opacity = 92
    )
    TouchControlVisualStyle.MINIMAL -> ControlAppearance(
        shape = if (kind == ControlShapeKind.ROUNDED) {
            CustomTouchControlShape.ROUNDED
        } else {
            CustomTouchControlShape.CIRCLE
        },
        cornerDp = if (kind == ControlShapeKind.DIRECTIONAL) 6 else 8,
        fillColor = scheme.surface.toArgb(),
        contentColor = scheme.onSurface.copy(alpha = 0.88f).toArgb(),
        borderColor = scheme.onSurface.copy(alpha = 0.52f).toArgb(),
        borderWidthDp = 1f,
        shadowElevationDp = 0f,
        opacity = 45
    )
}
