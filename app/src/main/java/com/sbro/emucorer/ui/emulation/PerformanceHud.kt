// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import com.sbro.emucorer.core.ownSizeDensity
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxScope
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.absolutePadding
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.ui.AbsoluteAlignment
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Shadow
import androidx.compose.ui.platform.LocalLayoutDirection
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.AnnotatedString
import androidx.compose.ui.text.SpanStyle
import androidx.compose.ui.text.buildAnnotatedString
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.LayoutDirection
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.zIndex
import com.sbro.emucorer.R
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.AppPreferences.Companion.FPS_OVERLAY_MODE_SIMPLE
import com.sbro.emucorer.ui.theme.neon.neonShape
import kotlinx.coroutines.flow.StateFlow

/** Frame rate or detailed numbers in a corner of the picture. */
@Composable
internal fun BoxScope.PerformanceOverlay(
    state: EmulationUiState,
    readout: StateFlow<PerformanceReadout>,
    headerLine: () -> String,
    hidden: Boolean,
    insets: ScreenInsets
) {
    val now by readout.collectAsState()
    val simple = state.fpsOverlayMode == FPS_OVERLAY_MODE_SIMPLE
    AnimatedVisibility(
        visible = state.showFps && !hidden && (simple || now.text.isNotBlank()),
        enter = fadeIn(tween(160)),
        exit = fadeOut(tween(160)),
        modifier = Modifier
            .align(state.fpsOverlayCorner.toOverlayAlignment())
            .absolutePadding(
                left = if (state.fpsOverlayCorner.isRightOverlayCorner()) 0.dp else insets.horizontal + 12.dp,
                top = if (state.fpsOverlayCorner.isTopOverlayCorner()) insets.top + 12.dp else 0.dp,
                right = if (state.fpsOverlayCorner.isRightOverlayCorner()) insets.horizontal + 12.dp else 0.dp,
                bottom = if (state.fpsOverlayCorner.isBottomOverlayCorner()) insets.bottom + 12.dp else 0.dp
            )
            .zIndex(30f)
    ) {
        CompositionLocalProvider(LocalLayoutDirection provides LayoutDirection.Ltr, LocalDensity provides ownSizeDensity()) {
        if (simple) {
            SimpleFpsCounter(
                fps = now.fps,
                vps = now.vps,
                speedPercent = now.speedPercent,
                fontScale = state.fpsOverlayScale / 100f
            )
        } else {
            SystemPerformanceHud(
                speedPercent = now.speedPercent,
                text = now.text,
                fixedHeaderLine = headerLine(),
                isRightCorner = state.fpsOverlayCorner.isRightOverlayCorner(),
                fontScale = state.fpsOverlayScale / 100f,
                metricsMask = state.fpsOverlayMetrics
            )
        }
        }
    }
}

