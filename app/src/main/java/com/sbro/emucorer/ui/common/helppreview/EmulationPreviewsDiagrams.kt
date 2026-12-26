// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.common.helppreview

import android.graphics.Paint
import com.sbro.emucorer.ui.common.helppreview.EmuKit.AMBER
import com.sbro.emucorer.ui.common.helppreview.EmuKit.CORAL
import com.sbro.emucorer.ui.common.helppreview.EmuKit.GOLD
import com.sbro.emucorer.ui.common.helppreview.EmuKit.GREEN
import com.sbro.emucorer.ui.common.helppreview.EmuKit.TEAL
import com.sbro.emucorer.ui.common.helppreview.EmuKit.alpha
import com.sbro.emucorer.ui.common.helppreview.EmuKit.fill
import com.sbro.emucorer.ui.common.helppreview.EmuKit.frac
import com.sbro.emucorer.ui.common.helppreview.EmuKit.path
import com.sbro.emucorer.ui.common.helppreview.EmuKit.rect
import com.sbro.emucorer.ui.common.helppreview.EmuKit.stroke
import kotlin.math.sqrt

// Side-by-side diagrams: each picture is a whole little machine, so before and after are drawn in full.

private val route = FloatArray(12)
private val segLen = FloatArray(5)
private val point = FloatArray(2)

/** Fills [point] with the spot [d] pixels along the first [count] points of [route]. */
private fun along(count: Int, d: Float) {
    var left = d
    for (i in 0 until count - 1) {
        val len = segLen[i]
        if (left <= len || i == count - 2) {
            val k = if (len > 0f) (left / len).coerceIn(0f, 1f) else 0f
            point[0] = route[i * 2] + (route[i * 2 + 2] - route[i * 2]) * k
            point[1] = route[i * 2 + 1] + (route[i * 2 + 3] - route[i * 2 + 1]) * k
            return
        }
        left -= len
    }
}

private fun measureRoute(count: Int): Float {
    var total = 0f
    for (i in 0 until count - 1) {
        val dx = route[i * 2 + 2] - route[i * 2]
        val dy = route[i * 2 + 3] - route[i * 2 + 1]
        segLen[i] = sqrt(dx * dx + dy * dy)
        total += segLen[i]
    }
    return total
}

/**
 * Fastmem: off, every memory access from the CPU takes a detour through a slow software handler (the gear)
 * before it reaches RAM; on, accesses go straight to RAM along a direct lane, many times faster.
 */
internal val fastmemPreview = CustomPreview(layout = PreviewLayout.SideBySide, drawer = { c, w, h, t, after, _, _ ->
    val u = h / 100f
    EmuKit.backdrop(c, w, h)
    val y = h * 0.36f
    val cpuX = w * 0.17f
    val ramX = w * 0.83f
    val chipS = h * 0.24f
    val count: Int
    if (after) {
        route[0] = cpuX + chipS * 0.7f; route[1] = y
        route[2] = ramX - h * 0.17f; route[3] = y
        count = 2
    } else {
        val dropY = h * 0.66f
        route[0] = cpuX + chipS * 0.7f; route[1] = y
        route[2] = w * 0.36f; route[3] = y
        route[4] = w * 0.36f; route[5] = dropY
        route[6] = w * 0.64f; route[7] = dropY
        route[8] = w * 0.64f; route[9] = y
        route[10] = ramX - h * 0.17f; route[11] = y
        count = 6
    }
    val total = measureRoute(count)
    // The lane.
    path.reset()
    path.moveTo(route[0], route[1])
    for (i in 1 until count) path.lineTo(route[i * 2], route[i * 2 + 1])
    stroke.color = alpha(if (after) TEAL else AMBER, 0.16f)
    stroke.strokeWidth = u * 4.5f
    c.drawPath(path, stroke)
    stroke.color = alpha(if (after) TEAL else AMBER, 0.55f)
    stroke.strokeWidth = u * 0.7f
    c.drawPath(path, stroke)
    if (!after) {
        // The software handler every access has to pass through.
        val gx = w * 0.5f
        val gy = h * 0.66f
        EmuKit.card(c, gx - h * 0.12f, gy - h * 0.12f, gx + h * 0.12f, gy + h * 0.12f, u, alpha(AMBER, 0.6f))
        EmuKit.gear(c, gx, gy, h * 0.075f, AMBER, t * 0.5f)
    }
    // Packets.
    val packets = if (after) 6 else 3
    val period = if (after) 0.9f else 2.8f
    for (k in 0 until packets) {
        val p = frac(t / period + k / packets.toFloat())
        val d = if (after) p * total else {
            // Stop at the handler for a while: the slow part.
            val half = total / 2f
            when {
                p < 0.35f -> p / 0.35f * half
                p < 0.65f -> half
                else -> half + (p - 0.65f) / 0.35f * half
            }
        }
        along(count, d)
        EmuKit.glow(c, point[0], point[1], u * 1.7f, if (after) TEAL else AMBER)
    }
    // CPU and a RAM stick.
    EmuKit.chip(c, cpuX, y, chipS, TEAL, "CPU", u)
    val rw = h * 0.34f
    val rh = h * 0.2f
    rect.set(ramX - rw / 2f, y - rh / 2f, ramX + rw / 2f, y + rh / 2f)
    fill.style = Paint.Style.FILL
    fill.color = 0xFF1C5B47.toInt()
    c.drawRoundRect(rect, u, u, fill)
    for (k in 0 until 3) {
        val x0 = ramX - rw / 2f + rw * (0.08f + 0.31f * k)
        rect.set(x0, y - rh * 0.32f, x0 + rw * 0.22f, y + rh * 0.12f)
        fill.color = 0xFF0E1218.toInt()
        c.drawRect(rect, fill)
    }
    fill.color = GOLD
    var px = ramX - rw / 2f + rw * 0.06f
    while (px < ramX + rw / 2f - rw * 0.06f) {
        c.drawRect(px, y + rh * 0.3f, px + rw * 0.04f, y + rh / 2f, fill)
        px += rw * 0.075f
    }
    EmuKit.readout(c, w * 0.5f, h * 0.89f, if (after) "60" else "21", "FPS", if (after) GREEN else CORAL, u, 10f)
})

