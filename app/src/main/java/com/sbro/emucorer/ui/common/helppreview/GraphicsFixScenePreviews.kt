package com.sbro.emucorer.ui.common.helppreview

import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Shader
import com.sbro.emucorer.ui.common.helppreview.GfxKit.AMBER
import com.sbro.emucorer.ui.common.helppreview.GfxKit.GREEN
import com.sbro.emucorer.ui.common.helppreview.GfxKit.PLAIN
import com.sbro.emucorer.ui.common.helppreview.GfxKit.TEAL
import kotlin.math.floor
import kotlin.math.max
import kotlin.math.sin

// Scene-wide looks: renderer backend, upscaling, presentation shaders, interlacing, mipmaps, texture
// streaming, blending, colour boost, cropping and frame pacing.

private const val ICON_CPU = 0
private const val ICON_GPU = 1
private const val ICON_GAUGE_LOW = 2
/** A small badge with an icon and a number, in the corner of its own side. */
private fun numberBadge(c: Canvas, w: Float, t: Float, d: Float, after: Boolean, value: String, color: Int, icon: Int) {
    val hw = 34f * d
    val hh = 15f * d
    val cx = GfxKit.badgeX(after, w, hw, d)
    val cy = GfxKit.badgeTop(d) + hh
    GfxIcons.plate(c, cx, cy, hw, hh, d)
    val ix = cx - hw + 15f * d
    val s = 15f * d
    when (icon) {
        ICON_CPU -> GfxIcons.chip(c, ix, cy, s * 0.95f, AMBER, gpu = false)
        ICON_GPU -> GfxIcons.chip(c, ix, cy, s * 0.78f, TEAL, gpu = true, spin = t * 8f)
        ICON_GAUGE_LOW -> GfxIcons.gauge(c, ix, cy + s * 0.1f, s * 0.55f, 0.5f, GREEN)
        else -> GfxIcons.gauge(c, ix, cy + s * 0.1f, s * 0.55f, 0.85f, AMBER)
    }
    val tp = GfxKit.text
    tp.textAlign = Paint.Align.RIGHT
    tp.textSize = 13f * d
    tp.color = color
    c.drawText(value, cx + hw - 8f * d, cy + 4.6f * d, tp)
}

/** Renderer: the software renderer draws a choppy native-resolution picture on the CPU; Vulkan is smooth on the GPU. */
internal val gfxRenderer = PreviewDrawer { c, w, h, t, after, scene, d ->
    if (after) {
        scene.draw(c, w, h, t, PLAIN)
        numberBadge(c, w, t, d, true, "60", GREEN, ICON_GPU)
    } else {
        val step = floor(t * 14f) / 14f
        GfxShots.third.draw(c, scene, w, h, step, PLAIN, GfxKit.nearest)
        numberBadge(c, w, t, d, false, "14", AMBER, ICON_CPU)
    }
}

/** The CRT slang preset: curved tube, scanlines, aperture mask, glow and bezel. */
private fun drawCrtPreset(c: Canvas, scene: MiniScene, w: Float, h: Float, t: Float, d: Float) {
    c.drawColor(0xFF000000.toInt())
    val b = GfxShots.halfA.get(scene, w, h, t)
    GfxPost.curved(c, b, w, h, 0.09f)
    GfxPost.bloom(c, scene, w, h, t, 0.4f, scale = 0.96f)
    GfxPost.scanlines(c, w, h, 3.2f * d, 0.5f)
    GfxPost.mask(c, w, h, max(1f, d))
    GfxPost.vignette(c, w, h, 0.55f)
    GfxPost.bezel(c, w, h, h * 0.03f, h * 0.1f)
}

/** A handheld LCD preset: chunky pixels with a visible pixel grid and a cool, flat tint. */
private fun drawLcdPreset(c: Canvas, scene: MiniScene, w: Float, h: Float, t: Float, d: Float) {
    GfxKit.nearest.colorFilter = lcdTint
    GfxShots.small.draw(c, scene, w, h, t, PLAIN, GfxKit.nearest)
    GfxKit.nearest.colorFilter = null
    val b = GfxShots.small.get(scene, w, h, t)
    val cell = w / b.width
    val s = GfxKit.stroke
    s.strokeCap = Paint.Cap.BUTT
    s.strokeWidth = max(1f, cell * 0.22f)
    s.color = 0x55000000
    var x = 0f
    while (x < w) { c.drawLine(x, 0f, x, h, s); x += cell }
    var y = 0f
    while (y < h) { c.drawLine(0f, y, w, y, s); y += cell }
    s.strokeCap = Paint.Cap.ROUND
}

private val lcdTint = GfxKit.combined(GfxKit.saturation(0.75f), GfxKit.contrast(0.9f, 10f), GfxKit.tint(0.95f, 1.02f, 1.05f))
private val redOnly = GfxKit.colorMatrix(1f, 0f, 0f, 0f, 0f, 0f, 0f, 0f, 0f, 0f, 0f, 0f, 0f, 0f, 0f, 0f, 0f, 0f, 1f, 0f)
private val greenBlueOnly = GfxKit.colorMatrix(0f, 0f, 0f, 0f, 0f, 0f, 1f, 0f, 0f, 0f, 0f, 0f, 1f, 0f, 0f, 0f, 0f, 0f, 1f, 0f)

