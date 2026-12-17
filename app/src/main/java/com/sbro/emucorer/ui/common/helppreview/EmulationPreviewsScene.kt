package com.sbro.emucorer.ui.common.helppreview

import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Shader
import com.sbro.emucorer.ui.common.helppreview.EmuKit.AMBER
import com.sbro.emucorer.ui.common.helppreview.EmuKit.BLUE
import com.sbro.emucorer.ui.common.helppreview.EmuKit.GREEN
import com.sbro.emucorer.ui.common.helppreview.EmuKit.INK
import com.sbro.emucorer.ui.common.helppreview.EmuKit.MUTED
import com.sbro.emucorer.ui.common.helppreview.EmuKit.TEAL
import com.sbro.emucorer.ui.common.helppreview.EmuKit.alpha
import com.sbro.emucorer.ui.common.helppreview.EmuKit.ease
import com.sbro.emucorer.ui.common.helppreview.EmuKit.fill
import com.sbro.emucorer.ui.common.helppreview.EmuKit.frac
import com.sbro.emucorer.ui.common.helppreview.EmuKit.hash
import com.sbro.emucorer.ui.common.helppreview.EmuKit.rect
import com.sbro.emucorer.ui.common.helppreview.EmuKit.sideX
import com.sbro.emucorer.ui.common.helppreview.EmuKit.stroke
import kotlin.math.PI
import kotlin.math.cos
import kotlin.math.floor
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt
import kotlin.math.sin

private val PLAIN = SceneOptions()
private val CLOCK = Array(60) { "0:" + (if (it < 10) "0" else "") + it }
private val TENTHS = Array(100) { "${it / 10}.${it % 10}" }

/** Black over the picture, for fades between phases. */
private fun fade(c: Canvas, w: Float, h: Float, a: Float) {
    if (a <= 0.005f) return
    fill.style = Paint.Style.FILL
    fill.color = alpha(0xFF000000.toInt(), a)
    c.drawRect(0f, 0f, w, h, fill)
}

/**
 * Abstract console start-up: a bright screen fades in, a ring emblem draws itself in the middle while
 * soft rings spread out from it like a chime, then everything fades back to black.
 */
private fun drawIntro(c: Canvas, w: Float, h: Float, lt: Float, u: Float, cx: Float) {
    fill.style = Paint.Style.FILL
    fill.color = 0xFF000000.toInt()
    c.drawRect(0f, 0f, w, h, fill)
    val light = ease(lt / 0.5f) * (1f - ease((lt - 2.2f) / 0.5f))
    fill.color = alpha(0xFFF4F1EA.toInt(), light)
    c.drawRect(0f, 0f, w, h, fill)
    val cy = h * 0.55f
    val bloom = ease((lt - 0.4f) / 0.8f) * light
    // Chime rings.
    for (i in 0 until 3) {
        val k = frac((lt - 0.6f) * 0.7f + i / 3f)
        if (lt < 0.6f) break
        stroke.strokeWidth = u * 0.8f
        stroke.color = alpha(TEAL, (1f - k) * 0.5f * light)
        c.drawCircle(cx, cy, h * (0.1f + 0.22f * k), stroke)
    }
    // The emblem: a ring that draws itself closed around a glowing core.
    val r = h * 0.075f
    if (bloom > 0.01f) {
        rect.set(cx - r, cy - r, cx + r, cy + r)
        stroke.strokeWidth = r * 0.32f
        stroke.strokeCap = Paint.Cap.ROUND
        stroke.color = alpha(TEAL, bloom)
        c.drawArc(rect, -90f, 360f * bloom, false, stroke)
        stroke.strokeCap = Paint.Cap.BUTT
        fill.color = alpha(AMBER, bloom)
        c.drawCircle(cx, cy, r * 0.34f * bloom, fill)
    }
}

/** A spinning disc with a rainbow sheen, scaling in. */
private fun drawDisc(c: Canvas, cx: Float, cy: Float, r: Float, spin: Float, u: Float) {
    fill.style = Paint.Style.FILL
    EmuKit.glow(c, cx, cy, r, 0x223FD4C2, 1f)
    fill.color = 0xFF1A2230.toInt()
    c.drawCircle(cx, cy, r, fill)
    rect.set(cx - r * 0.82f, cy - r * 0.82f, cx + r * 0.82f, cy + r * 0.82f)
    stroke.strokeWidth = r * 0.22f
    stroke.color = alpha(TEAL, 0.55f)
    c.drawArc(rect, spin * 360f, 70f, false, stroke)
    stroke.color = alpha(BLUE, 0.55f)
    c.drawArc(rect, spin * 360f + 120f, 70f, false, stroke)
    stroke.color = alpha(AMBER, 0.55f)
    c.drawArc(rect, spin * 360f + 240f, 70f, false, stroke)
    stroke.color = 0x55FFFFFF
    stroke.strokeWidth = u * 0.5f
    c.drawCircle(cx, cy, r, stroke)
    fill.color = 0xFF0B121B.toInt()
    c.drawCircle(cx, cy, r * 0.22f, fill)
    stroke.color = 0x88FFFFFF.toInt()
    c.drawCircle(cx, cy, r * 0.32f, stroke)
}

