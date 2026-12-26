// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.common.helppreview

import android.graphics.Canvas
import com.sbro.emucorer.ui.common.helppreview.EmuKit.AMBER
import com.sbro.emucorer.ui.common.helppreview.EmuKit.INK
import com.sbro.emucorer.ui.common.helppreview.EmuKit.MUTED
import com.sbro.emucorer.ui.common.helppreview.EmuKit.TEAL
import com.sbro.emucorer.ui.common.helppreview.EmuKit.alpha
import com.sbro.emucorer.ui.common.helppreview.EmuKit.ease
import com.sbro.emucorer.ui.common.helppreview.EmuKit.frac
import com.sbro.emucorer.ui.common.helppreview.EmuKit.sideX
import kotlin.math.min

// App-level PlayStation previews: memory card messages and where the patch database comes from.

private val PLAIN_APP = SceneOptions()

/** A memory card: a small grey card with a notch and a label stripe, centred on (cx, cy), [s] tall. */
internal fun memoryCard(c: Canvas, cx: Float, cy: Float, s: Float, color: Int, a: Float = 1f) {
    val hw = s * 0.36f
    val hh = s * 0.5f
    Ps1Kit.path.reset()
    Ps1Kit.path.moveTo(cx - hw, cy - hh)
    Ps1Kit.path.lineTo(cx + hw - s * 0.16f, cy - hh)
    Ps1Kit.path.lineTo(cx + hw, cy - hh + s * 0.16f)
    Ps1Kit.path.lineTo(cx + hw, cy + hh)
    Ps1Kit.path.lineTo(cx - hw, cy + hh)
    Ps1Kit.path.close()
    Ps1Kit.fill.color = alpha(Ps1Kit.PS_GREY, a)
    c.drawPath(Ps1Kit.path, Ps1Kit.fill)
    Ps1Kit.fill.color = alpha(color, a)
    EmuKit.rect.set(cx - hw * 0.7f, cy - hh * 0.55f, cx + hw * 0.55f, cy + hh * 0.05f)
    c.drawRoundRect(EmuKit.rect, s * 0.04f, s * 0.04f, Ps1Kit.fill)
    // Contacts along the bottom.
    Ps1Kit.fill.color = alpha(0xFF5D626D.toInt(), a)
    var x = cx - hw * 0.75f
    while (x < cx + hw * 0.7f) {
        c.drawRect(x, cy + hh * 0.62f, x + s * 0.05f, cy + hh * 0.92f, Ps1Kit.fill)
        x += s * 0.1f
    }
}

/**
 * Memory card notifications: the game saves to its card. On, a message slides in with the card and a check;
 * off, the save happens silently.
 */
internal val memoryCardNotificationsPreview = CustomPreview(
    drawer = { c, w, h, t, after, scene, _ ->
        scene.draw(c, w, h, t, PLAIN_APP)
        val loop = 4.4f
        val p = frac(t / loop) * loop
        val u = h / 100f
        // The save itself: the card blinks in the corner while it is written.
        val writing = p in 0.8f..1.6f
        val cx = sideX(w, after)
        memoryCard(c, cx + u * 30f, h * 0.84f, u * 11f, if (writing && (p * 8f).toInt() % 2 == 0) AMBER else TEAL)
        if (after) {
            val k = ease((p - 1.6f) / 0.35f) * (1f - ease((p - 3.6f) / 0.35f))
            if (k > 0.01f) {
                val tw = min(w * 0.36f, u * 46f)
                val th = u * 15f
                val top = -th + (th + h * 0.24f) * k
                EmuKit.card(c, cx - tw / 2f, top, cx + tw / 2f, top + th, u, alpha(TEAL, 0.6f))
                memoryCard(c, cx - tw / 2f + u * 7f, top + th / 2f, u * 10f, TEAL)
                Ps1Kit.fill.color = alpha(INK, 0.85f)
                EmuKit.rect.set(cx - tw / 2f + u * 14f, top + th * 0.3f, cx + tw / 2f - u * 13f, top + th * 0.42f)
                c.drawRoundRect(EmuKit.rect, u, u, Ps1Kit.fill)
                Ps1Kit.fill.color = alpha(MUTED, 0.85f)
                EmuKit.rect.set(cx - tw / 2f + u * 14f, top + th * 0.58f, cx + tw / 2f - u * 20f, top + th * 0.68f)
                c.drawRoundRect(EmuKit.rect, u, u, Ps1Kit.fill)
                EmuKit.badge(c, cx + tw / 2f - u * 6.5f, top + th / 2f, u * 4f, true, u)
            }
        }
    },
    usesScene = true,
    labels = HELP_OFF_ON
)

/**
 * Patch database source: on, the patches come from the official public database (the globe); off, from the
 * custom address the user enters (a server of their own, with a link).
 */
internal val patchesSourcePreview = CustomPreview(
    drawer = { c, w, h, t, after, _, _ ->
        val u = h / 100f
        EmuKit.backdrop(c, w, h)
        val cx = sideX(w, after)
        val cy = h * 0.46f
        val sx = cx - u * 20f
        if (after) {
            GfxIcons.globe(c, sx, cy, u * 11f, TEAL)
        } else {
            // A server box with a chain link under it: the custom address.
            for (k in 0 until 3) {
                Ps1Kit.fill.color = 0xFF22334A.toInt()
                EmuKit.rect.set(sx - u * 10f, cy - u * 11f + k * u * 7.5f, sx + u * 10f, cy - u * 5f + k * u * 7.5f)
                c.drawRoundRect(EmuKit.rect, u, u, Ps1Kit.fill)
                Ps1Kit.fill.color = AMBER
                c.drawCircle(sx + u * 6f, cy - u * 8f + k * u * 7.5f, u * 1.1f, Ps1Kit.fill)
            }
            Ps1Kit.stroke.color = AMBER
            Ps1Kit.stroke.strokeWidth = u * 1.1f
            for (k in 0..1) {
                EmuKit.rect.set(sx - u * 7f + k * u * 6f, cy + u * 13f, sx - u * 1f + k * u * 6f, cy + u * 17f)
                c.drawRoundRect(EmuKit.rect, u * 2f, u * 2f, Ps1Kit.stroke)
            }
        }
        val dx = cx + u * 20f
        GfxIcons.database(c, dx, cy, u * 22f, if (after) TEAL else AMBER)
        // Patches streaming across.
        for (i in 0 until 3) {
            val p = frac(t * 0.7f + i / 3f)
            EmuKit.glow(c, sx + u * 12f + p * u * 16f, cy, u * 1.4f, if (after) TEAL else AMBER)
        }
        EmuKit.badge(c, dx, cy + u * 19f, u * 4.5f, true, u)
    },
    labels = HELP_OFF_ON
)