/** A VHS preset: colour channels drift apart and a tracking band rolls down the picture. */
private fun drawVhsPreset(c: Canvas, scene: MiniScene, w: Float, h: Float, t: Float, d: Float) {
    c.drawColor(0xFF000000.toInt())
    val shift = (2.2f + 0.8f * sin(t * 3f)) * d
    GfxKit.fx.colorFilter = redOnly
    GfxShots.halfA.draw(c, scene, w, h, t, PLAIN, GfxKit.fx, dx = -shift)
    GfxKit.fx.colorFilter = greenBlueOnly
    GfxKit.fx.xfermode = GfxKit.addMode
    GfxShots.halfA.draw(c, scene, w, h, t, PLAIN, GfxKit.fx, dx = shift)
    GfxKit.fxDone()
    val band = h * ((t * 0.18f) - floor(t * 0.18f))
    GfxKit.rect.set(0f, band - h * 0.035f, w, band + h * 0.035f)
    GfxKit.fill.color = 0x33FFFFFF
    c.drawRect(GfxKit.rect, GfxKit.fill)
    GfxGlitch.static(c, GfxKit.rect, t, d, 40)
    GfxPost.scanlines(c, w, h, 2.5f * d, 0.25f)
}

/** RetroArch shaders: plain picture before; after, the presets cycle (CRT tube, handheld LCD, VHS). */
internal val gfxRetroArch = PreviewDrawer { c, w, h, t, after, scene, d ->
    if (!after) {
        scene.draw(c, w, h, t, PLAIN)
        return@PreviewDrawer
    }
    val period = 3.2f
    val k = t / period
    val idx = floor(k).toInt() % 3
    val fade = MiniScene.smooth(0.82f, 1f, k - floor(k))
    drawPreset(c, scene, w, h, t, d, idx)
    if (fade > 0f) {
        c.saveLayerAlpha(0f, 0f, w, h, (fade * 255).toInt())
        drawPreset(c, scene, w, h, t, d, (idx + 1) % 3)
        c.restore()
    }
    // Which preset is showing.
    val cx = w - 12f * d - 26f * d
    val cy = h - 14f * d - 8f * d
    GfxIcons.plate(c, cx, cy, 26f * d, 9f * d, d)
    for (i in 0 until 3) {
        val on = if (fade > 0.5f) (idx + 1) % 3 == i else idx == i
        GfxKit.fill.color = if (on) TEAL else 0x55FFFFFF
        c.drawCircle(cx - 14f * d + i * 14f * d, cy, if (on) 3.6f * d else 2.8f * d, GfxKit.fill)
    }
}

private fun drawPreset(c: Canvas, scene: MiniScene, w: Float, h: Float, t: Float, d: Float, idx: Int) = when (idx) {
    0 -> drawCrtPreset(c, scene, w, h, t, d)
    1 -> drawLcdPreset(c, scene, w, h, t, d)
    else -> drawVhsPreset(c, scene, w, h, t, d)
}

/** Shader on/off for this game: the chosen slang preset (a curved CRT) over the final picture. */
internal val gfxShaderEnable = PreviewDrawer { c, w, h, t, after, scene, d ->
    if (after) drawCrtPreset(c, scene, w, h, t, d) else scene.draw(c, w, h, t, PLAIN)
}

/**
 * Shader preset: before, a shader pack waiting to be installed; after, the pack's presets listed beside the
 * picture, one picked and applied.
 */
internal val gfxShaderPreset = PreviewDrawer { c, w, h, t, after, scene, d ->
    if (!after) {
        scene.draw(c, w, h, t, PLAIN)
        val hw = 22f * d
        val cx = GfxKit.badgeX(false, w, hw, d)
        val cy = GfxKit.badgeTop(d) + hw
        GfxIcons.plate(c, cx, cy, hw, hw, d)
        drawPack(c, cx, cy + 3f * d, 22f * d, t)
        return@PreviewDrawer
    }
    drawCrtPreset(c, scene, w, h, t, d)
    // Three preset cards on the right; the CRT one is picked.
    val cw = 30f * d
    val gap = 6f * d
    val x = w - 14f * d - cw
    val top = h / 2f - (cw * 3f + gap * 2f) / 2f
    GfxIcons.plate(c, x + cw / 2f, h / 2f, cw / 2f + 6f * d, (cw * 3f + gap * 2f) / 2f + 6f * d, d)
    for (i in 0 until 3) {
        val y = top + i * (cw + gap)
        GfxKit.rect.set(x, y, x + cw, y + cw)
        GfxKit.fill.color = 0xFF1A2432.toInt()
        c.drawRoundRect(GfxKit.rect, 6f * d, 6f * d, GfxKit.fill)
        drawPresetGlyph(c, i, x, y, cw, d)
        if (i == 0) {
            GfxKit.stroke.color = TEAL
            GfxKit.stroke.strokeWidth = 2f * d
            c.drawRoundRect(GfxKit.rect, 6f * d, 6f * d, GfxKit.stroke)
            GfxIcons.check(c, x + cw - 2f * d, y + 2f * d, 6f * d, TEAL)
        }
    }
}

