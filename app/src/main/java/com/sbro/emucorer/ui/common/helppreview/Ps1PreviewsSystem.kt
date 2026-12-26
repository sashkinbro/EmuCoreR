// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.common.helppreview

import android.graphics.Canvas
import android.graphics.Paint
import com.sbro.emucorer.R
import com.sbro.emucorer.ui.common.helppreview.EmuKit.AMBER
import com.sbro.emucorer.ui.common.helppreview.EmuKit.BLUE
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

// System previews for the PlayStation core: CPU modes and recompiler switches, clock speed, memory,
// video decoding, save states, logging, run-ahead, the instruction cache and CD audio.

private val PLAIN_SYS = SceneOptions()
private val NUMS = Array(201) { it.toString() }

/** A speed card: a chip with [tag], a dial at [speed] (0..1) and the percentage, centred on [cx]. */
private fun speedCard(c: Canvas, cx: Float, cy: Float, u: Float, tag: String, speed: Float, good: Boolean) {
    EmuKit.card(c, cx - u * 27f, cy - u * 11f, cx + u * 27f, cy + u * 11f, u)
    EmuKit.chip(c, cx - u * 16f, cy, u * 11f, TEAL, tag, u)
    EmuKit.gauge(c, cx + u * 4f, cy + u * 4f, u * 9f, speed.coerceIn(0f, 1f), if (good) GREEN else AMBER, u)
    val pct = (speed * 100f).roundToInt().coerceIn(0, 200)
    EmuKit.label(c, NUMS[pct], cx + u * 20f, cy - u * 1.5f, u * 8f, if (good) GREEN else AMBER)
    EmuKit.label(c, "%", cx + u * 20f, cy + u * 6f, u * 5f, alpha(INK, 0.7f))
}

/**
 * CPU execution mode: the interpreter runs the game in slow motion with the speed dial low; the recompiler
 * runs it at full speed.
 */
internal val cpuModePreview = CustomPreview(
    drawer = { c, w, h, t, after, scene, _ ->
        val u = h / 100f
        val slow = 0.38f
        val st = if (after) t else t * slow + 0.04f * sin(t * 5.3f)
        scene.draw(c, w, h, st, PLAIN_SYS)
        val speed = if (after) 1f else slow + 0.03f * sin(t * 7.1f)
        speedCard(c, sideX(w, after), h * 0.36f, u, "CPU", speed, after)
    },
    usesScene = true,
    labels = R.string.ecr_core_choice_interpreter to R.string.ecr_core_choice_recompiler
)

/** Fast memory access: the generic detour/direct-lane diagram, with the option's own choice names. */
internal val ps1FastmemPreview = fastmemPreview.labeled(
    labels = R.string.ecr_core_choice_disabled_slower to R.string.ecr_core_choice_lut_faster
)

private val laneX = FloatArray(5)

/**
 * Block linking: compiled code is cut into blocks. Off, every block returns to the dispatcher (the hub
 * below) to find the next one; on, blocks jump straight to each other and the work flows along the top.
 */
