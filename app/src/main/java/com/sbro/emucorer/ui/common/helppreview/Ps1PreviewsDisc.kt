// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.common.helppreview

import android.graphics.Canvas
import com.sbro.emucorer.R
import com.sbro.emucorer.ui.common.helppreview.EmuKit.AMBER
import com.sbro.emucorer.ui.common.helppreview.EmuKit.CORAL
import com.sbro.emucorer.ui.common.helppreview.EmuKit.GREEN
import com.sbro.emucorer.ui.common.helppreview.EmuKit.INK
import com.sbro.emucorer.ui.common.helppreview.EmuKit.MUTED
import com.sbro.emucorer.ui.common.helppreview.EmuKit.TEAL
import com.sbro.emucorer.ui.common.helppreview.EmuKit.alpha
import com.sbro.emucorer.ui.common.helppreview.EmuKit.ease
import com.sbro.emucorer.ui.common.helppreview.EmuKit.frac
import com.sbro.emucorer.ui.common.helppreview.EmuKit.sideX
import kotlin.math.floor
import kotlin.math.min
import kotlin.math.roundToInt
import kotlin.math.sin

// Disc previews for the PlayStation: region check, PPF patches, loading the image into memory, disc swaps,
// seek speed and read-ahead.

private val PLAIN_DISC = SceneOptions()
private val MS = Array(1000) { it.toString() }

/** A small TV showing the game (or black when [on] is 0), centred on (cx, cy) with half width [hw]. */
private fun miniTv(c: Canvas, scene: MiniScene, cx: Float, cy: Float, hw: Float, t: Float, on: Float, u: Float) {
    val hh = hw * 0.75f
    Ps1Kit.screenFrame(c, cx - hw, cy - hh, cx + hw, cy + hh, u)
    c.save()
    c.clipRect(cx - hw, cy - hh, cx + hw, cy + hh)
    Ps1Kit.fill.color = 0xFF05080C.toInt()
    c.drawRect(cx - hw, cy - hh, cx + hw, cy + hh, Ps1Kit.fill)
    if (on > 0.01f) {
        val shot = Ps1Kit.render(scene, "minitv", hw * 2f, hh * 2f, t, PLAIN_DISC)
        Ps1Kit.smooth.alpha = (on * 255).toInt()
        Ps1Kit.blit(c, shot, cx - hw, cy - hh, cx + hw, cy + hh)
        Ps1Kit.smooth.alpha = 255
    }
    c.restore()
}

/**
 * Region check: off, a disc from another region boots like any other; on, the console refuses it and the
 * screen stays dark with a cross.
 */
internal val regionCheckPreview = CustomPreview(
    drawer = { c, w, h, t, after, scene, _ ->
        val u = h / 100f
        EmuKit.backdrop(c, w, h)
        val cx = sideX(w, after)
        val lt = t % 4f
        // The disc drops into the console.
        val drop = ease((lt - 0.2f) / 0.8f)
        Ps1Kit.console(c, cx - u * 15f, h * 0.7f, u * 17f, spin = if (drop >= 1f) t * 6f else -1f)
        if (drop < 1f) Ps1Kit.disc(c, cx - u * 21f, h * (0.2f + 0.45f * drop), u * 8f, t)
        val tvOn = if (after) 0f else ease((lt - 1.3f) / 0.5f)
        miniTv(c, scene, cx + u * 17f, h * 0.42f, u * 15f, t, tvOn, u)
        if (lt > 1.3f) {
            val pop = ease((lt - 1.3f) / 0.3f)
            EmuKit.badge(c, cx + u * 17f, h * 0.42f + u * 18f, u * 5f * pop, !after, u)
        }
    },
    usesScene = true,
    labels = HELP_OFF_ON
)

/**
 * PPF patches: on, a patch file lying next to the disc image is merged into it when the game starts (the
 * game comes up patched, with a check); off, the patch is ignored.
 */
