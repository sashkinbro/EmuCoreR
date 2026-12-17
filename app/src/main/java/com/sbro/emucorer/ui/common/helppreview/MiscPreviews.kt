package com.sbro.emucorer.ui.common.helppreview

import android.graphics.Canvas
import android.graphics.Path
import android.graphics.RectF
import com.sbro.emucorer.R
import kotlin.math.abs
import kotlin.math.cos
import kotlin.math.max
import kotlin.math.min
import kotlin.math.sin

/**
 * Help previews for the options that had none yet: auto-save on exit / auto-load on start, frame generation
 * (optical-flow scale, performance mode), the startup performance profile, the BIOS folder, the emulator data
 * location, the per-game screen tuning section, the theme manager and the per-game hardcore override. The
 * network options live in MiscPreviewsNet.kt. Everything is drawn with the controls kit ([Ck]) plus the
 * small glyphs in [MiscKit].
 */
internal val miscPreviews: List<Pair<Int, CustomPreview>> by lazy {
    val offOn = R.string.help_preview_off to R.string.help_preview_on
    val side = PreviewLayout.SideBySide
    listOf(
        R.string.emulation_auto_save_on_exit_desc to CustomPreview(autoSaveOnExitDrawer, layout = side, labels = offOn),
        R.string.emulation_auto_load_on_start_desc to CustomPreview(autoLoadOnStartDrawer, layout = side, labels = offOn),
        R.string.emulator_data_location_description to CustomPreview(
            dataLocationDrawer, layout = side,
            labels = R.string.emulator_data_location_internal to R.string.emulator_data_location_sd_card
        )
    )
}

private const val PIF = 3.1415927f

/** Small shared glyphs and helpers for the misc previews; drawn with the [Ck] paints, so nothing allocates. */
internal object MiscKit {
    val box = RectF()
    val box2 = RectF()
    private val clip = Path()

    fun rr(c: Canvas, l: Float, t: Float, r: Float, b: Float, rad: Float, color: Int) {
        box.set(l, t, r, b)
        Ck.fill.color = color
        c.drawRoundRect(box, rad, rad, Ck.fill)
    }

    fun rrStroke(c: Canvas, l: Float, t: Float, r: Float, b: Float, rad: Float, color: Int, width: Float) {
        box.set(l, t, r, b)
        Ck.stroke.color = color
        Ck.stroke.strokeWidth = width
        c.drawRoundRect(box, rad, rad, Ck.stroke)
    }

    fun line(c: Canvas, x0: Float, y0: Float, x1: Float, y1: Float, color: Int, width: Float) {
        Ck.stroke.color = color
        Ck.stroke.strokeWidth = width
        c.drawLine(x0, y0, x1, y1, Ck.stroke)
    }

    fun dot(c: Canvas, x: Float, y: Float, r: Float, color: Int) {
        Ck.fill.color = color
        c.drawCircle(x, y, r, Ck.fill)
    }

    fun ring(c: Canvas, x: Float, y: Float, r: Float, color: Int, width: Float) {
        Ck.stroke.color = color
        Ck.stroke.strokeWidth = width
        c.drawCircle(x, y, r, Ck.stroke)
    }

    /** Eased 0 → 1 while [p] goes from [a] to [b]. */
    fun span(p: Float, a: Float, b: Float) = Ck.ease((p - a) / (b - a))

    /** A connection: lit and solid when [on], a grey dashed line when off. */
    fun link(c: Canvas, x0: Float, y0: Float, x1: Float, y1: Float, on: Boolean, color: Int = Ck.TEAL, a: Float = 1f) {
        if (on) {
            line(c, x0, y0, x1, y1, Ck.alpha(color, 0.18f * a), 7f * Ck.d)
            line(c, x0, y0, x1, y1, Ck.alpha(color, 0.8f * a), 2f * Ck.d)
        } else {
            Ck.stroke.pathEffect = Ck.dashed()
            line(c, x0, y0, x1, y1, Ck.alpha(Ck.MUTED, 0.55f * a), 1.6f * Ck.d)
            Ck.stroke.pathEffect = null
        }
    }

    /** One data packet [k] (0..1) of the way from (x0, y0) to (x1, y1). */
    fun packet(c: Canvas, x0: Float, y0: Float, x1: Float, y1: Float, k: Float, s: Float, color: Int, a: Float = 1f) {
        if (a <= 0.02f) return
        val x = Ck.lerp(x0, x1, k)
        val y = Ck.lerp(y0, y1, k)
        Ck.glow(c, x, y, s, color, a)
        rr(c, x - s * 0.62f, y - s * 0.62f, x + s * 0.62f, y + s * 0.62f, s * 0.26f, Ck.alpha(color, a))
        rr(c, x - s * 0.3f, y - s * 0.3f, x + s * 0.3f, y + s * 0.3f, s * 0.12f, Ck.alpha(Ck.WHITE, 0.55f * a))
    }

    /** A steady stream of [n] packets along a link, fading in and out at its ends. */
    fun stream(c: Canvas, x0: Float, y0: Float, x1: Float, y1: Float, t: Float, s: Float, color: Int, n: Int = 3, speed: Float = 0.6f, a: Float = 1f) {
        for (i in 0 until n) {
            val k = Ck.frac(t * speed + i / n.toFloat())
            packet(c, x0, y0, x1, y1, k, s, color, a * min(1f, sin(k * PIF) * 2.2f))
        }
    }