internal val blockLinkingPreview = CustomPreview(
    layout = PreviewLayout.SideBySide,
    drawer = { c, w, h, t, after, _, _ ->
        val u = h / 100f
        EmuKit.backdrop(c, w, h)
        val n = 4
        val bw = min(w * 0.17f, u * 22f)
        val gap = (w * 0.86f - n * bw) / (n - 1)
        val l = w * 0.07f
        val top = h * 0.24f
        val bh = u * 16f
        for (i in 0 until n) {
            laneX[i] = l + i * (bw + gap)
            EmuKit.block(c, laneX[i], top, laneX[i] + bw, top + bh, if (i % 2 == 0) TEAL else BLUE, u)
        }
        val hubX = w * 0.5f
        val hubY = h * 0.66f
        if (!after) {
            EmuKit.card(c, hubX - u * 10f, hubY - u * 9f, hubX + u * 10f, hubY + u * 9f, u, alpha(AMBER, 0.6f))
            EmuKit.gear(c, hubX, hubY, u * 5.5f, AMBER, t * 0.6f)
        }
        // One token of work travelling through the blocks.
        val cycle = if (after) 1.6f else 4.4f
        val p = frac(t / cycle) * n
        val i = floor(p).toInt().coerceIn(0, n - 1)
        val k = p - i
        val s = Ps1Kit.stroke
        s.strokeWidth = u * 0.6f
        for (j in 0 until n - 1) {
            val x0 = laneX[j] + bw
            val x1 = laneX[j + 1]
            if (after) {
                s.color = alpha(TEAL, 0.6f)
                c.drawLine(x0, top + bh / 2f, x1, top + bh / 2f, s)
            } else {
                s.color = alpha(AMBER, 0.45f)
                c.drawLine(laneX[j] + bw / 2f, top + bh, hubX, hubY - u * 9f, s)
                c.drawLine(hubX, hubY - u * 9f, laneX[j + 1] + bw / 2f, top + bh, s)
            }
        }
        val tx: Float
        val ty: Float
        if (k < 0.5f || i == n - 1) {
            // Running inside block i.
            tx = laneX[i] + bw * (0.15f + 0.7f * min(1f, k * 2f))
            ty = top + bh / 2f
        } else if (after) {
            val q = (k - 0.5f) * 2f
            tx = laneX[i] + bw + (laneX[i + 1] - laneX[i] - bw) * q
            ty = top + bh / 2f
        } else {
            // Down to the dispatcher and back up to the next block.
            val q = (k - 0.5f) * 2f
            if (q < 0.5f) {
                val a = q * 2f
                tx = laneX[i] + bw / 2f + (hubX - laneX[i] - bw / 2f) * a
                ty = top + bh + (hubY - u * 9f - top - bh) * a
            } else {
                val a = (q - 0.5f) * 2f
                tx = hubX + (laneX[i + 1] + bw / 2f - hubX) * a
                ty = hubY - u * 9f + (top + bh - hubY + u * 9f) * a
            }
        }
        EmuKit.glow(c, tx, ty, u * 1.8f, if (after) GREEN else AMBER)
        EmuKit.readout(c, w * 0.5f, h * 0.9f, if (after) "60" else "52", "FPS", if (after) GREEN else AMBER, u, 8f)
    },
    labels = HELP_OFF_ON
)

/**
 * Fastmem rewrite: off, a memory access that turns out to touch hardware keeps faulting into the slow
 * handler every time; on, the code is rewritten after the first fault and goes straight on afterwards.
 */
internal val fastmemRewritePreview = CustomPreview(
    layout = PreviewLayout.SideBySide,
    drawer = { c, w, h, t, after, _, _ ->
        val u = h / 100f
        EmuKit.backdrop(c, w, h)
        val y = h * 0.4f
        val codeX = w * 0.2f
        val ioX = w * 0.8f
        EmuKit.chip(c, codeX, y, u * 20f, TEAL, "CPU", u)
        EmuKit.chip(c, ioX, y, u * 20f, BLUE, "I/O", u)
        val period = 1.2f
        val n = floor(t / period).toInt()
        val p = frac(t / period)
        // After the first trip the rewritten access skips the fault.
        val faults = !after || n % 6 == 0
        val gx = w * 0.5f
        val gy = h * 0.68f
        EmuKit.card(c, gx - u * 9f, gy - u * 8f, gx + u * 9f, gy + u * 8f, u, alpha(if (faults) CORAL else MUTED, 0.6f))
        EmuKit.gear(c, gx, gy, u * 5f, if (faults) CORAL else MUTED, t * 0.5f)
        val s = Ps1Kit.stroke
        s.strokeWidth = u * 0.6f
        s.color = alpha(TEAL, 0.5f)
        c.drawLine(codeX + u * 12f, y, ioX - u * 12f, y, s)
        val x: Float
        val yy: Float
        if (faults) {
            if (p < 0.33f) { x = codeX + u * 12f + (gx - codeX - u * 12f) * p * 3f; yy = y + (gy - y) * p * 3f }
            else if (p < 0.66f) { x = gx; yy = gy }
            else { val q = (p - 0.66f) * 3f; x = gx + (ioX - u * 12f - gx) * q; yy = gy + (y - gy) * q }
        } else {
            x = codeX + u * 12f + (ioX - codeX - u * 24f) * p
            yy = y
        }
        EmuKit.glow(c, x, yy, u * 1.8f, if (faults) CORAL else GREEN)
        EmuKit.readout(c, w * 0.5f, h * 0.9f, if (after) "60" else "55", "FPS", if (after) GREEN else AMBER, u, 8f)
    },
    labels = HELP_OFF_ON
)