/**
 * Fast boot: off, the console start-up screen and the disc logo play before the game starts; on, the
 * game is up almost at once. A stopwatch shows the time to gameplay.
 */
internal val fastBootPreview = CustomPreview(
    drawer = { c, w, h, t, after, scene, _ ->
        val u = h / 100f
        val loop = 7f
        val lt = t % loop
        val gameAt = if (after) 0.7f else 4f
        val discAt = if (after) 0f else 2.8f
        when {
            lt >= gameAt -> {
                scene.draw(c, w, h, lt - gameAt + 2f, PLAIN)
                fade(c, w, h, 1f - ease((lt - gameAt) / 0.35f))
            }
            lt >= discAt -> {
                EmuKit.backdrop(c, w, h)
                val p = (lt - discAt) / (gameAt - discAt)
                drawDisc(c, sideX(w, after), h * 0.58f, h * 0.2f * ease(p * 3f), lt * 1.5f, u)
                fade(c, w, h, max(0f, (p - 0.8f) / 0.2f))
            }
            else -> drawIntro(c, w, h, lt, u, sideX(w, after))
        }
        fade(c, w, h, max(1f - lt / 0.2f, (lt - (loop - 0.3f)) / 0.3f))
        val shown = (min(lt, gameAt) * (if (after) 4.3f else 4f)).toInt()
        val started = lt >= gameAt
        EmuKit.readout(c, sideX(w, after), h * 0.3f, CLOCK[shown.coerceIn(0, 59)], null,
            if (!started) INK else if (after) GREEN else AMBER, u, 9f)
    },
    usesScene = true
)

/**
 * Fast CDVD: off, a loading screen with the disc spinning and a progress ring that crawls; on, the same
 * load finishes in a fraction of the time and the game is back. The load time is shown in seconds.
 */
internal val fastCdvdPreview = CustomPreview(
    drawer = { c, w, h, t, after, scene, _ ->
        val u = h / 100f
        val loop = 6f
        val lt = t % loop
        val loadEnd = if (after) 1.1f else 3.8f
        val cx = sideX(w, after)
        if (lt < loadEnd) {
            EmuKit.backdrop(c, w, h)
            val raw = lt / loadEnd
            // Strict disc timing loads in fits and starts.
            val p = if (after) raw else (raw - 0.05f * sin(raw * PI.toFloat() * 4f)).coerceIn(0f, 1f)
            val r = h * 0.14f
            val cy = h * 0.56f
            drawDisc(c, cx, cy, r, lt * (if (after) 3f else 1.2f), u)
            rect.set(cx - r * 1.4f, cy - r * 1.4f, cx + r * 1.4f, cy + r * 1.4f)
            stroke.strokeWidth = u * 1.4f
            stroke.color = 0x22FFFFFF
            c.drawArc(rect, 0f, 360f, false, stroke)
            stroke.color = if (after) TEAL else AMBER
            c.drawArc(rect, -90f, 360f * p, false, stroke)
            EmuKit.label(c, EmuKit.num((p * 100f).roundToInt()), cx + u * 1.5f, cy + r * 2.1f, u * 7f, INK, Paint.Align.RIGHT)
            EmuKit.label(c, "%", cx + u * 2.5f, cy + r * 2.1f, u * 4.5f, MUTED, Paint.Align.LEFT)
            // Data streaming off the disc.
            for (i in 0 until 6) {
                val a = frac(lt * (if (after) 2.4f else 0.9f) + i / 6f)
                val ang = i * 1.1f + lt
                fill.color = alpha(if (after) TEAL else AMBER, 1f - a)
                c.drawCircle(cx + cos(ang) * r * (0.4f + a * 1.6f), cy + sin(ang) * r * (0.4f + a * 1.6f), u * 0.9f, fill)
            }
        } else {
            scene.draw(c, w, h, lt - loadEnd + 1.5f, PLAIN)
            fade(c, w, h, 1f - ease((lt - loadEnd) / 0.3f))
        }
        fade(c, w, h, max(1f - lt / 0.15f, (lt - (loop - 0.25f)) / 0.25f))
        val secs = (min(lt, loadEnd) * 10f).toInt().coerceIn(0, 99)
        EmuKit.readout(c, cx, h * 0.2f + u * 2f, TENTHS[secs], "s",
            if (lt < loadEnd) INK else if (after) GREEN else AMBER, u, 8f)
    },
    usesScene = true
)

private var scanShader: Shader? = null