    /** A labelled packet: a pill with a short token ("?", "IP", "DNS") travelling along a line. */
    fun note(c: Canvas, x0: Float, y0: Float, x1: Float, y1: Float, k: Float, s: String, size: Float, color: Int, a: Float) {
        if (a <= 0.02f) return
        val x = Ck.lerp(x0, x1, k)
        val y = Ck.lerp(y0, y1, k)
        Ck.glow(c, x, y, size, color, a * 0.8f)
        Ck.text.textSize = size
        val tw = Ck.text.measureText(s)
        rr(c, x - tw / 2f - size * 0.5f, y - size * 0.78f, x + tw / 2f + size * 0.5f, y + size * 0.78f, size * 0.5f, Ck.alpha(color, a))
        Ck.label(c, s, x, y, size, Ck.alpha(0xFF0B1118.toInt(), a))
    }

    /** A globe: the internet. */
    fun globe(c: Canvas, cx: Float, cy: Float, r: Float, color: Int, a: Float = 1f) {
        dot(c, cx, cy, r, Ck.alpha(0xFF0E151F.toInt(), 0.9f * a))
        val sw = max(1.2f * Ck.d, r * 0.07f)
        ring(c, cx, cy, r, Ck.alpha(color, a), sw)
        Ck.stroke.strokeWidth = sw * 0.75f
        Ck.stroke.color = Ck.alpha(color, 0.6f * a)
        box.set(cx - r * 0.45f, cy - r, cx + r * 0.45f, cy + r)
        c.drawOval(box, Ck.stroke)
        c.drawLine(cx, cy - r, cx, cy + r, Ck.stroke)
        c.drawLine(cx - r, cy, cx + r, cy, Ck.stroke)
        val k = r * 0.5f
        val half = r * 0.866f
        c.drawLine(cx - half, cy - k, cx + half, cy - k, Ck.stroke)
        c.drawLine(cx - half, cy + k, cx + half, cy + k, Ck.stroke)
    }

    /** Wi-Fi: a dot under three arcs; [s] is about its height. */
    fun wifi(c: Canvas, cx: Float, cy: Float, s: Float, color: Int, a: Float = 1f) {
        val bx = cx
        val by = cy + s * 0.42f
        dot(c, bx, by, s * 0.09f, Ck.alpha(color, a))
        Ck.stroke.color = Ck.alpha(color, a)
        Ck.stroke.strokeWidth = max(1.3f * Ck.d, s * 0.1f)
        for (i in 1..3) {
            val r = s * 0.28f * i
            box.set(bx - r, by - r, bx + r, by + r)
            c.drawArc(box, -135f, 90f, false, Ck.stroke)
        }
    }

    /** Mobile data: four signal bars. */
    fun cellBars(c: Canvas, cx: Float, cy: Float, s: Float, color: Int, a: Float = 1f) {
        val bw = s * 0.17f
        val gap = s * 0.08f
        val left = cx - (bw * 4f + gap * 3f) / 2f
        for (i in 0 until 4) {
            val x = left + i * (bw + gap)
            val top = cy + s * 0.45f - s * (0.3f + 0.22f * i)
            rr(c, x, top, x + bw, cy + s * 0.45f, bw * 0.3f, Ck.alpha(color, a))
        }
    }

    /** VPN: a shield with a keyhole. */
    fun shield(c: Canvas, cx: Float, cy: Float, s: Float, color: Int, a: Float = 1f) {
        val p = Ck.path
        p.reset()
        p.moveTo(cx, cy - s * 0.55f)
        p.lineTo(cx + s * 0.45f, cy - s * 0.38f)
        p.cubicTo(cx + s * 0.45f, cy + s * 0.05f, cx + s * 0.3f, cy + s * 0.38f, cx, cy + s * 0.56f)
        p.cubicTo(cx - s * 0.3f, cy + s * 0.38f, cx - s * 0.45f, cy + s * 0.05f, cx - s * 0.45f, cy - s * 0.38f)
        p.close()
        Ck.fill.color = Ck.alpha(color, 0.2f * a)
        c.drawPath(p, Ck.fill)
        Ck.stroke.color = Ck.alpha(color, a)
        Ck.stroke.strokeWidth = max(1.3f * Ck.d, s * 0.09f)
        c.drawPath(p, Ck.stroke)
        dot(c, cx, cy - s * 0.04f, s * 0.1f, Ck.alpha(color, a))
        line(c, cx, cy - s * 0.04f, cx, cy + s * 0.18f, Ck.alpha(color, a), s * 0.08f)
    }

    /** A rack server; [alive] blinks its lights, a dead one stays dark. */
    fun server(c: Canvas, cx: Float, cy: Float, s: Float, color: Int, alive: Boolean, t: Float, a: Float = 1f) {
        for (i in 0 until 3) {
            val top = cy - s * 0.5f + i * s * 0.35f
            rr(c, cx - s * 0.6f, top, cx + s * 0.6f, top + s * 0.29f, s * 0.07f, Ck.alpha(0xFF1A2230.toInt(), a))
            rrStroke(c, cx - s * 0.6f, top, cx + s * 0.6f, top + s * 0.29f, s * 0.07f, Ck.alpha(color, 0.7f * a), max(1f, s * 0.035f))
            val on = alive && sin(t * 6f + i * 2.1f) > -0.3f
            dot(c, cx - s * 0.42f, top + s * 0.145f, s * 0.05f, Ck.alpha(if (on) color else 0xFF3A4452.toInt(), a))
            line(c, cx - s * 0.2f, top + s * 0.145f, cx + s * 0.45f, top + s * 0.145f, Ck.alpha(Ck.WHITE, 0.12f * a), s * 0.05f)
        }
    }