@Composable
private fun SimpleFpsCounter(
    fps: String,
    vps: String,
    speedPercent: Float,
    fontScale: Float
) {
    val safeScale = fontScale.coerceIn(0.75f, 2f)
    Box(
        modifier = Modifier
            .clip(neonShape(999.dp))
            .background(Color.Black.copy(alpha = 0.42f))
            .border(
                width = 1.dp,
                color = Color.White.copy(alpha = 0.08f),
                shape = neonShape(999.dp)
            )
            .padding(horizontal = 10.dp * safeScale, vertical = 5.dp * safeScale)
    ) {
        Row(
            horizontalArrangement = Arrangement.spacedBy(6.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            // Many games make 30 or 20 pictures a second at full speed, so the colour is that of the speed.
            val color = if (speedPercent >= 92f) Color(0xFF50D9A0) else Color(0xFFFFB85C)
            for ((label, value) in listOf(R.string.emulation_hud_fps_label to fps, R.string.emulation_hud_vps_label to vps)) {
                Text(
                    text = stringResource(label),
                    style = MaterialTheme.typography.labelSmall.copy(
                        fontWeight = FontWeight.SemiBold,
                        fontSize = 11.sp * safeScale,
                        lineHeight = 14.sp * safeScale,
                        letterSpacing = 0.2.sp
                    ),
                    color = Color.White.copy(alpha = 0.72f)
                )
                Text(
                    text = value,
                    style = MaterialTheme.typography.labelLarge.copy(
                        fontWeight = FontWeight.Bold,
                        fontFamily = FontFamily.Monospace,
                        fontSize = 14.sp * safeScale,
                        lineHeight = 18.sp * safeScale
                    ),
                    color = color
                )
            }
        }
    }
}

@Composable
private fun SystemPerformanceHud(
    speedPercent: Float,
    text: String,
    fixedHeaderLine: String,
    isRightCorner: Boolean = false,
    fontScale: Float,
    metricsMask: Int
) {
    val safeScale = fontScale.coerceIn(0.75f, 2f)
    val lines = remember(text, metricsMask, fixedHeaderLine) {
        buildPerformanceOverlayLayout(text, metricsMask, fixedHeaderLine)
    }
    val mainLines = lines.mainLines
    val bottomLines = lines.bottomLines
    val textAlign = if (isRightCorner) TextAlign.End else TextAlign.Start
    Column(
        modifier = Modifier
            .widthIn(min = 190.dp, max = 330.dp * safeScale.coerceAtMost(1.75f))
            .padding(horizontal = 6.dp * safeScale, vertical = 4.dp * safeScale),
        verticalArrangement = Arrangement.spacedBy(1.dp * safeScale)
    ) {
        mainLines.forEach { line ->
            Text(
                text = buildPerformanceAnnotatedText(line, speedPercent),
                modifier = Modifier.fillMaxWidth(),
                style = MaterialTheme.typography.labelMedium.copy(
                    fontFamily = FontFamily.Monospace,
                    fontWeight = FontWeight.Bold,
                    fontSize = 10.sp * safeScale,
                    lineHeight = 13.sp * safeScale,
                    letterSpacing = 0.sp,
                    shadow = Shadow(
                        color = Color.Black.copy(alpha = 1f),
                        offset = Offset(0f, 0f),
                        blurRadius = 6f * safeScale
                    )
                ),
                color = Color.White.copy(alpha = 0.97f),
                textAlign = textAlign,
                softWrap = true
            )
        }
        if (bottomLines.isNotEmpty()) {
            if (mainLines.isNotEmpty()) {
                Spacer(modifier = Modifier.height(4.dp * safeScale))
            }
            bottomLines.forEach { line ->
                Text(
                    text = buildPerformanceAnnotatedText(line, speedPercent),
                    modifier = Modifier.fillMaxWidth(),
                    style = MaterialTheme.typography.labelMedium.copy(
                        fontFamily = FontFamily.Monospace,
                        fontWeight = FontWeight.Medium,
                        fontSize = 8.5.sp * safeScale,
                        lineHeight = 11.sp * safeScale,
                        letterSpacing = 0.sp,
                        shadow = Shadow(
                            color = Color.Black.copy(alpha = 1f),
                            offset = Offset(0f, 0f),
                            blurRadius = 5f * safeScale
                        )
                    ),
                    color = Color.White.copy(alpha = 0.97f),
                    textAlign = textAlign,
                    softWrap = true
                )
            }
        }
    }
}

private fun buildPerformanceAnnotatedText(text: String, speedPercent: Float): AnnotatedString {
    val speedColor = when {
        speedPercent < 90f -> Color(0xFFFF5A5A)
        speedPercent < 99f -> Color(0xFFFFC04D)
        speedPercent <= 101f -> Color(0xFF7CFF7C)
        speedPercent <= 110f -> Color(0xFF9BE870)
        else -> Color(0xFF59D2FF)
    }
    return buildAnnotatedString {
        append(text)
        addRepeatedStyle(
            text,
            listOf(
                "EmuCoreR", "FPS:", "VPS:", "Speed:", "Target:",
                "Frame:", "Res:", "CPU:", "Core:", "Video:", "GPU:", "Audio:"
            ),
            SpanStyle(color = Color(0xFF9DD7FF))
        )
        addRepeatedStyle(
            text,
            listOf("Vulkan", "OpenGL", "Software", "Null"),
            SpanStyle(color = Color(0xFF9DD7FF))
        )
        addLineValueStyle(text, "Speed:", speedColor)
        addLineValueStyle(text, "FPS:", Color(0xFFB9F7CF), stopAt = " | ")
        addLineValueStyle(text, "VPS:", Color(0xFFB9F7CF), stopAt = " | ")
        addLineValueStyle(text, "Target:", Color(0xFFB9F7CF), stopAt = " | ")
    }
}

private fun AnnotatedString.Builder.addRepeatedStyle(
    text: String,
    tokens: List<String>,
    style: SpanStyle
) {
    tokens.forEach { token ->
        var start = text.indexOf(token)
        while (start >= 0) {
            addStyle(style, start, start + token.length)
            start = text.indexOf(token, startIndex = start + token.length)
        }
    }
}

private fun AnnotatedString.Builder.addLineValueStyle(
    text: String,
    label: String,
    color: Color,
    stopAt: String? = null
) {
    val labelStart = text.indexOf(label)
    if (labelStart < 0) return
    val valueStart = labelStart + label.length
    val lineEnd = text.indexOf('\n', startIndex = valueStart).let { if (it == -1) text.length else it }
    val valueEnd = stopAt
        ?.let { separator -> text.indexOf(separator, startIndex = valueStart).takeIf { it in 0..<lineEnd } }
        ?: lineEnd
    if (valueStart < valueEnd)
        addStyle(SpanStyle(color = color), valueStart, valueEnd)
}

private fun Int.toOverlayAlignment(): Alignment = when (this) {
    AppPreferences.FPS_OVERLAY_CORNER_TOP_LEFT -> AbsoluteAlignment.TopLeft
    AppPreferences.FPS_OVERLAY_CORNER_BOTTOM_LEFT -> AbsoluteAlignment.BottomLeft
    AppPreferences.FPS_OVERLAY_CORNER_BOTTOM_RIGHT -> AbsoluteAlignment.BottomRight
    else -> AbsoluteAlignment.TopRight
}

private fun Int.isTopOverlayCorner(): Boolean {
    return this == AppPreferences.FPS_OVERLAY_CORNER_TOP_LEFT ||
        this == AppPreferences.FPS_OVERLAY_CORNER_TOP_RIGHT
}

private fun Int.isBottomOverlayCorner(): Boolean {
    return this == AppPreferences.FPS_OVERLAY_CORNER_BOTTOM_LEFT ||
        this == AppPreferences.FPS_OVERLAY_CORNER_BOTTOM_RIGHT
}

private fun Int.isRightOverlayCorner(): Boolean {
    return this == AppPreferences.FPS_OVERLAY_CORNER_TOP_RIGHT ||
        this == AppPreferences.FPS_OVERLAY_CORNER_BOTTOM_RIGHT
}
