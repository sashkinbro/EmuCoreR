// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.common.helppreview

import android.graphics.Canvas
import android.graphics.Path
import com.sbro.emucorer.R
import com.sbro.emucorer.ui.common.helppreview.EmuKit.AMBER
import com.sbro.emucorer.ui.common.helppreview.EmuKit.GREEN
import com.sbro.emucorer.ui.common.helppreview.EmuKit.INK
import com.sbro.emucorer.ui.common.helppreview.EmuKit.TEAL
import com.sbro.emucorer.ui.common.helppreview.EmuKit.alpha
import com.sbro.emucorer.ui.common.helppreview.EmuKit.sideX
import kotlin.math.floor
import kotlin.math.min
import kotlin.math.sin

// Picture previews for the PlayStation renderer and display options: dithering, framebuffer effects,
// 24-bit video, downsampling, display offsets, 2D polygons and refresh rates.

private val PLAIN_SCENE = SceneOptions()
private val BAYER4 = MiniScene.BAYER
private var ditherPixels = IntArray(0)

/**
 * Dithering: the console drew in 15-bit colour and spread the missing shades with a 4 × 4 pattern, which
 * shows as a fine grid of dots at native resolution ("Unscaled"); "True Color" keeps full colour and smooth
 * gradients. Both sides are drawn at the same native resolution so only the colour depth differs.
 */
internal val ditheringPreview = CustomPreview(
    drawer = { c, w, h, t, after, scene, _ ->
        val bw = (w / 4f).toInt().coerceAtLeast(8)
        val bh = (h / 4f).toInt().coerceAtLeast(8)
        val src = Ps1Kit.render(scene, "dither_src", bw.toFloat(), bh.toFloat(), t, PLAIN_SCENE)
        if (after) {
            Ps1Kit.blit(c, src, 0f, 0f, w, h, filtered = false)
        } else {
            val out = Ps1Kit.scratch("dither_out", bw, bh)
            val n = bw * bh
            if (ditherPixels.size < n) ditherPixels = IntArray(n)
            src.getPixels(ditherPixels, 0, bw, 0, 0, bw, bh)
            // 16 levels a channel make the pattern easy to see on a phone screen.
            val step = 17f
            for (y in 0 until bh) {
                for (x in 0 until bw) {
                    val i = y * bw + x
                    val p = ditherPixels[i]
                    val th = (BAYER4[(y and 3) * 4 + (x and 3)] + 0.5f) / 16f - 0.5f
                    val r = (floor(((p shr 16) and 0xFF) / step + th + 0.5f) * step).toInt().coerceIn(0, 255)
                    val g = (floor(((p shr 8) and 0xFF) / step + th + 0.5f) * step).toInt().coerceIn(0, 255)
                    val b = (floor((p and 0xFF) / step + th + 0.5f) * step).toInt().coerceIn(0, 255)
                    ditherPixels[i] = (0xFF shl 24) or (r shl 16) or (g shl 8) or b
                }
            }
            out.setPixels(ditherPixels, 0, bw, 0, 0, bw, bh)
            Ps1Kit.blit(c, out, 0f, 0f, w, h, filtered = false)
        }
    },
    usesScene = true,
    labels = R.string.ecr_core_choice_unscaled to R.string.ecr_core_choice_true_color
)

private val ringPath = Path()

/**
 * Software renderer for readbacks: a battle-swirl transition copies the picture back from video memory and
 * spins it. Off, the hardware renderer hands back stale garbage and the swirl is a mess of blocks; on, the
 * software renderer keeps an exact copy and the game spins its own picture.
 */