    /** A portrait phone; leaves its display in [Ck.screen]. [ph] is its height. */
    fun phone(c: Canvas, cx: Float, cy: Float, ph: Float, a: Float = 1f, rim: Int = Ck.BODY_RIM) {
        val pw = ph * 0.52f
        rr(c, cx - pw / 2f, cy - ph / 2f + ph * 0.03f, cx + pw / 2f, cy + ph / 2f + ph * 0.03f, pw * 0.16f, Ck.alpha(Ck.BLACK, 0.35f * a))
        rr(c, cx - pw / 2f, cy - ph / 2f, cx + pw / 2f, cy + ph / 2f, pw * 0.16f, Ck.alpha(Ck.BODY, a))
        rrStroke(c, cx - pw / 2f, cy - ph / 2f, cx + pw / 2f, cy + ph / 2f, pw * 0.16f, Ck.alpha(rim, a), 1.4f * Ck.d)
        Ck.screen.set(cx - pw / 2f + pw * 0.07f, cy - ph / 2f + ph * 0.06f, cx + pw / 2f - pw * 0.07f, cy + ph / 2f - ph * 0.06f)
        Ck.fill.color = Ck.alpha(Ck.SCREEN, a)
        c.drawRoundRect(Ck.screen, pw * 0.08f, pw * 0.08f, Ck.fill)
    }

    /** The miniature game picture in [r] (rounded), with a hopping hero; [t] < 0 freezes it. */
    fun game(c: Canvas, r: RectF, t: Float, a: Float, rad: Float = 0f) {
        if (a <= 0.01f) return
        c.save()
        clip.reset()
        clip.addRoundRect(r, rad, rad, Path.Direction.CW)
        c.clipPath(clip)
        Ck.miniGame(c, r, a)
        val tt = if (t < 0f) 1.3f else t
        val ground = r.top + r.height() * 0.62f
        val hr = r.height() * 0.07f
        val hx = r.left + r.width() * (0.12f + 0.76f * Ck.frac(tt * 0.22f))
        val hy = ground - hr - abs(sin(tt * 4.5f)) * r.height() * 0.16f
        dot(c, hx, hy, hr, Ck.alpha(Ck.WHITE, a))
        dot(c, hx + hr * 0.35f, hy - hr * 0.2f, hr * 0.28f, Ck.alpha(0xFF0B1118.toInt(), a))
        c.restore()
    }

    /** A clock face: the auto in auto-save. */
    fun clock(c: Canvas, cx: Float, cy: Float, r: Float, color: Int, t: Float, a: Float = 1f) {
        ring(c, cx, cy, r, Ck.alpha(color, a), max(1.2f * Ck.d, r * 0.16f))
        val ang = t * 1.6f
        line(c, cx, cy, cx + cos(ang) * r * 0.62f, cy + sin(ang) * r * 0.62f, Ck.alpha(color, a), max(1.2f * Ck.d, r * 0.14f))
        line(c, cx, cy, cx, cy - r * 0.45f, Ck.alpha(color, a), max(1.2f * Ck.d, r * 0.14f))
    }

    /** A folder; [s] is about its width. */
    fun folder(c: Canvas, cx: Float, cy: Float, s: Float, color: Int, a: Float = 1f) {
        val hw = s / 2f
        val hh = s * 0.36f
        rr(c, cx - hw, cy - hh - s * 0.1f, cx - hw + s * 0.42f, cy - hh + s * 0.1f, s * 0.06f, Ck.alpha(Ck.mixColor(color, Ck.BLACK, 0.3f), a))
        rr(c, cx - hw, cy - hh, cx + hw, cy + hh, s * 0.08f, Ck.alpha(color, a))
        rr(c, cx - hw, cy - hh + s * 0.14f, cx + hw, cy + hh, s * 0.08f, Ck.alpha(Ck.mixColor(color, Ck.WHITE, 0.15f), a))
    }

    /** A chip (a BIOS image) with pins and a short token on it. */
    fun chip(c: Canvas, cx: Float, cy: Float, s: Float, color: Int, token: String, a: Float = 1f) {
        val hw = s * 0.5f
        val hh = s * 0.38f
        for (i in 0 until 4) {
            val y = cy - hh * 0.75f + i * hh * 0.5f
            line(c, cx - hw - s * 0.1f, y, cx + hw + s * 0.1f, y, Ck.alpha(0xFFB8C0CC.toInt(), 0.8f * a), max(1f, s * 0.05f))
        }
        rr(c, cx - hw, cy - hh, cx + hw, cy + hh, s * 0.08f, Ck.alpha(Ck.mixColor(color, Ck.BLACK, 0.55f), a))
        rrStroke(c, cx - hw, cy - hh, cx + hw, cy + hh, s * 0.08f, Ck.alpha(color, a), max(1.2f * Ck.d, s * 0.05f))
        Ck.label(c, token, cx, cy, s * 0.3f, Ck.alpha(Ck.mixColor(color, Ck.WHITE, 0.5f), a))
    }

    /** A game disc spinning at [t]. */
    fun disc(c: Canvas, cx: Float, cy: Float, r: Float, t: Float, tint: Int, a: Float = 1f) {
        dot(c, cx, cy, r, Ck.alpha(0xFFB7C3D3.toInt(), a))
        Ck.fill.color = Ck.alpha(tint, 0.55f * a)
        box.set(cx - r, cy - r, cx + r, cy + r)
        val ang = t * 140f
        c.drawArc(box, ang, 70f, true, Ck.fill)
        c.drawArc(box, ang + 180f, 70f, true, Ck.fill)
        ring(c, cx, cy, r, Ck.alpha(Ck.WHITE, 0.5f * a), max(1f, r * 0.05f))
        dot(c, cx, cy, r * 0.3f, Ck.alpha(0xFF6E7A8A.toInt(), a))
        dot(c, cx, cy, r * 0.12f, Ck.alpha(0xFF0B1118.toInt(), a))
    }