internal val imagePatchesPreview = CustomPreview(
    drawer = { c, w, h, t, after, _, _ ->
        val u = h / 100f
        EmuKit.backdrop(c, w, h)
        val cx = sideX(w, after)
        val lt = t % 4f
        val cy = h * 0.46f
        Ps1Kit.file(c, cx - u * 13f, cy, u * 19f, "BIN", TEAL)
        val merge = if (after) ease((lt - 0.8f) / 1.2f) else 0f
        val px = cx + u * 15f - merge * u * 28f
        val pa = if (after) 1f - ease((lt - 1.8f) / 0.4f) else 0.45f
        if (pa > 0.01f) Ps1Kit.file(c, px, cy + u * 5f, u * 14f, "PPF", AMBER, pa)
        if (!after) {
            EmuKit.badge(c, cx + u * 15f, cy + u * 27f, u * 5.5f, false, u)
        } else if (lt > 2f) {
            val pop = ease((lt - 2f) / 0.3f)
            EmuKit.glow(c, cx - u * 13f, cy, u * 16f * pop, alpha(GREEN, 0.25f), 0.6f)
            EmuKit.badge(c, cx - u * 13f, cy + u * 27f, u * 5.5f * pop, true, u)
        }
    },
    labels = HELP_OFF_ON
)

/**
 * Preload or pre-cache the disc image: on, the image is first copied into memory (a short wait with a bar);
 * then the game streams from memory with no hitches. Off, it starts at once but storage reads hitch the game
 * (the frame time spikes). [compressed] draws the compressed CHD variant, which needs less memory.
 */
internal fun preloadPreview(compressed: Boolean) = CustomPreview(
    drawer = { c, w, h, t, after, scene, _ ->
        val u = h / 100f
        val loop = 6f
        val lt = t % loop
        val load = if (!after) 0f else if (compressed) 0.9f else 1.6f
        val cx = sideX(w, after)
        if (lt < load) {
            EmuKit.backdrop(c, w, h)
            val k = lt / load
            Ps1Kit.sdCard(c, cx - u * 18f, h * 0.45f, u * 9f, MUTED)
            // Packets moving from storage into memory.
            for (i in 0 until 4) {
                val p = frac(lt * 1.6f + i / 4f)
                EmuKit.glow(c, cx - u * 11f + p * u * 16f, h * 0.45f, u * 1.2f, TEAL)
            }
            Ps1Kit.ram(c, cx + u * 6f, h * 0.38f, cx + u * 26f, h * 0.52f, k * (if (compressed) 0.45f else 0.9f), TEAL, if (compressed) "CHD" else "RAM", u)
            Ps1Kit.bar(c, cx - u * 22f, h * 0.7f, cx + u * 22f, h * 0.7f + u * 2.4f, k, TEAL)
            return@CustomPreview
        }
        // Reading straight from storage: every couple of seconds the game holds a frame.
        val st = lt - load
        val hitch = !after && (st % 1.3f) in 0.7f..1.2f
        val shown = if (hitch) lt - load - ((st % 1.3f) - 0.7f) else st
        scene.draw(c, w, h, shown + 1f, PLAIN_DISC)
        if (!after) {
            val a = if (hitch) 1f else 0.4f
            Ps1Kit.sdCard(c, cx + u * 15f, h * 0.32f, u * 7f, alpha(if (hitch) CORAL else MUTED, a))
        } else {
            Ps1Kit.ram(c, cx + u * 9f, h * 0.29f, cx + u * 23f, h * 0.35f, if (compressed) 0.45f else 0.9f, TEAL, null, u * 0.6f)
        }
        val ms = if (hitch) 84 else 16
        EmuKit.readout(c, cx - u * 6f, h * 0.32f, MS[ms], "ms", if (hitch) CORAL else GREEN, u, 8f)
    },
    usesScene = true,
    labels = HELP_OFF_ON
)

/**
 * Automatic disc change: a game asks for disc 2. Off, it waits on its prompt until the player swaps discs by
 * hand; on, disc 1 slides out, disc 2 slides in and the game carries on.
 */