/**
 * Recompiler memory exceptions: off, an unaligned memory access in a game goes unnoticed and the game
 * freezes with garbage; on, the exception is raised like on the console and play goes on, a little slower.
 */
internal val memoryExceptionsPreview = CustomPreview(
    drawer = { c, w, h, t, after, scene, _ ->
        val u = h / 100f
        val loop = 4.5f
        val lt = t % loop
        val crashAt = 2.2f
        if (!after && lt > crashAt) {
            scene.draw(c, w, h, crashAt + (t - lt), PLAIN_SYS)
            EmuKit.rect.set(0f, h * 0.44f, w, h * 0.56f)
            GfxGlitch.garbage(c, EmuKit.rect, floor(lt * 2f), 24, 3, 17)
            EmuKit.badge(c, sideX(w, false), h * 0.66f, u * 7f, false, u)
        } else {
            scene.draw(c, w, h, t * (if (after) 0.97f else 1f), PLAIN_SYS)
        }
        val fps = if (after) "57" else if (lt > crashAt) "0" else "60"
        EmuKit.readout(c, sideX(w, after), h * 0.32f, fps, "FPS", if (after) GREEN else if (lt > crashAt) CORAL else GREEN, u, 8f)
    },
    usesScene = true,
    labels = HELP_OFF_ON
)

/**
 * CPU overclock: a game that slows down in busy scenes (it updates at 20 FPS here) catches up when the
 * emulated CPU runs faster.
 */
internal val overclockPreview = CustomPreview(
    drawer = { c, w, h, t, after, scene, _ ->
        val u = h / 100f
        val fps = if (after) 30f else 20f
        val st = floor(t * fps) / fps * (if (after) 1f else 0.7f)
        scene.draw(c, w, h, st, PLAIN_SYS)
        speedCard(c, sideX(w, after), h * 0.36f, u, "CPU", if (after) 2f else 1f, after)
    },
    usesScene = true,
    labelText = previewTexts("100%", "200%")
)

/**
 * 8 MB RAM: a mod that expects a development console's memory does not fit in the standard 2 MB (the bar
 * overflows); with the extra 6 MB it fits.
 */
internal val ram8mbPreview = CustomPreview(
    layout = PreviewLayout.SideBySide,
    drawer = { c, w, h, t, after, _, _ ->
        val u = h / 100f
        EmuKit.backdrop(c, w, h)
        val l = w * 0.12f
        val r = w * 0.88f
        val top = h * 0.3f
        val b = top + u * 18f
        val total = if (after) 8f else 2f
        val need = 5.2f
        val fill = ease((t % 4f) / 2.2f) * need
        Ps1Kit.ram(c, l, top, r, b, min(1f, fill / total), if (fill > total) CORAL else TEAL, if (after) "8 MB" else "2 MB", u)
        if (fill > total) {
            // What does not fit spills off the end.
            Ps1Kit.fill.color = alpha(CORAL, 0.35f + 0.25f * sin(t * 6f))
            EmuKit.rect.set(r, top, min(w * 0.98f, r + (fill - total) * u * 3f), b)
            c.drawRoundRect(EmuKit.rect, u, u, Ps1Kit.fill)
        }
        Ps1Kit.file(c, w * 0.5f, h * 0.7f, u * 15f, "MOD", AMBER)
        if ((t % 4f) > 2.3f) EmuKit.badge(c, w * 0.5f + u * 18f, h * 0.6f, u * 6f, after, u)
    },
    labels = HELP_OFF_ON
)

/**
 * Old video decoder routines: the same full-motion video decoded by the newer routines (smooth shading,
 * the default for most games) or by the older ones (flatter blocks that some games and texture packs need).
 */