    /** A memory card. */
    fun memoryCard(c: Canvas, cx: Float, cy: Float, s: Float, color: Int, a: Float = 1f) {
        val hw = s * 0.34f
        val hh = s * 0.48f
        rr(c, cx - hw, cy - hh, cx + hw, cy + hh, s * 0.07f, Ck.alpha(0xFF2E3644.toInt(), a))
        rrStroke(c, cx - hw, cy - hh, cx + hw, cy + hh, s * 0.07f, Ck.alpha(color, a), max(1f, s * 0.05f))
        rr(c, cx - hw * 0.7f, cy - hh * 0.35f, cx + hw * 0.7f, cy + hh * 0.25f, s * 0.04f, Ck.alpha(color, 0.75f * a))
        for (i in 0 until 4) {
            val x = cx - hw * 0.6f + i * hw * 0.4f
            line(c, x, cy + hh * 0.55f, x, cy + hh * 0.85f, Ck.alpha(Ck.GOLD, a), max(1f, s * 0.05f))
        }
    }

    /** A trophy cup. */
    fun trophy(c: Canvas, cx: Float, cy: Float, s: Float, color: Int, a: Float = 1f) {
        val p = Ck.path
        p.reset()
        p.moveTo(cx - s * 0.36f, cy - s * 0.45f)
        p.lineTo(cx + s * 0.36f, cy - s * 0.45f)
        p.cubicTo(cx + s * 0.36f, cy + s * 0.05f, cx + s * 0.15f, cy + s * 0.18f, cx, cy + s * 0.18f)
        p.cubicTo(cx - s * 0.15f, cy + s * 0.18f, cx - s * 0.36f, cy + s * 0.05f, cx - s * 0.36f, cy - s * 0.45f)
        p.close()
        Ck.fill.color = Ck.alpha(color, a)
        c.drawPath(p, Ck.fill)
        Ck.stroke.color = Ck.alpha(color, a)
        Ck.stroke.strokeWidth = max(1.2f * Ck.d, s * 0.07f)
        box.set(cx - s * 0.55f, cy - s * 0.4f, cx - s * 0.2f, cy - s * 0.05f)
        c.drawArc(box, 90f, 180f, false, Ck.stroke)
        box.set(cx + s * 0.2f, cy - s * 0.4f, cx + s * 0.55f, cy - s * 0.05f)
        c.drawArc(box, -90f, 180f, false, Ck.stroke)
        rr(c, cx - s * 0.06f, cy + s * 0.15f, cx + s * 0.06f, cy + s * 0.36f, 0f, Ck.alpha(color, a))
        rr(c, cx - s * 0.28f, cy + s * 0.34f, cx + s * 0.28f, cy + s * 0.46f, s * 0.04f, Ck.alpha(color, a))
    }

    /** An hourglass whose sand runs with [t]. */
    fun hourglass(c: Canvas, cx: Float, cy: Float, s: Float, color: Int, t: Float, a: Float = 1f) {
        val k = Ck.frac(t * 0.5f)
        val p = Ck.path
        Ck.stroke.color = Ck.alpha(color, a)
        Ck.stroke.strokeWidth = max(1.2f * Ck.d, s * 0.08f)
        p.reset()
        p.moveTo(cx - s * 0.32f, cy - s * 0.45f)
        p.lineTo(cx + s * 0.32f, cy - s * 0.45f)
        p.lineTo(cx - s * 0.32f, cy + s * 0.45f)
        p.lineTo(cx + s * 0.32f, cy + s * 0.45f)
        p.close()
        c.drawPath(p, Ck.stroke)
        // Sand: shrinking on top, growing below.
        val top = 0.38f * (1f - k)
        p.reset()
        p.moveTo(cx - s * 0.32f * top / 0.45f * 0.9f, cy - s * top)
        p.lineTo(cx + s * 0.32f * top / 0.45f * 0.9f, cy - s * top)
        p.lineTo(cx, cy)
        p.close()
        Ck.fill.color = Ck.alpha(color, 0.8f * a)
        c.drawPath(p, Ck.fill)
        val bot = 0.38f * k
        p.reset()
        p.moveTo(cx - s * 0.28f, cy + s * 0.43f)
        p.lineTo(cx + s * 0.28f, cy + s * 0.43f)
        p.lineTo(cx + s * 0.28f * (1f - bot), cy + s * (0.43f - bot))
        p.lineTo(cx - s * 0.28f * (1f - bot), cy + s * (0.43f - bot))
        p.close()
        c.drawPath(p, Ck.fill)
    }

    /** A toggle switch; [on] 0..1 slides the knob and lights the track. */
    fun switch(c: Canvas, cx: Float, cy: Float, s: Float, on: Float, color: Int, a: Float = 1f) {
        val hw = s * 0.5f
        val hh = s * 0.27f
        rr(c, cx - hw, cy - hh, cx + hw, cy + hh, hh, Ck.alpha(Ck.mixColor(0xFF2A3341.toInt(), color, on), a))
        val kx = Ck.lerp(cx - hw + hh, cx + hw - hh, on)
        dot(c, kx, cy, hh * 0.78f, Ck.alpha(Ck.WHITE, a))
    }

    /** An arrow head of a dashed hint arrow; draws the whole arrow dimmed or lit. */
    fun hint(c: Canvas, x0: Float, y0: Float, x1: Float, y1: Float, lit: Float) {
        Ck.arrow(c, x0, y0, x1, y1, Ck.alpha(Ck.mixColor(Ck.WHITE, Ck.TEAL, lit), 0.3f + 0.6f * lit), (1.8f + 0.8f * lit) * Ck.d)
    }

    /** Draws the dashed outline of an empty slot. */
    fun empty(c: Canvas, l: Float, t: Float, r: Float, b: Float, rad: Float, color: Int) {
        Ck.stroke.pathEffect = Ck.dashed()
        rrStroke(c, l, t, r, b, rad, color, 1.5f * Ck.d)
        Ck.stroke.pathEffect = null
    }
}