internal val readbacksPreview = CustomPreview(
    drawer = { c, w, h, t, after, scene, _ ->
        val loop = 4.2f
        val lt = t % loop
        val p = ((lt - 0.8f) / 2.5f).coerceIn(0f, 1f)
        if (p <= 0f) {
            scene.draw(c, w, h, t, PLAIN_SCENE)
            return@CustomPreview
        }
        Ps1Kit.fill.color = 0xFF000000.toInt()
        c.drawRect(0f, 0f, w, h, Ps1Kit.fill)
        val shot = Ps1Kit.render(scene, "swirl", w / 2f, h / 2f, 0.9f, PLAIN_SCENE)
        val cxp = w / 2f
        val cyp = h / 2f
        val maxR = kotlin.math.sqrt(cxp * cxp + cyp * cyp)
        val rings = 7
        for (k in rings - 1 downTo 0) {
            val outer = maxR * (k + 1) / rings
            val inner = maxR * k / rings
            ringPath.reset()
            ringPath.fillType = Path.FillType.EVEN_ODD
            ringPath.addCircle(cxp, cyp, outer, Path.Direction.CW)
            if (inner > 0f) ringPath.addCircle(cxp, cyp, inner, Path.Direction.CW)
            c.save()
            c.clipPath(ringPath)
            c.rotate(p * p * 540f * (1f - k / (rings + 1f)), cxp, cyp)
            if (after) {
                Ps1Kit.blit(c, shot, 0f, 0f, w, h)
            } else {
                GfxKit.rect.set(-w * 0.2f, -h * 0.2f, w * 1.2f, h * 1.2f)
                GfxGlitch.garbage(c, GfxKit.rect, floor(t * 3f), 14, 9, 7 + k)
            }
            c.restore()
        }
        // The swirl closes into black.
        Ps1Kit.fill.color = alpha(0xFF000000.toInt(), ((p - 0.88f) / 0.12f).coerceIn(0f, 1f))
        c.drawRect(0f, 0f, w, h, Ps1Kit.fill)
        // Back to the game for the next loop.
        val back = ((lt - 3.3f) / 0.4f).coerceIn(0f, 1f)
        if (back > 0f) {
            c.saveLayerAlpha(0f, 0f, w, h, (back * 255).toInt())
            scene.draw(c, w, h, t, PLAIN_SCENE)
            c.restore()
        }
    },
    usesScene = true,
    labels = HELP_OFF_ON
)

/** A "24-bit" pill marking full-colour video, at the bottom of a side. */
private fun videoTag(c: Canvas, x: Float, h: Float, after: Boolean) {
    EmuKit.readout(c, x, h * 0.32f, "24", "bit", if (after) TEAL else AMBER, h / 100f, 8f)
}

/**
 * Force 4:3 for 24-bit: with a widescreen aspect, full-colour videos are stretched too (the sun turns into an
 * oval); with the option they switch back to 4:3 with bars at the sides.
 */
internal val force43For24BitPreview = CustomPreview(
    drawer = { c, w, h, t, after, scene, _ ->
        if (after) {
            Ps1Kit.fill.color = 0xFF000000.toInt()
            c.drawRect(0f, 0f, w, h, Ps1Kit.fill)
            // 4:3 picture centred in the 16:9 panel.
            val pw = h * 4f / 3f
            val l = (w - pw) / 2f
            c.save()
            c.clipRect(l, 0f, l + pw, h)
            c.translate(l, 0f)
            scene.draw(c, pw, h, t, PLAIN_SCENE)
            c.restore()
        } else {
            // The same 4:3 picture stretched to fill.
            val shot = Ps1Kit.render(scene, "stretch43", h * 4f / 3f, h, t, PLAIN_SCENE)
            Ps1Kit.blit(c, shot, 0f, 0f, w, h)
        }
        videoTag(c, w / 2f, h, after)
    },
    usesScene = true,
    layout = PreviewLayout.SideBySide,
    labels = HELP_OFF_ON
)

/**
 * Chroma smoothing for 24-bit video: the console's video decoder stores colour at a lower resolution than
 * brightness, so colour edges come out in blocks; smoothing blends them.
 */
internal val chromaSmoothingPreview = CustomPreview(
    drawer = { c, w, h, t, after, scene, _ ->
        scene.draw(c, w, h, t, PLAIN_SCENE)
        val blocks = Ps1Kit.render(scene, "chroma", w / 10f, h / 10f, t, PLAIN_SCENE)
        if (after) {
            c.saveLayerAlpha(0f, 0f, w, h, 90)
            Ps1Kit.blit(c, blocks, 0f, 0f, w, h, filtered = true)
        } else {
            c.saveLayerAlpha(0f, 0f, w, h, 150)
            Ps1Kit.blit(c, blocks, 0f, 0f, w, h, filtered = false)
        }
        c.restore()
        videoTag(c, sideX(w, after), h, after)
    },
    usesScene = true,
    labels = HELP_OFF_ON
)

/**
 * Downsampling: at a high internal resolution, 2D backgrounds built from tiles show seams between them; the
 * adaptive mode smooths the 2D parts back to native while 3D stays sharp.
 */