internal val oldMdecPreview = CustomPreview(
    drawer = { c, w, h, t, after, scene, _ ->
        scene.draw(c, w, h, t, PLAIN_SYS)
        if (after) {
            val blocks = Ps1Kit.render(scene, "mdec", w / 8f, h / 8f, t, PLAIN_SYS)
            c.saveLayerAlpha(0f, 0f, w, h, 110)
            Ps1Kit.blit(c, blocks, 0f, 0f, w, h, filtered = false)
            c.restore()
        }
        EmuKit.readout(c, sideX(w, after), h * 0.32f, "MDEC", null, if (after) AMBER else TEAL, h / 100f, 7f)
    },
    usesScene = true,
    labels = HELP_OFF_ON
)

private val SIZE_TEXT = arrayOf("4.1", "1.3")
private val TIME_TEXT = arrayOf("0.1", "0.6")

/** Save state compression: uncompressed states save instantly but are big; high compression is small but slower. */
internal val stateCompressionPreview = CustomPreview(
    layout = PreviewLayout.SideBySide,
    drawer = { c, w, h, t, after, _, d ->
        val u = h / 100f
        EmuKit.backdrop(c, w, h)
        val i = if (after) 1 else 0
        val lt = t % 3f
        val dur = if (after) 1.3f else 0.35f
        val k = ease(lt / dur)
        Ck.d = d
        Ck.icon(c, Ck.ICON_SAVE, w * 0.22f, h * 0.36f, u * 16f, TEAL)
        Ps1Kit.bar(c, w * 0.38f, h * 0.33f, w * 0.88f, h * 0.33f + u * 6f, k * (if (after) 0.32f else 1f), if (after) GREEN else AMBER)
        EmuKit.readout(c, w * 0.3f, h * 0.72f, SIZE_TEXT[i], "MB", if (after) GREEN else AMBER, u, 8f)
        EmuKit.readout(c, w * 0.7f, h * 0.72f, TIME_TEXT[i], "s", if (after) AMBER else GREEN, u, 8f)
    },
    labels = R.string.ecr_core_choice_uncompressed to R.string.ecr_core_choice_deflate_high
)

private val LOG_TAGS = arrayOf("I", "I", "W", "I", "E", "I", "I", "W")
private val LOG_COLORS = intArrayOf(TEAL, TEAL, AMBER, TEAL, CORAL, TEAL, TEAL, AMBER)

/** Log level: "None" writes nothing; "Information" fills the log with info, warnings and errors. */
internal val logLevelPreview = CustomPreview(
    layout = PreviewLayout.SideBySide,
    drawer = { c, w, h, t, after, _, _ ->
        val u = h / 100f
        EmuKit.backdrop(c, w, h)
        val l = w * 0.1f
        val r = w * 0.9f
        val top = h * 0.2f
        val b = h * 0.86f
        EmuKit.card(c, l, top, r, b, u)
        if (!after) {
            EmuKit.label(c, "0", w * 0.5f, (top + b) / 2f, u * 14f, alpha(MUTED, 0.6f))
            return@CustomPreview
        }
        c.save()
        c.clipRect(l, top + u, r, b - u)
        val lineH = u * 8.5f
        val scroll = t * 1.8f
        val first = floor(scroll).toInt()
        for (k in 0 until 9) {
            val n = first + k
            val y = b - u * 4f - (k - frac(scroll)) * lineH
            val idx = n % LOG_TAGS.size
            EmuKit.label(c, LOG_TAGS[idx], l + u * 5f, y, u * 5f, LOG_COLORS[idx])
            Ps1Kit.fill.color = alpha(INK, 0.22f)
            val len = (0.35f + 0.5f * EmuKit.hash(n)) * (r - l - u * 16f)
            EmuKit.rect.set(l + u * 10f, y - u * 1.2f, l + u * 10f + len, y + u * 1.2f)
            c.drawRoundRect(EmuKit.rect, u, u, Ps1Kit.fill)
        }
        c.restore()
    },
    labels = R.string.ecr_core_choice_none to R.string.ecr_core_choice_information
)

/**
 * Run-ahead: a button press reaches the picture after a few frames of the game's own delay. Two frames of
 * run-ahead show the result two frames sooner; the press-to-picture time is shown in milliseconds.
 */