// ---- Auto-save on exit / auto-load on start ------------------------------------------------------------

/** The auto-save slot: a save (or load) icon with a clock above a thumbnail; [filled] shows the saved picture. */
private fun autoSlot(c: Canvas, l: Float, t: Float, r: Float, b: Float, u: Float, time: Float, filled: Float, load: Boolean, lit: Float, dim: Float = 0f) {
    val a = 1f - 0.55f * dim
    if (lit > 0f) Ck.glow(c, (l + r) / 2f, (t + b) / 2f, (r - l) * 0.45f, Ck.TEAL, lit * 0.5f)
    Ck.card(c, l, t, r, b, u * 4f, a)
    if (lit > 0f) MiscKit.rrStroke(c, l, t, r, b, u * 4f, Ck.alpha(Ck.TEAL, lit), 1.6f * Ck.d)
    Ck.icon(c, if (load) Ck.ICON_LOAD else Ck.ICON_SAVE, l + u * 7.5f, t + u * 7.5f, u * 4.4f, Ck.INK, 0.9f * a)
    MiscKit.clock(c, l + u * 18.5f, t + u * 7.5f, u * 4.2f, Ck.AMBER, time, a)
    val tl = l + u * 4f
    val tt = t + u * 15f
    val tr = r - u * 4f
    val tb = b - u * 4f
    if (filled < 1f) MiscKit.empty(c, tl, tt, tr, tb, u * 2f, Ck.alpha(Ck.MUTED, 0.7f * a * (1f - filled)))
    if (filled > 0f) {
        MiscKit.box2.set(tl, tt, tr, tb)
        MiscKit.game(c, MiscKit.box2, -1f, filled * a, u * 2f)
    }
}

/** Leaving the game writes the auto-save slot (on) or leaves it untouched (off). */
private val autoSaveOnExitDrawer = PreviewDrawer { c, w, h, t, after, _, d ->
    Ck.begin(c, w, h, d, panel = true)
    val u = h / 100f
    val p = Ck.frac(t / 4.4f)
    val reset = 1f - MiscKit.span(p, 0.9f, 0.98f)
    val press = MiscKit.span(p, 0.28f, 0.34f)
    val closed = MiscKit.span(p, 0.36f, 0.48f) * reset
    val pcx = w * 0.31f
    val pcy = h * 0.5f
    val save = Ck.phoneBegin(c, pcx, pcy, u * 90f, u * 46f, 0f)
    val s = Ck.screen
    val sl = s.left
    val st = s.top
    val sr = s.right
    val sb = s.bottom
    MiscKit.game(c, s, t, 1f - closed, u * 2f)
    // The close button the finger taps, top-right of the game.
    val bx = sr - u * 6f
    val by = st + u * 6f
    val ba = 1f - closed
    MiscKit.rr(c, bx - u * 3.6f, by - u * 3.6f, bx + u * 3.6f, by + u * 3.6f, u * 1.4f, Ck.alpha(0xFF0E151F.toInt(), 0.85f * ba))
    MiscKit.line(c, bx - u * 1.6f, by - u * 1.6f, bx + u * 1.6f, by + u * 1.6f, Ck.alpha(Ck.INK, ba), u * 0.9f)
    MiscKit.line(c, bx - u * 1.6f, by + u * 1.6f, bx + u * 1.6f, by - u * 1.6f, Ck.alpha(Ck.INK, ba), u * 0.9f)
    // Closed: the emulator is gone, only a power glyph remains.
    if (closed > 0f) {
        val cx = (sl + sr) / 2f
        val cy = (st + sb) / 2f
        Ck.stroke.color = Ck.alpha(Ck.MUTED, closed)
        Ck.stroke.strokeWidth = u * 1.2f
        MiscKit.box.set(cx - u * 6f, cy - u * 6f, cx + u * 6f, cy + u * 6f)
        c.drawArc(MiscKit.box, -60f, 300f, false, Ck.stroke)
        c.drawLine(cx, cy - u * 7.5f, cx, cy - u * 1.5f, Ck.stroke)
    }
    c.restoreToCount(save)
    val tap = Ck.window(p, 0.2f, 0.44f, 0.05f)
    if (tap > 0f) Ck.finger(c, bx + u * 1.5f, by + u * 2.5f, u * 5.5f, press * tap)

    val l = w * 0.67f
    val tp = h * 0.25f
    val r = w * 0.95f
    val b = h * 0.75f
    val fly = MiscKit.span(p, 0.34f, 0.56f)
    MiscKit.hint(c, pcx + u * 48f, pcy, l - u * 3f, pcy, if (after) Ck.window(p, 0.3f, 0.62f, 0.05f) else 0f)
    if (after) {
        val filled = MiscKit.span(p, 0.54f, 0.6f) * reset
        autoSlot(c, l, tp, r, b, u, t, filled, load = false, lit = Ck.window(p, 0.5f, 0.86f, 0.06f))
        if (fly > 0f && fly < 1f) {
            // A snapshot of the screen flies along an arc into the slot.
            val k = fly
            val x0 = Ck.lerp(sl, l + u * 4f, k)
            val y0 = Ck.lerp(st, tp + u * 15f, k) - sin(k * PIF) * u * 14f
            val x1 = Ck.lerp(sr, r - u * 4f, k)
            val y1 = Ck.lerp(sb, b - u * 4f, k) - sin(k * PIF) * u * 14f
            MiscKit.box2.set(x0, y0, x1, y1)
            Ck.glow(c, MiscKit.box2.centerX(), MiscKit.box2.centerY(), MiscKit.box2.height() * 0.6f, Ck.TEAL, 0.7f)
            MiscKit.game(c, MiscKit.box2, -1f, 1f, u * 2f)
            MiscKit.rrStroke(c, x0, y0, x1, y1, u * 2f, Ck.TEAL, 1.6f * Ck.d)
        }
        if (filled > 0f) Ck.check(c, r - u * 2f, tp + u * 2f, u * 5f, Ck.GREEN, filled)
    } else {
        autoSlot(c, l, tp, r, b, u, t, 0f, load = false, lit = 0f)
        val ban = MiscKit.span(p, 0.46f, 0.52f) * reset
        if (ban > 0f) Ck.ban(c, (l + r) / 2f, (tp + u * 15f + b - u * 4f) / 2f, u * 8f, Ck.RED, ban)
    }
}