internal val downsamplePreview = CustomPreview(
    drawer = { c, w, h, t, after, scene, d ->
        scene.draw(c, w, h, t, PLAIN_SCENE)
        if (!after) {
            c.save()
            c.clipRect(0f, 0f, w, h * 0.5f)
            GfxGlitch.seams(c, w, h * 0.5f, t, d, 9, 4, 0.75f)
            c.restore()
        }
    },
    usesScene = true,
    labels = R.string.ecr_core_choice_disabled to R.string.ecr_core_choice_adaptive_preserve_3d_smooth_2d
)

private val OFFSET_LABELS = previewTexts("0", "8")

/**
 * Display offsets: the first/last visible column or line. [edge] 0 left, 1 right, 2 top, 3 bottom; [crop]
 * true when a positive value trims that edge off, false when it adds a black band there.
 */
internal fun offsetPreview(edge: Int, crop: Boolean) = CustomPreview(
    drawer = { c, w, h, t, after, scene, d ->
        if (!after) {
            scene.draw(c, w, h, t, PLAIN_SCENE)
            return@CustomPreview
        }
        val horizontal = edge < 2
        // The edge moves in, holds, and springs back, so the change is seen happening.
        val k = Ck.window(t % 3.2f, 0.2f, 2.9f, 0.6f)
        val band = (if (horizontal) w * 0.14f else h * 0.18f) * k
        Ps1Kit.fill.color = 0xFF000000.toInt()
        c.drawRect(0f, 0f, w, h, Ps1Kit.fill)
        c.save()
        if (crop) {
            // The picture loses a strip on that edge and the rest fills the screen.
            val sx = if (horizontal) w / (w - band) else 1f
            val sy = if (horizontal) 1f else h / (h - band)
            when (edge) {
                0 -> { c.scale(sx, sy, w, 0f) }
                1 -> { c.scale(sx, sy, 0f, 0f) }
                2 -> { c.scale(sx, sy, 0f, h) }
                else -> { c.scale(sx, sy, 0f, 0f) }
            }
            scene.draw(c, w, h, t, PLAIN_SCENE)
        } else {
            // The picture is squeezed and a black band appears.
            when (edge) {
                0 -> c.clipRect(band, 0f, w, h)
                1 -> c.clipRect(0f, 0f, w - band, h)
                2 -> c.clipRect(0f, band, w, h)
                else -> c.clipRect(0f, 0f, w, h - band)
            }
            val shot = Ps1Kit.render(scene, "offset", w, h, t, PLAIN_SCENE)
            when (edge) {
                0 -> Ps1Kit.blit(c, shot, band, 0f, w, h)
                1 -> Ps1Kit.blit(c, shot, 0f, 0f, w - band, h)
                2 -> Ps1Kit.blit(c, shot, 0f, band, w, h)
                else -> Ps1Kit.blit(c, shot, 0f, 0f, w, h - band)
            }
        }
        c.restore()
        // Mark the edge that moved.
        val pulse = 0.55f + 0.45f * sin(t * 3f)
        val s = Ps1Kit.stroke
        s.color = alpha(AMBER, pulse)
        s.strokeWidth = 2.4f * d
        val m = if (crop) 1.2f * d else band
        when (edge) {
            0 -> c.drawLine(if (crop) m else band, 0f, if (crop) m else band, h, s)
            1 -> c.drawLine(w - m, 0f, w - m, h, s)
            2 -> c.drawLine(0f, m, w, m, s)
            else -> c.drawLine(0f, h - m, w, h - m, s)
        }
        // An arrow pointing the way the edge moved.
        val dir = when (edge) {
            0 -> if (crop) 180f else 0f
            1 -> if (crop) 0f else 180f
            2 -> if (crop) 270f else 90f
            else -> if (crop) 90f else 270f
        }
        val ax = when (edge) { 0 -> w * 0.12f; 1 -> w * 0.88f; else -> w * 0.5f }
        val ay = when (edge) { 2 -> h * 0.2f; 3 -> h * 0.8f; else -> h * 0.55f }
        Ck.d = d
        Ck.arrowHead(c, ax, ay, 11f * d, dir, alpha(AMBER, pulse))
        val step = 9f * d
        val ox = when (dir) { 0f -> -step; 180f -> step; else -> 0f }
        val oy = when (dir) { 90f -> -step; 270f -> step; else -> 0f }
        Ck.arrowHead(c, ax + ox, ay + oy, 11f * d, dir, alpha(AMBER, pulse * 0.55f))
    },
    usesScene = true,
    layout = PreviewLayout.SideBySide,
    labelText = OFFSET_LABELS
)