internal val autoDiscChangePreview = CustomPreview(
    drawer = { c, w, h, t, after, scene, _ ->
        val u = h / 100f
        val loop = 5f
        val lt = t % loop
        val cx = sideX(w, after)
        if (after && lt > 3.4f) {
            scene.draw(c, w, h, lt, PLAIN_DISC)
            EmuKit.badge(c, cx, h * 0.84f, u * 5f, true, u)
            return@CustomPreview
        }
        EmuKit.backdrop(c, w, h)
        // The game's prompt: a disc with a "2" and a pulsing outline.
        val pulse = 0.5f + 0.5f * sin(t * 4f)
        val r = u * 12f
        val dy = h * 0.42f
        if (!after || lt < 1.2f) {
            Ps1Kit.disc(c, cx, dy, r, 0f, 0.35f + 0.3f * pulse)
            EmuKit.label(c, "2", cx, dy, u * 9f, alpha(INK, 0.9f))
            Ps1Kit.stroke.color = alpha(AMBER, pulse)
            Ps1Kit.stroke.strokeWidth = u * 0.8f
            c.drawCircle(cx, dy, r * 1.25f, Ps1Kit.stroke)
        } else {
            // Disc 1 slides out to the left, disc 2 slides in from the right.
            val k = ease((lt - 1.2f) / 1.6f)
            val out = cx - k * u * 40f
            val inn = cx + (1f - k) * u * 40f
            c.save()
            c.clipRect(cx - u * 28f, 0f, cx + u * 28f, h)
            Ps1Kit.disc(c, out, dy, r, lt * 3f, 1f - k)
            EmuKit.label(c, "1", out, dy, u * 7f, alpha(0xFF0B121B.toInt(), 1f - k))
            Ps1Kit.disc(c, inn, dy, r, lt * 3f, k)
            EmuKit.label(c, "2", inn, dy, u * 7f, alpha(0xFF0B121B.toInt(), k))
            c.restore()
        }
        if (!after) {
            // Still waiting: a slow hourglass of dots.
            for (i in 0 until 3) {
                val on = ((t * 2f).toInt() % 3) == i
                Ps1Kit.fill.color = alpha(INK, if (on) 0.9f else 0.25f)
                c.drawCircle(cx - u * 5f + i * u * 5f, h * 0.78f, u * 1.4f, Ps1Kit.fill)
            }
        }
    },
    usesScene = true,
    labels = HELP_OFF_ON
)

/**
 * Seek speed-up: the laser head has to travel to another track before it can read. At double speed it
 * slides there; "Infinite" puts it there at once. The seek time is shown in milliseconds.
 */
internal val seekSpeedupPreview = CustomPreview(
    layout = PreviewLayout.SideBySide,
    drawer = { c, w, h, t, after, _, _ ->
        val u = h / 100f
        EmuKit.backdrop(c, w, h)
        val cx = w * 0.36f
        val cy = h * 0.46f
        val r = h * 0.3f
        Ps1Kit.disc(c, cx, cy, r, t * 4f)
        // Seeks back and forth between an inner and an outer track.
        val period = 2.4f
        val lt = t % period
        val outward = (floor(t / period).toInt() % 2) == 0
        val travel = if (after) 0.02f else 1.6f
        val k = if (lt < travel) ease(lt / travel) else 1f
        val from = if (outward) 0.3f else 0.95f
        val to = if (outward) 0.95f else 0.3f
        val pos = from + (to - from) * k
        val hx = cx + r * pos
        // The sled rail and the head.
        // Target track.
        Ps1Kit.stroke.color = alpha(TEAL, 0.75f)
        Ps1Kit.stroke.strokeWidth = u * 0.9f
        c.drawCircle(cx, cy, r * to, Ps1Kit.stroke)
        // The sled rails under the disc and the laser head riding them.
        Ps1Kit.stroke.color = alpha(INK, 0.55f)
        Ps1Kit.stroke.strokeWidth = u * 1.1f
        c.drawLine(cx + r * 0.2f, cy - u * 4.5f, cx + r * 1.25f, cy - u * 4.5f, Ps1Kit.stroke)
        c.drawLine(cx + r * 0.2f, cy + u * 4.5f, cx + r * 1.25f, cy + u * 4.5f, Ps1Kit.stroke)
        val seeking = lt < travel
        if (seeking && !after) {
            // The distance still to cover.
            Ps1Kit.stroke.color = alpha(AMBER, 0.8f)
            Ps1Kit.stroke.strokeWidth = u * 2f
            c.drawLine(hx, cy, cx + r * to, cy, Ps1Kit.stroke)
            EmuKit.glow(c, cx + r * to, cy, u * 2.4f, AMBER, 0.8f)
        }
        Ps1Kit.fill.color = 0xFF2A3442.toInt()
        EmuKit.rect.set(hx - u * 3f, cy - u * 6f, hx + u * 3f, cy + u * 6f)
        c.drawRoundRect(EmuKit.rect, u * 1.5f, u * 1.5f, Ps1Kit.fill)
        Ps1Kit.stroke.color = if (seeking) AMBER else TEAL
        Ps1Kit.stroke.strokeWidth = u * 0.7f
        c.drawRoundRect(EmuKit.rect, u * 1.5f, u * 1.5f, Ps1Kit.stroke)
        EmuKit.glow(c, hx, cy, u * 2.4f, if (seeking) AMBER else TEAL, 1f)
        Ps1Kit.fill.color = if (seeking) AMBER else TEAL
        c.drawCircle(hx, cy, u * 1.6f, Ps1Kit.fill)
        val ms = if (after) 0 else if (seeking) (lt / travel * 270f).roundToInt() else 270
        EmuKit.readout(c, w * 0.5f, h * 0.88f, MS[ms], "ms", if (after) GREEN else AMBER, u, 8f)
    },
    labels = R.string.ecr_core_choice_none_double_speed to R.string.ecr_core_choice_infinite_instantaneous
)