internal val runaheadPreview = CustomPreview(
    layout = PreviewLayout.SideBySide,
    drawer = { c, w, h, t, after, _, d ->
        val u = h / 100f
        EmuKit.backdrop(c, w, h)
        val frames = 6
        val delay = if (after) 1 else 3
        val gap = u * 1.4f
        val fw = min((w * 0.84f - gap * (frames - 1)) / frames, u * 14f)
        val total = frames * fw + gap * (frames - 1)
        val l = (w - total) / 2f
        val top = h * 0.34f
        val lt = t % 3f
        val cur = min(frames - 1, (lt / 0.35f).toInt())
        for (i in 0 until frames) {
            val x = l + i * (fw + gap)
            val reached = i <= cur
            val reacted = i >= delay + 1
            Ps1Kit.fill.color = when {
                !reached -> 0x18FFFFFF
                reacted -> alpha(GREEN, 0.8f)
                else -> alpha(BLUE, 0.55f)
            }
            EmuKit.rect.set(x, top, x + fw, top + fw * 0.8f)
            c.drawRoundRect(EmuKit.rect, u, u, Ps1Kit.fill)
        }
        // The press lands on the first frame.
        Ck.d = d
        Ck.faceButton(c, l + fw / 2f, top - u * 11f, u * 7f, Ck.CROSS, 1f, if (lt < 0.4f) 1f else 0f)
        val ms = (delay + 1) * 16 + (if (after) 1 else 2)
        EmuKit.readout(c, w * 0.5f, h * 0.8f, NUMS[ms.coerceAtMost(200)], "ms", if (after) GREEN else AMBER, u, 8f)
    },
    labels = R.string.ecr_core_choice_0_frames_disabled to R.string.ecr_core_choice_2_frames
)

/** Rewind: off, the game only goes on; on, it runs back over the frames of the last seconds and goes on from there. */
internal val rewindPreview = CustomPreview(
    layout = PreviewLayout.SideBySide,
    drawer = { c, w, h, t, after, _, _ ->
        val u = h / 100f
        EmuKit.backdrop(c, w, h)
        val frames = 7
        val gap = u * 1.4f
        val fw = min((w * 0.84f - gap * (frames - 1)) / frames, u * 13f)
        val l = (w - (frames * fw + gap * (frames - 1))) / 2f
        val top = h * 0.4f
        val lt = t % 4f
        val back = after && lt in 2f..3.2f
        val at = when {
            lt < 2f -> lt / 2f * (frames - 1)
            !after -> (frames - 1).toFloat()
            back -> (frames - 1) - (lt - 2f) / 1.2f * (frames - 3)
            else -> 2f + (lt - 3.2f) / 0.8f * 1.6f
        }
        for (i in 0 until frames) {
            val x = l + i * (fw + gap)
            Ps1Kit.fill.color = when {
                i > at + 0.5f -> 0x18FFFFFF
                back -> alpha(AMBER, 0.75f)
                else -> alpha(BLUE, 0.55f)
            }
            EmuKit.rect.set(x, top, x + fw, top + fw * 0.8f)
            c.drawRoundRect(EmuKit.rect, u, u, Ps1Kit.fill)
        }
        val color = if (back) AMBER else GREEN
        Ps1Kit.fill.color = color
        val x = l + at * (fw + gap) + fw / 2f
        EmuKit.rect.set(x - u * 0.8f, top - u * 5f, x + u * 0.8f, top + fw * 0.8f + u * 5f)
        c.drawRoundRect(EmuKit.rect, u, u, Ps1Kit.fill)
        EmuKit.label(c, if (back) "\u25C0\u25C0" else "\u25B6", w * 0.5f, h * 0.8f, u * 9f, color)
    },
    labels = HELP_OFF_ON
)

/**
 * Instruction cache: off, the game runs a touch faster but a timing-sensitive scene glitches; on, the small
 * cache inside the CPU is emulated and the scene plays correctly.
 */