/** A closed shader pack: a box with an arrow going in. */
private fun drawPack(c: Canvas, cx: Float, cy: Float, s: Float, t: Float) {
    val f = GfxKit.fill
    f.color = 0xFF9A7A4E.toInt()
    GfxKit.rect.set(cx - s * 0.55f, cy - s * 0.1f, cx + s * 0.55f, cy + s * 0.5f)
    c.drawRoundRect(GfxKit.rect, s * 0.08f, s * 0.08f, f)
    f.color = 0xFFC49A60.toInt()
    GfxKit.rect.set(cx - s * 0.62f, cy - s * 0.24f, cx + s * 0.62f, cy - s * 0.04f)
    c.drawRoundRect(GfxKit.rect, s * 0.06f, s * 0.06f, f)
    val bob = (sin(t * 3f) * 0.5f + 0.5f) * s * 0.12f
    GfxIcons.arrow(c, cx, cy - s * 0.72f + bob, cx, cy - s * 0.3f + bob, s * 0.12f, TEAL)
}

/** Tiny pictures of each preset's look, for the preset cards. */
private fun drawPresetGlyph(c: Canvas, i: Int, x: Float, y: Float, s: Float, d: Float) {
    val f = GfxKit.fill
    val m = s * 0.18f
    GfxKit.rect2.set(x + m, y + m, x + s - m, y + s - m)
    when (i) {
        0 -> {
            f.color = 0xFF3A4E6B.toInt()
            c.drawRoundRect(GfxKit.rect2, s * 0.14f, s * 0.14f, f)
            f.color = 0x88000000.toInt()
            var yy = GfxKit.rect2.top + 2f * d
            while (yy < GfxKit.rect2.bottom) { c.drawRect(GfxKit.rect2.left, yy, GfxKit.rect2.right, yy + 0.9f * d, f); yy += 2.4f * d }
            f.color = 0xFFF2A65A.toInt()
            c.drawCircle(GfxKit.rect2.centerX(), GfxKit.rect2.centerY(), s * 0.12f, f)
        }
        1 -> {
            val n = 4
            val cs = GfxKit.rect2.width() / n
            for (a in 0 until n) for (b in 0 until n) {
                f.color = if ((a + b) % 2 == 0) 0xFF8FB08A.toInt() else 0xFF5E7E5A.toInt()
                c.drawRect(GfxKit.rect2.left + a * cs + 0.5f * d, GfxKit.rect2.top + b * cs + 0.5f * d,
                    GfxKit.rect2.left + (a + 1) * cs - 0.5f * d, GfxKit.rect2.top + (b + 1) * cs - 0.5f * d, f)
            }
        }
        else -> {
            val cx = GfxKit.rect2.centerX()
            val cy = GfxKit.rect2.centerY()
            val r = s * 0.2f
            f.color = 0xC0FF4040.toInt(); c.drawCircle(cx - r * 0.35f, cy, r, f)
            f.color = 0xC040D0FF.toInt(); c.drawCircle(cx + r * 0.35f, cy, r, f)
        }
    }
}

private val washed = GfxKit.combined(GfxKit.contrast(0.8f, 12f), GfxKit.saturation(0.65f))
/**
 * Display crop: the source has unstable garbage lines along its edges; cropping trims them and the clean
 * picture is scaled to fill (crop marks show the trimmed border).
 */
internal val gfxDisplayCrop = PreviewDrawer { c, w, h, t, after, scene, d ->
    if (after) {
        c.save()
        c.scale(1.07f, 1.07f, w / 2f, h / 2f)
        scene.draw(c, w, h, t, PLAIN)
        c.restore()
        // The crop line around the trimmed picture.
        val pulse = 0.5f + 0.5f * sin(t * 2.5f)
        val inset = 5f * d
        GfxKit.rect.set(inset, inset, w - inset, h - inset)
        GfxKit.stroke.color = GfxKit.withAlpha(TEAL, 0.35f + 0.45f * pulse)
        GfxKit.stroke.strokeWidth = 1.6f * d
        c.drawRoundRect(GfxKit.rect, 8f * d, 8f * d, GfxKit.stroke)
        return@PreviewDrawer
    }
    scene.draw(c, w, h, t, PLAIN)
    GfxKit.rect.set(0f, 0f, w * 0.035f, h)
    GfxGlitch.garbage(c, GfxKit.rect, t, 2, 40, 11)
    GfxKit.rect.set(0f, 0f, w, h * 0.03f)
    GfxGlitch.garbage(c, GfxKit.rect, t, 60, 1, 23)
    // A jittering black bar down the right edge.
    val jitter = GfxKit.hash(floor(t * 12f).toInt()) * w * 0.012f
    GfxKit.fill.color = 0xFF050505.toInt()
    c.drawRect(w - w * 0.022f - jitter, 0f, w, h, GfxKit.fill)
    GfxKit.rect.set(0f, h - h * 0.025f, w, h)
    GfxGlitch.static(c, GfxKit.rect, t, d, 70)
}