/** Starting the game resumes from the auto-save (on) or boots from the very start (off). */
private val autoLoadOnStartDrawer = PreviewDrawer { c, w, h, t, after, _, d ->
    Ck.begin(c, w, h, d, panel = true)
    val u = h / 100f
    val p = Ck.frac(t / 4.6f)
    val reset = 1f - MiscKit.span(p, 0.9f, 0.98f)
    val press = MiscKit.span(p, 0.08f, 0.13f)
    val l = w * 0.04f
    val tp = h * 0.2f
    val r = w * 0.32f
    val b = h * 0.68f
    val pcx = w * 0.67f
    val pcy = h * 0.42f
    val gameIn = if (after) MiscKit.span(p, 0.34f, 0.42f) * reset else MiscKit.span(p, 0.42f, 0.5f) * reset
    val boot = if (after) 0f else Ck.window(p, 0.15f, 0.46f, 0.04f)
    val load = if (after) MiscKit.span(p, 0.15f, 0.36f) else 0f
    autoSlot(
        c, l, tp, r, b, u, t, 1f, load = true,
        lit = if (after) Ck.window(p, 0.1f, 0.42f, 0.05f) else 0f,
        dim = if (after) 0f else MiscKit.span(p, 0.15f, 0.25f) * reset
    )
    if (!after) {
        val ban = MiscKit.span(p, 0.18f, 0.24f) * reset
        if (ban > 0f) Ck.ban(c, (l + r) / 2f, (tp + u * 15f + b - u * 4f) / 2f, u * 8f, Ck.RED, ban)
    }
    MiscKit.hint(c, r + u * 3f, (tp + b) / 2f, pcx - u * 49f, (tp + b) / 2f, if (after) Ck.window(p, 0.12f, 0.42f, 0.05f) else 0f)

    val save = Ck.phoneBegin(c, pcx, pcy, u * 92f, u * 46f, 0f)
    val s = Ck.screen
    val scx = s.centerX()
    val scy = s.centerY()
    // Before the start: the game's cover with a play button.
    val lib = 1f - max(gameIn, max(boot, if (after) MiscKit.span(p, 0.16f, 0.24f) else 0f))
    if (lib > 0f) {
        MiscKit.rr(c, scx - u * 9f, scy - u * 12f, scx + u * 9f, scy + u * 12f, u * 2f, Ck.alpha(0xFF2F6E86.toInt(), lib))
        MiscKit.rr(c, scx - u * 9f, scy + u * 4f, scx + u * 9f, scy + u * 12f, u * 2f, Ck.alpha(0xFF1E4A5C.toInt(), lib))
        MiscKit.dot(c, scx, scy - u * 3f, u * 5f, Ck.alpha(0xCC0E151F.toInt(), lib))
        Ck.arrowHead(c, scx + u * 0.8f, scy - u * 3f, u * 3f, 0f, Ck.alpha(Ck.WHITE, lib))
    }
    // Off: the console boots first (a bright start-up screen with a ring emblem drawing itself).
    if (boot > 0f) {
        Ck.fill.color = Ck.alpha(0xFFF4F1EA.toInt(), boot)
        c.drawRect(s, Ck.fill)
        val bloom = Ck.ease((p - 0.15f) / 0.12f) * boot
        val r = s.height() * 0.14f
        if (bloom > 0.01f) {
            MiscKit.box2.set(scx - r, scy - r, scx + r, scy + r)
            Ck.stroke.strokeWidth = r * 0.32f
            Ck.stroke.color = Ck.alpha(Ck.TEAL, bloom)
            c.drawArc(MiscKit.box2, -90f, 360f * bloom, false, Ck.stroke)
            Ck.fill.color = Ck.alpha(Ck.AMBER, bloom)
            c.drawCircle(scx, scy, r * 0.34f * bloom, Ck.fill)
        }
    }
    MiscKit.game(c, s, t, gameIn, u * 2f)
    c.restoreToCount(save)
    if (Ck.window(p, 0.02f, 0.18f, 0.03f) > 0f) Ck.finger(c, scx + u * 1.5f, scy - u * 1f, u * 5.5f, press * Ck.window(p, 0.02f, 0.18f, 0.03f))
    // On: the saved picture travels from the slot into the game.
    if (after && load > 0f && load < 1f) {
        val k = load
        val x0 = Ck.lerp(l + u * 4f, s.left, k)
        val y0 = Ck.lerp(tp + u * 15f, s.top, k) - sin(k * PIF) * u * 12f
        val x1 = Ck.lerp(r - u * 4f, s.right, k)
        val y1 = Ck.lerp(b - u * 4f, s.bottom, k) - sin(k * PIF) * u * 12f
        MiscKit.box2.set(x0, y0, x1, y1)
        Ck.glow(c, MiscKit.box2.centerX(), MiscKit.box2.centerY(), MiscKit.box2.height() * 0.6f, Ck.TEAL, 0.7f)
        MiscKit.game(c, MiscKit.box2, -1f, 1f - Ck.ease((k - 0.85f) / 0.15f), u * 2f)
    }
    // Where the game starts: a stage map under the phone. Auto-load resumes at stage 4, a cold boot at stage 1.
    val y = h * 0.87f
    val x0 = pcx - u * 36f
    val x1 = pcx + u * 36f
    val target = if (after) 3 else 0
    MiscKit.line(c, x0, y, x1, y, Ck.alpha(Ck.WHITE, 0.18f), u * 1.2f)
    if (gameIn > 0f) MiscKit.line(c, x0, y, Ck.lerp(x0, x1, target / 4f), y, Ck.alpha(Ck.TEAL, gameIn), u * 1.2f)
    for (i in 0..4) {
        val x = Ck.lerp(x0, x1, i / 4f)
        val done = i <= target && gameIn > 0f
        MiscKit.dot(c, x, y, u * 2.6f, if (done) Ck.alpha(Ck.TEAL, 0.4f + 0.6f * gameIn) else 0xFF2A3341.toInt())
        if (i == target && gameIn > 0f) {
            Ck.glow(c, x, y, u * 4f, Ck.TEAL, gameIn)
            MiscKit.ring(c, x, y, u * 4.4f, Ck.alpha(Ck.WHITE, gameIn), 1.6f * Ck.d)
        }
    }
}