/**
 * Read-ahead: the game consumes sectors at a steady pace. Without read-ahead each sector is fetched only
 * when asked for, so slow storage stalls the game; with 8 sectors buffered ahead, the reads stay ahead.
 */
internal val readaheadPreview = CustomPreview(
    layout = PreviewLayout.SideBySide,
    drawer = { c, w, h, t, after, _, d ->
        val u = h / 100f
        EmuKit.backdrop(c, w, h)
        val cells = 12
        val gap = u * 1.2f
        val cw = min((w * 0.86f - gap * (cells - 1)) / cells, u * 9f)
        val total = cells * cw + (cells - 1) * gap
        val l = (w - total) / 2f
        val top = h * 0.3f
        val pos = t * 2.4f
        val head = floor(pos).toInt()
        val stall = !after && frac(t / 1.4f) > 0.45f
        for (i in 0 until cells) {
            val x = l + i * (cw + gap)
            val sector = head + i
            val ready = if (after) i <= 8 else i == 0 && !stall
            Ps1Kit.fill.color = when {
                i == 0 && stall -> alpha(CORAL, 0.85f)
                i == 0 -> GREEN
                ready -> alpha(TEAL, 0.85f - i * 0.05f)
                else -> 0x22FFFFFF
            }
            EmuKit.rect.set(x, top, x + cw, top + cw * 1.8f)
            c.drawRoundRect(EmuKit.rect, u, u, Ps1Kit.fill)
            if (sector % 4 == 0) {
                EmuKit.label(c, MS[sector % 1000], x + cw / 2f, top + cw * 1.8f + u * 5f, u * 4.5f, alpha(MUTED, 0.9f))
            }
        }
        // The game reads at the left end.
        Ck.d = d
        Ck.arrowHead(c, l + cw / 2f, top - u * 5f, u * 3.6f, 90f, if (stall) CORAL else GREEN)
        EmuKit.readout(c, w * 0.5f, h * 0.84f, if (stall) "84" else "16", "ms", if (stall) CORAL else GREEN, u, 8f)
    },
    labels = R.string.ecr_core_choice_disabled_synchronous to R.string.ecr_core_choice_8_sectors_53kb_16ms
)

/** The read speed-up reuses the disc loading preview with the speed choices as labels. */
internal val fastLoadingPreview = fastCdvdPreview.labeled(HELP_OFF_ON)

internal val readSpeedupPreview = fastCdvdPreview.labeled(
    labels = R.string.ecr_core_choice_none_double_speed to R.string.ecr_core_choice_4x_8x_speed
)
