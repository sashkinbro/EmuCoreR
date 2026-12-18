package com.sbro.emucorer.ui.common.helppreview

import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.graphics.SweepGradient
import com.sbro.emucorer.ui.common.helppreview.EmuKit.INK
import com.sbro.emucorer.ui.common.helppreview.EmuKit.MUTED
import com.sbro.emucorer.ui.common.helppreview.EmuKit.alpha
import kotlin.math.ceil
import kotlin.math.cos
import kotlin.math.max
import kotlin.math.min
import kotlin.math.sin

/**
 * Shared drawing for the PlayStation previews: the grey console, a disc, the DualShock pad, file and memory
 * glyphs, and offscreen renders of the mini game. Sizes are in `u`, a hundredth of the picture height, like
 * [EmuKit]; every paint and bitmap is reused between frames.
 */
internal object Ps1Kit {
    const val PS_GREY = 0xFFB9BDC6.toInt()
    const val PS_GREY_DARK = 0xFF8D929D.toInt()
    const val PS_SHADOW = 0xFF5D626D.toInt()
    const val LED_RED = 0xFFFF4B3E.toInt()

    val fill = TonedPaint(Paint.ANTI_ALIAS_FLAG)
    val stroke = TonedPaint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeCap = Paint.Cap.ROUND
        strokeJoin = Paint.Join.ROUND
    }
    val smooth = Paint(Paint.FILTER_BITMAP_FLAG or Paint.ANTI_ALIAS_FLAG)
    val nearest = Paint().apply { isFilterBitmap = false; isAntiAlias = false }
    val path = Path()
    val rect = RectF()
    private val src = android.graphics.Rect()
    private val bitmaps = HashMap<String, Bitmap>()
    private var discShader: SweepGradient? = null
    private var discKey = 0f

    /** The mini game rendered into a reusable bitmap of about [w] × [h] pixels. */
    fun render(scene: MiniScene, key: String, w: Float, h: Float, t: Float, o: SceneOptions = SceneOptions()): Bitmap {
        val bw = max(8, ceil(w).toInt())
        val bh = max(8, ceil(h).toInt())
        val bmp = bitmaps[key]?.takeIf { it.width == bw && it.height == bh }
            ?: Bitmap.createBitmap(bw, bh, Bitmap.Config.ARGB_8888).also { bitmaps[key] = it }
        val bc = Canvas(bmp)
        bc.drawColor(0xFF000000.toInt())
        scene.draw(bc, bw.toFloat(), bh.toFloat(), t, o)
        return bmp
    }

    /** A scratch bitmap of exactly [w] × [h] pixels, for pixel work. */
    fun scratch(key: String, w: Int, h: Int): Bitmap =
        bitmaps[key]?.takeIf { it.width == w && it.height == h }
            ?: Bitmap.createBitmap(max(1, w), max(1, h), Bitmap.Config.ARGB_8888).also { bitmaps[key] = it }

    /** Draws [bmp] into (l, t, r, b), filtered or with hard pixels. */
    fun blit(c: Canvas, bmp: Bitmap, l: Float, t: Float, r: Float, b: Float, filtered: Boolean = true) {
        src.set(0, 0, bmp.width, bmp.height)
        rect.set(l, t, r, b)
        c.drawBitmap(bmp, src, rect, if (filtered) smooth else nearest)
    }

    /** A compact disc: silver with a rainbow sheen that turns with [spin], a clear hub and a hole. */
    fun disc(c: Canvas, cx: Float, cy: Float, r: Float, spin: Float, a: Float = 1f) {
        if (discShader == null || discKey != r) {
            discKey = r
            discShader = SweepGradient(
                0f, 0f,
                intArrayOf(
                    0xFFD9DEE6.toInt(), 0xFF9FD8F0.toInt(), 0xFFE6E9EE.toInt(), 0xFFF2C9E6.toInt(),
                    0xFFD9DEE6.toInt(), 0xFFC6F0C4.toInt(), 0xFFE6E9EE.toInt(), 0xFFF6E3A8.toInt(), 0xFFD9DEE6.toInt()
                ),
                null
            )
        }
        c.save()
        c.translate(cx, cy)
        c.rotate(spin * 57.3f)
        fill.style = Paint.Style.FILL
        fill.color = alpha(0xFF000000.toInt(), a)
        fill.shader = discShader
        fill.alpha = (255 * a).toInt()
        c.drawCircle(0f, 0f, r, fill)
        fill.shader = null
        c.restore()
        fill.color = alpha(0xFF3A4150.toInt(), a)
        c.drawCircle(cx, cy, r * 0.3f, fill)
        fill.color = alpha(0xFFE9ECF1.toInt(), a * 0.8f)
        c.drawCircle(cx, cy, r * 0.22f, fill)
        fill.color = alpha(0xFF0B1018.toInt(), a)
        c.drawCircle(cx, cy, r * 0.09f, fill)
        stroke.color = alpha(0xFFFFFFFF.toInt(), a * 0.45f)
        stroke.strokeWidth = max(1f, r * 0.03f)
        c.drawCircle(cx, cy, r, stroke)
    }

    /**
     * The grey console seen from above at a slight angle: a lid with the disc window, power and reset keys
     * and two controller ports along the front. [s] is half its width.
     */
    fun console(c: Canvas, cx: Float, cy: Float, s: Float, a: Float = 1f, spin: Float = -1f) {
        val h = s * 0.62f
        fill.style = Paint.Style.FILL
        fill.color = alpha(0xFF000000.toInt(), 0.35f * a)
        rect.set(cx - s, cy - h + s * 0.06f, cx + s, cy + h + s * 0.06f)
        c.drawRoundRect(rect, s * 0.1f, s * 0.1f, fill)
        fill.color = alpha(PS_GREY, a)
        rect.set(cx - s, cy - h, cx + s, cy + h)
        c.drawRoundRect(rect, s * 0.1f, s * 0.1f, fill)
        // The front strip with the two controller ports.
        fill.color = alpha(PS_GREY_DARK, a)
        rect.set(cx - s, cy + h * 0.55f, cx + s, cy + h)
        c.drawRoundRect(rect, s * 0.1f, s * 0.1f, fill)
        for (k in 0..1) {
            val px = cx - s * 0.62f + k * s * 0.32f
            fill.color = alpha(0xFF2A2E36.toInt(), a)
            rect.set(px - s * 0.11f, cy + h * 0.66f, px + s * 0.11f, cy + h * 0.88f)
            c.drawRoundRect(rect, s * 0.03f, s * 0.03f, fill)
        }
        // The round disc lid on the left half.
        val lx = cx - s * 0.36f
        val ly = cy - h * 0.12f
        val lr = h * 0.58f
        fill.color = alpha(0xFFA9AEB8.toInt(), a)
        c.drawCircle(lx, ly, lr, fill)
        stroke.color = alpha(PS_SHADOW, a)
        stroke.strokeWidth = max(1f, s * 0.015f)
        c.drawCircle(lx, ly, lr, stroke)
        if (spin >= 0f) disc(c, lx, ly, lr * 0.82f, spin, a)
        // Open, power and reset keys on the right.
        for (k in 0 until 3) {
            val bx = cx + s * 0.3f + k * s * 0.22f
            fill.color = alpha(if (k == 1) 0xFF6E7380.toInt() else 0xFF9CA1AC.toInt(), a)
            c.drawCircle(bx, cy - h * 0.05f, s * 0.07f, fill)
        }
        fill.color = alpha(0xFF5FE08E.toInt(), a)
        c.drawCircle(cx + s * 0.52f, cy + h * 0.25f, s * 0.025f, fill)
    }

    /**
     * The DualShock pad: grey body and grips, D-pad, face buttons, two sticks and the ANALOG key with its LED.
     * [analog] lights the LED (0..1). [lx]..[ry] push the sticks; [dpadDir] and [face] light a key.
     */
    fun pad(
        c: Canvas, cx: Float, cy: Float, s: Float, d: Float,
        analog: Float = 0f, lx: Float = 0f, ly: Float = 0f, rx: Float = 0f, ry: Float = 0f,
        dpadDir: Int = -1, dpadPress: Float = 0f, face: Int = -1, facePress: Float = 0f,
        shoulders: FloatArray? = null, selectPress: Float = 0f, startPress: Float = 0f, a: Float = 1f
    ) {
        Ck.d = d
        fill.style = Paint.Style.FILL
        // Shoulder keys peek out above the body: L2 L1 … R1 R2.
        val names = arrayOf("L2", "L1", "R1", "R2")
        for (k in 0 until 4) {
            val left = k < 2
            val outer = k == 0 || k == 3
            val x0 = if (left) cx - s * (if (outer) 0.86f else 0.84f) else cx + s * (if (outer) 0.46f else 0.44f)
            val top = cy - s * (if (outer) 0.53f else 0.41f)
            Ck.shoulder(c, x0, top, x0 + s * 0.4f, top + s * 0.1f, names[k], a, shoulders?.get(k) ?: 0f)
        }
        // Body: centre block and two grips, with a soft shadow.
        for (pass in 0..1) {
            val off = if (pass == 0) s * 0.04f else 0f
            fill.color = alpha(if (pass == 0) 0xFF000000.toInt() else PS_GREY, if (pass == 0) 0.35f * a else a)
            rect.set(cx - s * 0.78f, cy - s * 0.33f + off, cx + s * 0.78f, cy + s * 0.12f + off)
            c.drawRoundRect(rect, s * 0.2f, s * 0.2f, fill)
            for (side in arrayOf(-1f, 1f)) {
                c.save()
                c.translate(cx + side * s * 0.6f, cy + s * 0.12f + off)
                c.rotate(-side * 16f)
                rect.set(-s * 0.2f, -s * 0.3f, s * 0.2f, s * 0.36f)
                c.drawRoundRect(rect, s * 0.2f, s * 0.2f, fill)
                c.restore()
            }
        }
        // Darker wells behind the D-pad and the face buttons.
        fill.color = alpha(0xFFA3A8B2.toInt(), a)
        c.drawCircle(cx - s * 0.6f, cy - s * 0.1f, s * 0.21f, fill)
        c.drawCircle(cx + s * 0.6f, cy - s * 0.1f, s * 0.21f, fill)
        Ck.dpad(c, cx - s * 0.6f, cy - s * 0.1f, s * 0.15f, a, dpadDir, dpadPress)
        val g = s * 0.12f
        for (k in 0 until 4) {
            Ck.faceButton(c, Ck.faceX(k, cx + s * 0.6f, g), Ck.faceY(k, cy - s * 0.1f, g), s * 0.058f, k, a, if (k == face) facePress else 0f)
        }
        // Select and start.
        for (k in 0..1) {
            val p = if (k == 0) selectPress else startPress
            rect.set(cx + (if (k == 0) -0.2f else 0.08f) * s, cy - s * 0.2f, cx + (if (k == 0) -0.08f else 0.2f) * s, cy - s * 0.16f)
            if (p > 0f) Ck.glow(c, rect.centerX(), rect.centerY(), s * 0.06f, Ck.TEAL, p * a)
            fill.color = alpha(Ck.mixColor(0xFF3A3F4A.toInt(), Ck.TEAL, p), a)
            c.drawRoundRect(rect, s * 0.02f, s * 0.02f, fill)
        }
        // Sticks.
        Ck.stick(c, cx - s * 0.27f, cy + s * 0.14f, s * 0.13f, lx, ly, a, physical = true)
        Ck.stick(c, cx + s * 0.27f, cy + s * 0.14f, s * 0.13f, rx, ry, a, physical = true)
        // ANALOG key with its red LED.
        fill.color = alpha(0xFF3A3F4A.toInt(), a)
        c.drawCircle(cx, cy + s * 0.04f, s * 0.035f, fill)
        led(c, cx, cy - s * 0.06f, s * 0.022f, analog, a)
    }

    /** A small round LED, dark when off and glowing red when on. */
    fun led(c: Canvas, x: Float, y: Float, r: Float, on: Float, a: Float = 1f) {
        if (on > 0.01f) EmuKit.glow(c, x, y, r, alpha(LED_RED, on * a), on)
        fill.style = Paint.Style.FILL
        fill.color = alpha(Ck.mixColor(0xFF4A2524.toInt(), LED_RED, on), a)
        c.drawCircle(x, y, r, fill)
    }

    /** A document glyph with a folded corner and a short extension tag such as "PPF". */
    fun file(c: Canvas, cx: Float, cy: Float, s: Float, tag: String, color: Int, a: Float = 1f) {
        val w = s * 0.78f
        val f = s * 0.32f
        path.reset()
        path.moveTo(cx - w / 2f, cy - s)
        path.lineTo(cx + w / 2f - f, cy - s)
        path.lineTo(cx + w / 2f, cy - s + f)
        path.lineTo(cx + w / 2f, cy + s)
        path.lineTo(cx - w / 2f, cy + s)
        path.close()
        fill.style = Paint.Style.FILL
        fill.color = alpha(0xFF1B2636.toInt(), a)
        c.drawPath(path, fill)
        stroke.color = alpha(color, 0.9f * a)
        stroke.strokeWidth = max(1f, s * 0.07f)
        c.drawPath(path, stroke)
        c.drawLine(cx + w / 2f - f, cy - s, cx + w / 2f - f, cy - s + f, stroke)
        c.drawLine(cx + w / 2f - f, cy - s + f, cx + w / 2f, cy - s + f, stroke)
        EmuKit.label(c, tag, cx, cy + s * 0.3f, s * (if (tag.length > 3) 0.3f else 0.38f), alpha(color, a))
    }

    /**
     * A memory module filled to [k] of its capacity with [color]; [tag] is printed on it (such as "2 MB").
     */
    fun ram(c: Canvas, l: Float, t: Float, r: Float, b: Float, k: Float, color: Int, tag: String?, u: Float, a: Float = 1f) {
        rect.set(l, t, r, b)
        fill.style = Paint.Style.FILL
        fill.color = alpha(0xFF13202E.toInt(), a)
        c.drawRoundRect(rect, u * 1.2f, u * 1.2f, fill)
        if (k > 0f) {
            rect.set(l, t, l + (r - l) * k.coerceIn(0f, 1f), b)
            fill.color = alpha(color, 0.8f * a)
            c.drawRoundRect(rect, u * 1.2f, u * 1.2f, fill)
        }
        // Gold contacts along the bottom edge.
        fill.color = alpha(0xFFE0B65A.toInt(), a)
        var x = l + u * 1.6f
        while (x < r - u * 1.6f) {
            rect.set(x, b, x + u * 0.9f, b + u * 1.6f)
            c.drawRect(rect, fill)
            x += u * 2f
        }
        rect.set(l, t, r, b)
        stroke.color = alpha(0xFFFFFFFF.toInt(), 0.35f * a)
        stroke.strokeWidth = u * 0.4f
        c.drawRoundRect(rect, u * 1.2f, u * 1.2f, stroke)
        if (tag != null) EmuKit.label(c, tag, (l + r) / 2f, (t + b) / 2f, (b - t) * 0.42f, alpha(INK, a))
    }

    /** A rounded progress bar from [l] to [r] filled to [k]. */
    fun bar(c: Canvas, l: Float, t: Float, r: Float, b: Float, k: Float, color: Int) {
        val rad = (b - t) / 2f
        rect.set(l, t, r, b)
        fill.style = Paint.Style.FILL
        fill.color = 0x26FFFFFF
        c.drawRoundRect(rect, rad, rad, fill)
        if (k > 0.001f) {
            rect.set(l, t, l + (r - l) * k.coerceIn(0f, 1f), b)
            fill.color = color
            c.drawRoundRect(rect, rad, rad, fill)
        }
    }

    /** An SD card, the storage games are read from. */
    fun sdCard(c: Canvas, cx: Float, cy: Float, s: Float, color: Int = MUTED) {
        path.reset()
        path.moveTo(cx - s * 0.55f, cy - s * 0.75f)
        path.lineTo(cx + s * 0.25f, cy - s * 0.75f)
        path.lineTo(cx + s * 0.55f, cy - s * 0.45f)
        path.lineTo(cx + s * 0.55f, cy + s * 0.75f)
        path.lineTo(cx - s * 0.55f, cy + s * 0.75f)
        path.close()
        fill.style = Paint.Style.FILL
        fill.color = 0xFF1B2636.toInt()
        c.drawPath(path, fill)
        stroke.color = color
        stroke.strokeWidth = max(1f, s * 0.08f)
        c.drawPath(path, stroke)
        for (k in 0 until 4) {
            val x = cx - s * 0.36f + k * s * 0.2f
            c.drawLine(x, cy - s * 0.55f, x, cy - s * 0.3f, stroke)
        }
    }

    /** A dark rounded frame standing for a TV screen; returns its inner picture in [rect]. */
    fun screenFrame(c: Canvas, l: Float, t: Float, r: Float, b: Float, u: Float) {
        rect.set(l - u, t - u, r + u, b + u)
        fill.style = Paint.Style.FILL
        fill.color = 0xFF1A1F27.toInt()
        c.drawRoundRect(rect, u * 1.6f, u * 1.6f, fill)
        stroke.color = 0x55FFFFFF
        stroke.strokeWidth = u * 0.35f
        c.drawRoundRect(rect, u * 1.6f, u * 1.6f, stroke)
        rect.set(l, t, r, b)
    }

    /** Points on a ring, for little packets that travel around a centre. */
    fun orbitX(cx: Float, r: Float, a: Float) = cx + cos(a) * r
    fun orbitY(cy: Float, r: Float, a: Float) = cy + sin(a) * r

    fun clamp01(v: Float) = min(1f, max(0f, v))
}