// ---- Frame generation -----------------------------------------------------------------------------------

// ---- Startup performance profile ------------------------------------------------------------------------

// ---- Per-game screen tuning section ----------------------------------------------------------------------

// ---- BIOS folder ----------------------------------------------------------------------------------------

/** A Namco-style arcade cabinet; [s] is its height. [on] lights the marquee and the screen. */
private fun cabinet(c: Canvas, cx: Float, cy: Float, s: Float, on: Float, t: Float) {
    val hw = s * 0.28f
    val top = cy - s / 2f
    val bottom = cy + s / 2f
    MiscKit.rr(c, cx - hw, top, cx + hw, bottom, s * 0.03f, 0xFF232A37.toInt())
    MiscKit.rrStroke(c, cx - hw, top, cx + hw, bottom, s * 0.03f, Ck.BODY_RIM, 1.3f * Ck.d)
    // Marquee.
    MiscKit.rr(c, cx - hw * 0.86f, top + s * 0.03f, cx + hw * 0.86f, top + s * 0.12f, s * 0.02f, Ck.mixColor(0xFF4A3A22.toInt(), Ck.AMBER, on))
    if (on > 0f) Ck.glow(c, cx, top + s * 0.075f, hw * 0.7f, Ck.AMBER, on * 0.6f)
    // Screen.
    MiscKit.box2.set(cx - hw * 0.8f, top + s * 0.16f, cx + hw * 0.8f, top + s * 0.48f)
    MiscKit.rr(c, MiscKit.box2.left, MiscKit.box2.top, MiscKit.box2.right, MiscKit.box2.bottom, s * 0.015f, Ck.SCREEN)
    MiscKit.game(c, MiscKit.box2, t, on, s * 0.015f)
    // Control panel: a stick and buttons.
    val py = top + s * 0.58f
    MiscKit.rr(c, cx - hw * 1.08f, py - s * 0.05f, cx + hw * 1.08f, py + s * 0.05f, s * 0.02f, 0xFF2E3644.toInt())
    MiscKit.line(c, cx - hw * 0.5f, py, cx - hw * 0.5f, py - s * 0.06f, Ck.INK, s * 0.012f)
    MiscKit.dot(c, cx - hw * 0.5f, py - s * 0.07f, s * 0.022f, Ck.RED)
    for (i in 0 until 3) MiscKit.dot(c, cx + hw * (0.1f + i * 0.28f), py, s * 0.02f, Ck.GLYPH[i])
    // Coin door.
    MiscKit.rr(c, cx - hw * 0.25f, top + s * 0.75f, cx + hw * 0.25f, top + s * 0.88f, s * 0.01f, 0xFF161B24.toInt())
    MiscKit.line(c, cx, top + s * 0.78f, cx, top + s * 0.84f, Ck.alpha(Ck.AMBER, 0.4f + 0.6f * on), s * 0.012f)
}

// ---- Emulator data location -----------------------------------------------------------------------------

/**
 * Data goes into the app's own private folder, on the phone's storage or on the SD card. The other folders
 * (photos, downloads, music) stay locked: no broad storage permission is needed.
 */