internal val icachePreview = CustomPreview(
    drawer = { c, w, h, t, after, scene, _ ->
        val u = h / 100f
        scene.draw(c, w, h, t, PLAIN_SYS)
        if (!after && (t % 2.2f) in 1.3f..1.7f) {
            EmuKit.rect.set(0f, h * 0.52f, w, h * 0.64f)
            GfxGlitch.garbage(c, EmuKit.rect, t, 30, 3, 5)
        }
        val cx = sideX(w, after)
        val cy = h * 0.34f
        EmuKit.card(c, cx - u * 18f, cy - u * 10f, cx + u * 18f, cy + u * 10f, u)
        EmuKit.chip(c, cx - u * 7f, cy, u * 12f, TEAL, "CPU", u)
        Ps1Kit.fill.color = if (after) GREEN else 0x33FFFFFF
        EmuKit.rect.set(cx + u * 3f, cy - u * 5.5f, cx + u * 14f, cy + u * 5.5f)
        c.drawRoundRect(EmuKit.rect, u, u, Ps1Kit.fill)
        EmuKit.label(c, "I$", cx + u * 8.5f, cy, u * 5.5f, if (after) 0xFF0B121B.toInt() else MUTED)
    },
    usesScene = true,
    labels = HELP_OFF_ON
)

/** CD audio: on, the soundtrack tracks on the disc flow to the speaker as notes; off, the speaker is silent. */
internal val cddaPreview = CustomPreview(
    drawer = { c, w, h, t, after, _, _ ->
        val u = h / 100f
        EmuKit.backdrop(c, w, h)
        val cx = sideX(w, after)
        val cy = h * 0.5f
        Ps1Kit.disc(c, cx - u * 20f, cy, u * 13f, t * 3f)
        // Speaker.
        val sx = cx + u * 8f
        Ps1Kit.fill.color = alpha(INK, 0.9f)
        EmuKit.rect.set(sx - u * 4f, cy - u * 4f, sx, cy + u * 4f)
        c.drawRect(EmuKit.rect, Ps1Kit.fill)
        EmuKit.path.reset()
        EmuKit.path.moveTo(sx, cy - u * 4f)
        EmuKit.path.lineTo(sx + u * 7f, cy - u * 9f)
        EmuKit.path.lineTo(sx + u * 7f, cy + u * 9f)
        EmuKit.path.lineTo(sx, cy + u * 4f)
        EmuKit.path.close()
        c.drawPath(EmuKit.path, Ps1Kit.fill)
        if (after) {
            for (i in 0 until 3) {
                val p = frac(t * 0.8f + i / 3f)
                val x = cx - u * 8f + p * u * 16f
                val y = cy - u * 10f - sin(p * 3.14f) * u * 8f
                note(c, x, y, u * 2.2f, alpha(TEAL, 1f - p * 0.6f))
            }
            for (k in 0 until 2) {
                val rr = u * (11f + k * 5f) + sin(t * 6f) * u
                Ps1Kit.stroke.color = alpha(TEAL, 0.6f - k * 0.2f)
                Ps1Kit.stroke.strokeWidth = u * 0.8f
                EmuKit.rect.set(sx - rr, cy - rr, sx + rr, cy + rr)
                c.drawArc(EmuKit.rect, -40f, 80f, false, Ps1Kit.stroke)
            }
        } else {
            Ps1Kit.stroke.color = CORAL
            Ps1Kit.stroke.strokeWidth = u * 1f
            c.drawLine(sx + u * 11f, cy - u * 4f, sx + u * 19f, cy + u * 4f, Ps1Kit.stroke)
            c.drawLine(sx + u * 11f, cy + u * 4f, sx + u * 19f, cy - u * 4f, Ps1Kit.stroke)
        }
        EmuKit.readout(c, cx, h * 0.86f, "CD-DA", null, if (after) TEAL else MUTED, u, 6.5f)
    },
    labels = HELP_OFF_ON
)

/** A musical eighth note. */
private fun note(c: Canvas, x: Float, y: Float, s: Float, color: Int) {
    Ps1Kit.fill.style = Paint.Style.FILL
    Ps1Kit.fill.color = color
    EmuKit.rect.set(x - s, y - s * 0.7f, x + s, y + s * 0.7f)
    c.drawOval(EmuKit.rect, Ps1Kit.fill)
    Ps1Kit.stroke.color = color
    Ps1Kit.stroke.strokeWidth = s * 0.4f
    c.drawLine(x + s * 0.85f, y, x + s * 0.85f, y - s * 3.2f, Ps1Kit.stroke)
    c.drawLine(x + s * 0.85f, y - s * 3.2f, x + s * 2f, y - s * 2.4f, Ps1Kit.stroke)
}