/**
 * Native coordinates for 2D polygons: with precise coordinates the tiles of a 2D menu panel land between
 * pixels and show gaps and doubled seams; native coordinates put them back edge to edge.
 */
internal val pgxp2dPreview = CustomPreview(
    drawer = { c, w, h, t, after, scene, d ->
        scene.draw(c, w, h, t, PLAIN_SCENE)
        val u = h / 100f
        val cols = 5
        val rows = 2
        val tw = min(w * 0.075f, u * 11f)
        val th = u * 10f
        val l = sideX(w, after) - tw * cols / 2f
        val top = h * 0.5f
        val frame = floor(t * 8f).toInt()
        for (j in 0 until rows) for (i in 0 until cols) {
            var x = l + i * tw
            var y = top + j * th
            var ww = tw
            var hh = th
            if (!after) {
                // Each tile rounded its own way: gaps, overlaps and a shimmer from frame to frame.
                x += (GfxKit.hash(i * 7 + j * 13 + frame) - 0.5f) * 2.4f * u
                y += (GfxKit.hash(i * 3 + j * 29 + frame * 5) - 0.5f) * 2f * u
                ww -= 1.4f * u
                hh -= 1.4f * u
            }
            Ps1Kit.fill.color = if ((i + j) % 2 == 0) 0xF0213A5C.toInt() else 0xF0284770.toInt()
            c.drawRect(x, y, x + ww, y + hh, Ps1Kit.fill)
        }
        // Frame and a health bar drawn on the panel.
        val s = Ps1Kit.stroke
        s.color = alpha(INK, 0.85f)
        s.strokeWidth = 1.4f * d
        c.drawRect(l, top, l + tw * cols, top + th * rows, s)
        val barL = l + tw * 0.4f
        val barT = top + th * 0.55f
        Ps1Kit.fill.color = GREEN
        val off = if (after) 0f else (GfxKit.hash(frame * 3) - 0.5f) * 2f * u
        c.drawRect(barL + off, barT, barL + tw * 3.2f + off, barT + th * 0.5f, Ps1Kit.fill)
        Ps1Kit.fill.color = 0xFFFFD36B.toInt()
        c.drawCircle(l + tw * 4.3f, top + th * 1.2f + off, th * 0.45f, Ps1Kit.fill)
    },
    usesScene = true,
    labels = HELP_OFF_ON
)

/** Refresh rate readout at the bottom of a side. */
private fun rateTag(c: Canvas, w: Float, h: Float, after: Boolean, value: String, good: Boolean) {
    EmuKit.readout(c, sideX(w, after), h * 0.32f, value, "Hz", if (good) TEAL else AMBER, h / 100f, 9f)
}

/** Console region: an NTSC console runs at 60 Hz, a PAL one at 50 Hz, and the game's pace follows. */
internal val consoleRegionPreview = CustomPreview(
    drawer = { c, w, h, t, after, scene, _ ->
        val rate = if (after) 50f else 60f
        scene.draw(c, w, h, t * rate / 60f, PLAIN_SCENE)
        rateTag(c, w, h, after, if (after) "50" else "60", !after)
    },
    usesScene = true,
    labels = R.string.ecr_core_choice_ntsc_u_us_canada to R.string.ecr_core_choice_pal_europe_australia
)

/** Force NTSC timings: a PAL game runs at 60 Hz instead of 50 Hz. */
internal val forceNtscPreview = CustomPreview(
    drawer = { c, w, h, t, after, scene, _ ->
        val rate = if (after) 60f else 50f
        scene.draw(c, w, h, t * rate / 60f, PLAIN_SCENE)
        rateTag(c, w, h, after, if (after) "60" else "50", after)
    },
    usesScene = true,
    labels = HELP_OFF_ON
)

/**
 * Target frame rate: Auto follows the console region; a fixed 30 Hz halves the emulated refresh, so a game
 * whose pace is tied to it runs at half speed and updates half as often.
 */
internal val targetFpsPreview = CustomPreview(
    drawer = { c, w, h, t, after, scene, _ ->
        val st = if (after) floor(t * 30f) / 30f * 0.5f else t
        scene.draw(c, w, h, st, PLAIN_SCENE)
        rateTag(c, w, h, after, if (after) "30" else "60", !after)
    },
    usesScene = true,
    labelText = PreviewLabelText { it.getString(R.string.settings_aspect_ratio_auto) to "30 Hz" }
)