private val dataLocationDrawer = PreviewDrawer { c, w, h, t, after, _, d ->
    Ck.begin(c, w, h, d, panel = true)
    val u = h / 100f
    // The source: the game's memory card and save state.
    val sx = w * 0.15f
    val sy = h * 0.5f
    Ck.glow(c, sx, sy, u * 12f, Ck.TEAL, 0.35f)
    MiscKit.memoryCard(c, sx - u * 6f, sy, u * 18f, Ck.TEAL)
    Ck.icon(c, Ck.ICON_SAVE, sx + u * 9f, sy + u * 2f, u * 6f, Ck.INK)
    // The storage: a phone or an SD card, with three folders.
    val l = w * 0.45f
    val r = w * 0.93f
    val tp = h * 0.1f
    val b = h * 0.9f
    if (after) {
        Ck.path.reset()
        Ck.path.moveTo(l, tp + u * 14f)
        Ck.path.lineTo(l + u * 14f, tp)
        Ck.path.lineTo(r - u * 4f, tp)
        Ck.path.quadTo(r, tp, r, tp + u * 4f)
        Ck.path.lineTo(r, b - u * 4f)
        Ck.path.quadTo(r, b, r - u * 4f, b)
        Ck.path.lineTo(l + u * 4f, b)
        Ck.path.quadTo(l, b, l, b - u * 4f)
        Ck.path.close()
        Ck.fill.color = 0xFF1B2433.toInt()
        c.drawPath(Ck.path, Ck.fill)
        Ck.stroke.color = Ck.BLUE
        Ck.stroke.strokeWidth = 1.6f * d
        c.drawPath(Ck.path, Ck.stroke)
        for (i in 0 until 5) {
            val x = l + u * 22f + i * u * 7f
            MiscKit.rr(c, x, tp + u * 3f, x + u * 4f, tp + u * 10f, u * 0.8f, 0xFFD9B45A.toInt())
        }
    } else {
        MiscKit.rr(c, l, tp, r, b, u * 8f, Ck.BODY)
        MiscKit.rrStroke(c, l, tp, r, b, u * 8f, Ck.BODY_RIM, 1.4f * d)
        MiscKit.rr(c, (l + r) / 2f - u * 8f, tp + u * 4f, (l + r) / 2f + u * 8f, tp + u * 7f, u * 1.5f, 0xFF151C26.toInt())
    }
    val rowL = l + u * 6f
    val rowR = r - u * 6f
    val rowH = u * 17f
    val firstY = tp + u * 24f
    val p = Ck.frac(t / 2.4f)
    for (i in 0 until 3) {
        val y = firstY + i * (rowH + u * 4f)
        val mine = i == 2
        val lit = if (mine) 0.5f + 0.5f * Ck.window(p, 0.55f, 0.95f, 0.08f) else 0f
        if (mine) Ck.glow(c, (rowL + rowR) / 2f, y + rowH / 2f, rowH, Ck.TEAL, lit * 0.5f)
        Ck.card(c, rowL, y, rowR, y + rowH, u * 3f, rim = if (mine) Ck.TEAL else Ck.WHITE)
        val ix = rowL + u * 9f
        val iy = y + rowH / 2f
        when (i) {
            0 -> {
                // Photos: a picture frame with a mountain.
                MiscKit.rrStroke(c, ix - u * 5f, iy - u * 4f, ix + u * 5f, iy + u * 4f, u * 1f, Ck.MUTED, u * 0.9f)
                Ck.path.reset()
                Ck.path.moveTo(ix - u * 4f, iy + u * 3f)
                Ck.path.lineTo(ix - u * 1f, iy - u * 1f)
                Ck.path.lineTo(ix + u * 1.5f, iy + u * 1.5f)
                Ck.path.lineTo(ix + u * 2.8f, iy)
                Ck.path.lineTo(ix + u * 4f, iy + u * 3f)
                Ck.path.close()
                Ck.fill.color = Ck.MUTED
                c.drawPath(Ck.path, Ck.fill)
            }
            1 -> {
                // Downloads.
                MiscKit.line(c, ix, iy - u * 4.5f, ix, iy + u * 1.5f, Ck.MUTED, u * 1f)
                Ck.arrowHead(c, ix, iy + u * 1.8f, u * 2.6f, 90f, Ck.MUTED)
                MiscKit.line(c, ix - u * 4.5f, iy + u * 4.5f, ix + u * 4.5f, iy + u * 4.5f, Ck.MUTED, u * 1f)
            }
            else -> MiscKit.folder(c, ix, iy, u * 11f, Ck.TEAL)
        }
        MiscKit.line(c, ix + u * 9f, iy, ix + u * 30f, iy, Ck.alpha(Ck.WHITE, if (mine) 0.4f else 0.15f), u * 1.6f)
        if (mine) {
            // The app's own private folder: fills up with the game's data.
            Ck.icon(c, Ck.ICON_SAVE, rowR - u * 8f, iy, u * 3.6f, Ck.alpha(Ck.TEAL, lit))
        } else {
            lock(c, rowR - u * 8f, iy, u * 7f, Ck.MUTED)
        }
    }
    // Data packets fly from the game into the private folder.
    val ty = firstY + 2f * (rowH + u * 4f) + rowH / 2f
    for (k in 0 until 2) {
        val q = Ck.frac(t / 2.4f + k * 0.5f)
        val f = MiscKit.span(q, 0.05f, 0.6f)
        val a = Ck.window(q, 0.05f, 0.65f, 0.08f)
        val x = Ck.lerp(sx + u * 14f, rowR - u * 16f, f)
        val y = Ck.lerp(sy, ty, f) - sin(f * PIF) * u * 10f
        if (a > 0f) {
            Ck.glow(c, x, y, u * 4f, Ck.TEAL, a)
            if (k == 0) MiscKit.memoryCard(c, x, y, u * 9f, Ck.alpha(Ck.TEAL, a), a) else Ck.icon(c, Ck.ICON_SAVE, x, y, u * 3.6f, Ck.INK, a)
        }
    }
}

/** A padlock. */
private fun lock(c: Canvas, cx: Float, cy: Float, s: Float, color: Int) {
    Ck.stroke.color = color
    Ck.stroke.strokeWidth = s * 0.13f
    MiscKit.box.set(cx - s * 0.28f, cy - s * 0.62f, cx + s * 0.28f, cy - s * 0.05f)
    c.drawArc(MiscKit.box, 180f, 180f, false, Ck.stroke)
    c.drawLine(cx - s * 0.28f, cy - s * 0.34f, cx - s * 0.28f, cy - s * 0.1f, Ck.stroke)
    c.drawLine(cx + s * 0.28f, cy - s * 0.34f, cx + s * 0.28f, cy - s * 0.1f, Ck.stroke)
    MiscKit.rr(c, cx - s * 0.42f, cy - s * 0.12f, cx + s * 0.42f, cy + s * 0.45f, s * 0.08f, color)
    MiscKit.dot(c, cx, cy + s * 0.14f, s * 0.08f, 0xFF0E151F.toInt())
}

// ---- Theme manager --------------------------------------------------------------------------------------

// ---- Per-game hardcore override -------------------------------------------------------------------------

