package com.sbro.emucorer.ui.onboarding

import android.graphics.Canvas
import android.graphics.LinearGradient
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RadialGradient
import android.graphics.RectF
import android.graphics.Shader
import android.graphics.SweepGradient
import android.graphics.Typeface
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.Canvas as ComposeCanvas
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.runtime.withFrameNanos
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.luminance
import androidx.compose.ui.graphics.drawscope.drawIntoCanvas
import androidx.compose.ui.graphics.nativeCanvas
import androidx.compose.ui.graphics.toArgb
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.cos
import kotlin.math.floor
import kotlin.math.max
import kotlin.math.min
import kotlin.math.sin

/** The animated picture at the top of an onboarding page. */
internal enum class OnboardingScene { ConsoleWelcome, DiscPower, JewelShelf, Pro }

/**
 * How wide an onboarding page's content may grow: a phone column on phones, most of the screen on tablets, so
 * the picture and texts scale with the screen instead of staying phone-sized in the middle of a tablet.
 */
@Composable
internal fun onboardingContentMaxWidth(): Dp {
    val width = LocalConfiguration.current.screenWidthDp
    return if (width >= 600) min(width * 0.8f, 720f).dp else 480.dp
}

/**
 * A small looping animation that shows what an onboarding page is about, drawn in code like the setting
 * help previews. [compact] is for pages that have cards under the picture, so it takes less height there.
 */
@Composable
internal fun OnboardingSceneCard(
    scene: OnboardingScene,
    modifier: Modifier = Modifier,
    compact: Boolean = false,
    /** A size worked out by the caller (the landscape column); skips the screen-share cap. */
    exactWidth: Dp? = null
) {
    var time by remember { mutableFloatStateOf(0f) }
    LaunchedEffect(scene) {
        val start = withFrameNanos { it }
        while (true) {
            withFrameNanos { now -> time = (now - start) / 1_000_000_000f }
        }
    }
    val primary = MaterialTheme.colorScheme.primary.toArgb()
    val tertiary = MaterialTheme.colorScheme.tertiary.toArgb()
    val renderer = remember(scene) { OnboardingSceneRenderer(scene) }
    val configuration = LocalConfiguration.current
    val aspect = if (compact) 2f else 16f / 10f
    // Keep the picture inside a share of the screen height, so a short landscape window never loses the title.
    // In landscape the full-size picture has the left column to itself (the title sits on the right), while
    // a compact one shares it with the title.
    val landscape = configuration.screenWidthDp > configuration.screenHeightDp
    val share = when {
        landscape && compact -> 0.52f
        landscape -> 0.62f
        compact -> 0.2f
        else -> 0.3f
    }
    // No fixed size: the picture follows the screen, so a tablet gets a big picture, not a phone-sized one.
    val cap = if (landscape) configuration.screenWidthDp * 0.45f else configuration.screenWidthDp - 48f
    val maxWidth: Dp = min(cap, configuration.screenHeightDp * share * aspect).dp
    val shape = RoundedCornerShape(24.dp)
    // Light themes get a light stage (backdrops, routes, sparkles); devices and screens stay dark, like real ones.
    val light = MaterialTheme.colorScheme.background.luminance() > 0.5f
    Surface(
        // The cap goes first: a fillMaxWidth from the caller would otherwise pin the width and the cap would do nothing.
        modifier = (if (exactWidth != null) Modifier.width(exactWidth) else Modifier.widthIn(max = maxWidth)).then(modifier),
        shape = shape,
        color = if (light) MaterialTheme.colorScheme.surface else Color.Black,
        border = BorderStroke(1.dp, MaterialTheme.colorScheme.primary.copy(alpha = if (light) 0.25f else 0.35f))
    ) {
        ComposeCanvas(
            Modifier
                .fillMaxWidth()
                .aspectRatio(aspect)
                .clip(shape)
        ) {
            val t = time
            drawIntoCanvas { canvas ->
                renderer.draw(canvas.nativeCanvas, size.width, size.height, t, density, primary, tertiary, light)
            }
        }
    }
}

private class OnboardingSceneRenderer(private val scene: OnboardingScene) {
    private val fill = Paint(Paint.ANTI_ALIAS_FLAG)
    private val stroke = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; strokeCap = Paint.Cap.ROUND; strokeJoin = Paint.Join.ROUND }
    private val text = Paint(Paint.ANTI_ALIAS_FLAG).apply { typeface = Typeface.create(Typeface.DEFAULT, Typeface.BOLD); textAlign = Paint.Align.CENTER }
    private val path = Path()
    private val path2 = Path()
    private val rect = RectF()
    private var d = 1f

    private var light = false

    fun draw(c: Canvas, w: Float, h: Float, t: Float, density: Float, primary: Int, tertiary: Int, light: Boolean = false) {
        d = density
        this.light = light
        when (scene) {
            OnboardingScene.ConsoleWelcome -> consoleWelcome(c, w, h, t, primary, tertiary)
            OnboardingScene.DiscPower -> discPower(c, w, h, t, primary, tertiary)
            OnboardingScene.JewelShelf -> jewelShelf(c, w, h, t, primary)
            OnboardingScene.Pro -> pro(c, w, h, t, primary)
        }
    }

    // ---- shared bits ----

    /** Marks drawn straight on the stage: white on the dark stage, deep slate on the light one. */
    private fun ink(alpha: Float): Int = withAlpha(if (light) 0xFF334155.toInt() else 0xFFFFFFFF.toInt(), alpha)

    private fun backdrop(c: Canvas, w: Float, h: Float, accent: Int) {
        fill.color = 0xFF000000.toInt()
        fill.shader = if (light) {
            LinearGradient(0f, 0f, 0f, h, mix(0xFFF8FAFD.toInt(), accent, 0.10f), 0xFFE6ECF4.toInt(), Shader.TileMode.CLAMP)
        } else {
            LinearGradient(0f, 0f, 0f, h, mix(0xFF0B0E16.toInt(), accent, 0.22f), 0xFF06070B.toInt(), Shader.TileMode.CLAMP)
        }
        c.drawRect(0f, 0f, w, h, fill)
        fill.color = 0xFF000000.toInt()
        fill.shader = RadialGradient(w * 0.5f, h * 0.35f, max(w, h) * 0.6f, withAlpha(accent, if (light) 0.16f else 0.28f), 0, Shader.TileMode.CLAMP)
        c.drawRect(0f, 0f, w, h, fill)
        fill.shader = null
    }

    private fun star(p: Path, cx: Float, cy: Float, outer: Float, inner: Float, points: Int, rot: Float) {
        p.reset()
        for (i in 0 until points * 2) {
            val r = if (i % 2 == 0) outer else inner
            val a = rot - PI.toFloat() / 2 + i * PI.toFloat() / points
            val x = cx + cos(a) * r
            val y = cy + sin(a) * r
            if (i == 0) p.moveTo(x, y) else p.lineTo(x, y)
        }
        p.close()
    }

    private fun sparkle(c: Canvas, cx: Float, cy: Float, r: Float, color: Int) {
        star(path2, cx, cy, r, r * 0.28f, 4, 0f)
        // A white sparkle would vanish on the light stage; it becomes a slate one with the same alpha.
        fill.color = if (light && (color and 0xFFFFFF) == 0xFFFFFF) ink(((color ushr 24) and 0xFF) / 255f) else color
        c.drawPath(path2, fill)
    }

    private fun heart(c: Canvas, x: Float, y: Float, s: Float, color: Int) {
        path.reset()
        path.moveTo(x, y + s * 0.9f)
        path.cubicTo(x - s * 1.4f, y - s * 0.1f, x - s * 0.6f, y - s * 1.1f, x, y - s * 0.35f)
        path.cubicTo(x + s * 0.6f, y - s * 1.1f, x + s * 1.4f, y - s * 0.1f, x, y + s * 0.9f)
        path.close()
        fill.color = color
        c.drawPath(path, fill)
        stroke.color = 0xFFFFFFFF.toInt()
        stroke.strokeWidth = 1.4f * d
        c.drawPath(path, stroke)
    }

    /** A flat disc seen face-on: silver with a turning highlight, a dark hub ring and an accent edge. */
    private fun discFace(c: Canvas, x: Float, y: Float, r: Float, angle: Float, accent: Int) {
        fill.color = 0xFF000000.toInt()
        fill.shader = RadialGradient(x, y, r, intArrayOf(0xFF1B2030.toInt(), 0xFFDDE2EC.toInt(), 0xFF8B94A6.toInt()), floatArrayOf(0.16f, 0.55f, 1f), Shader.TileMode.CLAMP)
        c.drawCircle(x, y, r, fill)
        c.save()
        c.rotate(angle, x, y)
        fill.color = 0xFF000000.toInt()
        fill.shader = SweepGradient(x, y, intArrayOf(0x00FFFFFF, 0x99FFFFFF.toInt(), 0x00FFFFFF, 0x55FFFFFF, 0x00FFFFFF), null)
        c.drawCircle(x, y, r, fill)
        c.restore()
        fill.shader = null
        stroke.color = withAlpha(accent, 0.75f)
        stroke.strokeWidth = 1f * d
        c.drawCircle(x, y, r, stroke)
        fill.color = 0xFF10131C.toInt()
        c.drawCircle(x, y, r * 0.2f, fill)
        stroke.color = withAlpha(0xFFFFFFFF.toInt(), 0.35f)
        c.drawCircle(x, y, r * 0.2f, stroke)
    }

    private fun ramp(p: Float, a: Float, b: Float) = ease(((p - a) / (b - a)).coerceIn(0f, 1f))

    /** Like [ramp] but overshooting a little before it settles, for things that pop into place. */
    private fun pop(p: Float, a: Float, b: Float): Float {
        val s = ((p - a) / (b - a)).coerceIn(0f, 1f) - 1f
        return 1f + 2.70158f * s * s * s + 1.70158f * s * s
    }

    private fun lerp(a: Float, b: Float, f: Float) = a + (b - a) * f

    /** A point at [q] (0..1) along a polyline given as x,y pairs, measured by length. */
    private fun pointOn(tr: FloatArray, q: Float): FloatArray {
        var total = 0f
        var j = 2
        while (j < tr.size) { total += kotlin.math.hypot(tr[j] - tr[j - 2], tr[j + 1] - tr[j - 1]); j += 2 }
        var left = q.coerceIn(0f, 1f) * total
        j = 2
        while (j < tr.size) {
            val seg = kotlin.math.hypot(tr[j] - tr[j - 2], tr[j + 1] - tr[j - 1])
            if (left <= seg || j == tr.size - 2) {
                val f = if (seg > 0f) (left / seg).coerceIn(0f, 1f) else 0f
                return floatArrayOf(tr[j - 2] + (tr[j] - tr[j - 2]) * f, tr[j - 1] + (tr[j + 1] - tr[j - 1]) * f)
            }
            left -= seg
            j += 2
        }
        return floatArrayOf(tr[tr.size - 2], tr[tr.size - 1])
    }

    // ---- Welcome: the lid of a boxy console opens, a disc drops in, the lid closes, the LED turns green and a small screen boots ----

    private fun consoleWelcome(c: Canvas, w: Float, h: Float, t: Float, accent: Int, second: Int) {
        backdrop(c, w, h, accent)
        val p = (t % 7f) / 7f
        val open = ramp(p, 0.1f, 0.24f) * (1f - ramp(p, 0.5f, 0.62f))
        val led = ramp(p, 0.62f, 0.68f) * (1f - ramp(p, 0.9f, 0.96f))
        val tv = ramp(p, 0.66f, 0.8f) * (1f - ramp(p, 0.9f, 0.96f))
        val cx = w * 0.5f
        // Small screen above the console.
        val tw = w * 0.3f
        val th = h * 0.27f
        val tcy = h * 0.22f
        rect.set(cx - tw / 2, tcy - th / 2, cx + tw / 2, tcy + th / 2)
        fill.color = 0xFF0C0F16.toInt()
        c.drawRoundRect(rect, 5 * d, 5 * d, fill)
        stroke.color = withAlpha(accent, 0.3f + 0.45f * tv)
        stroke.strokeWidth = 1.4f * d
        c.drawRoundRect(rect, 5 * d, 5 * d, stroke)
        fill.color = 0xFF1B2030.toInt()
        c.drawRect(cx - tw * 0.08f, tcy + th / 2, cx + tw * 0.08f, tcy + th / 2 + h * 0.05f, fill)
        c.drawRoundRect(cx - tw * 0.22f, tcy + th / 2 + h * 0.045f, cx + tw * 0.22f, tcy + th / 2 + h * 0.065f, d, d, fill)
        rect.set(cx - tw / 2 + 3 * d, tcy - th / 2 + 3 * d, cx + tw / 2 - 3 * d, tcy + th / 2 - 3 * d)
        c.save()
        path2.reset()
        path2.addRoundRect(rect, 3 * d, 3 * d, Path.Direction.CW)
        c.clipPath(path2)
        if (tv > 0f) {
            fill.color = 0xFF000000.toInt()
            fill.shader = LinearGradient(rect.left, rect.top, rect.right, rect.bottom, withAlpha(mix(0xFF0B1226.toInt(), accent, 0.5f), tv), withAlpha(mix(0xFF07120F.toInt(), second, 0.3f), tv), Shader.TileMode.CLAMP)
            c.drawRect(rect, fill)
            fill.shader = null
            for (k in 0 until 12) {
                val x = rect.left + ((k * 0.618f) % 1f) * rect.width()
                val y = rect.bottom - ((t * (0.1f + (k % 4) * 0.03f) + k * 0.17f) % 1f) * rect.height() * 1.1f
                fill.color = withAlpha(if (k % 3 == 0) second else 0xFFFFFFFF.toInt(), tv * 0.45f)
                c.drawCircle(x, y, (0.8f + (k % 3) * 0.5f) * d, fill)
            }
            val boot = ramp(p, 0.66f, 0.78f)
            stroke.color = withAlpha(0xFFFFFFFF.toInt(), (1f - boot) * 0.8f * tv)
            stroke.strokeWidth = 2.2f * d
            c.drawCircle(cx, tcy, rect.height() * (0.15f + 0.9f * boot), stroke)
            val mark = rect.height() * 0.2f * (1f + 0.05f * sin(t * 3f))
            stroke.color = withAlpha(accent, tv)
            stroke.strokeWidth = 1.8f * d
            c.drawCircle(cx, tcy, mark * 1.3f, stroke)
            path.reset()
            path.moveTo(cx - mark * 0.4f, tcy - mark * 0.6f)
            path.lineTo(cx + mark * 0.65f, tcy)
            path.lineTo(cx - mark * 0.4f, tcy + mark * 0.6f)
            path.close()
            fill.color = withAlpha(0xFFFFFFFF.toInt(), tv)
            c.drawPath(path, fill)
        }
        c.restore()
        // Console body: the top face, then the front.
        val bl = cx - w * 0.31f
        val br = cx + w * 0.31f
        val topY = h * 0.47f
        val topB = h * 0.76f
        val frontB = h * 0.89f
        fill.color = 0xFF000000.toInt()
        fill.shader = RadialGradient(cx, frontB, w * 0.45f, withAlpha(accent, 0.1f + 0.22f * led), withAlpha(accent, 0f), Shader.TileMode.CLAMP)
        c.drawOval(cx - w * 0.45f, frontB - h * 0.06f, cx + w * 0.45f, frontB + h * 0.07f, fill)
        fill.shader = null
        rect.set(bl, topB - 4 * d, br, frontB)
        fill.color = 0xFF000000.toInt()
        fill.shader = LinearGradient(0f, rect.top, 0f, rect.bottom, 0xFF8A909C.toInt(), 0xFF565C69.toInt(), Shader.TileMode.CLAMP)
        c.drawRoundRect(rect, 5 * d, 5 * d, fill)
        rect.set(bl, topY, br, topB)
        fill.shader = LinearGradient(0f, rect.top, 0f, rect.bottom, 0xFFC7CBD3.toInt(), 0xFF9CA2AE.toInt(), Shader.TileMode.CLAMP)
        c.drawRoundRect(rect, 6 * d, 6 * d, fill)
        fill.shader = null
        // The pale console needs an edge on the light stage.
        stroke.color = if (light) withAlpha(0xFF475569.toInt(), 0.6f) else withAlpha(0xFFFFFFFF.toInt(), 0.35f)
        stroke.strokeWidth = 1f * d
        c.drawRoundRect(rect, 6 * d, 6 * d, stroke)
        // Buttons and the power LED on the front.
        fill.color = 0x66000000
        for (k in 0..2) {
            val bx = bl + (br - bl) * (0.14f + 0.075f * k)
            c.drawRoundRect(bx - 2.6f * d, topB + h * 0.03f, bx + 2.6f * d, topB + h * 0.03f + h * 0.04f, d, d, fill)
        }
        val ledCol = mix(0xFF7F1D1D.toInt(), 0xFF4ADE80.toInt(), led)
        fill.color = 0xFF000000.toInt()
        fill.shader = RadialGradient(br - (br - bl) * 0.1f, topB + h * 0.045f, 9 * d, withAlpha(0xFF4ADE80.toInt(), 0.6f * led), withAlpha(0xFF4ADE80.toInt(), 0f), Shader.TileMode.CLAMP)
        c.drawCircle(br - (br - bl) * 0.1f, topB + h * 0.045f, 9 * d, fill)
        fill.shader = null
        fill.color = ledCol
        c.drawCircle(br - (br - bl) * 0.1f, topB + h * 0.045f, 2f * d, fill)
        // Disc well, the disc dropping in, then the lid.
        val lcy = (topY + topB) / 2
        val rx = h * 0.2f
        val ry = h * 0.1f
        val hinge = lcy - ry
        if (open > 0f) {
            fill.color = 0xFF2A2F3A.toInt()
            c.drawOval(cx - rx * 1.06f, lcy - ry * 1.06f, cx + rx * 1.06f, lcy + ry * 1.06f, fill)
            fill.color = 0xFF0C0F16.toInt()
            c.drawOval(cx - rx, lcy - ry, cx + rx, lcy + ry, fill)
            stroke.color = withAlpha(accent, 0.5f)
            stroke.strokeWidth = 1f * d
            c.drawOval(cx - rx * 0.55f, lcy - ry * 0.55f, cx + rx * 0.55f, lcy + ry * 0.55f, stroke)
        }
        val drop = ramp(p, 0.2f, 0.42f)
        if (p > 0.2f && p < 0.62f) {
            val sx0 = cx + w * 0.26f
            val sy0 = h * 0.38f
            val dx = lerp(sx0, cx, drop)
            val dy = lerp(sy0, lcy, drop) - sin(drop * PI.toFloat()) * h * 0.1f
            val dr = lerp(rx * 0.9f, rx * 0.86f, drop)
            c.save()
            c.translate(dx, dy)
            c.scale(1f, lerp(0.75f, ry / rx, drop))
            discFace(c, 0f, 0f, dr, t * 220f * (1f - drop * 0.8f), accent)
            c.restore()
        }
        val k = cos(open * 1.45f).coerceIn(0.08f, 1f)
        val lidH = ry * 2f * k
        rect.set(cx - rx * 1.04f, hinge, cx + rx * 1.04f, hinge + lidH)
        fill.color = 0xFF000000.toInt()
        fill.shader = LinearGradient(rect.left, rect.top, rect.right, rect.bottom, 0xFFDDE0E6.toInt(), 0xFF9AA0AC.toInt(), Shader.TileMode.CLAMP)
        c.drawOval(rect, fill)
        fill.shader = null
        stroke.color = if (light) withAlpha(0xFF475569.toInt(), 0.6f) else withAlpha(0xFFFFFFFF.toInt(), 0.5f)
        stroke.strokeWidth = 1f * d
        c.drawOval(rect, stroke)
        if (k > 0.5f) {
            stroke.color = withAlpha(0xFF000000.toInt(), 0.18f)
            c.drawOval(cx - rx * 0.5f, hinge + lidH / 2 - ry * k * 0.5f, cx + rx * 0.5f, hinge + lidH / 2 + ry * k * 0.5f, stroke)
            fill.color = withAlpha(0xFFFFFFFF.toInt(), 0.35f)
            c.drawOval(cx - rx * 0.55f, hinge + lidH * 0.18f, cx - rx * 0.15f, hinge + lidH * 0.3f, fill)
        }
    }

    // ---- Emulation: a laser head reads the tracks of a spinning disc, bits run into a screen where a gem is built ----

    private fun gemFaces(): Array<IntArray> {
        // Vertices: 0..5 crown ring, 6..11 girdle ring, 12 pavilion apex.
        val f = ArrayList<IntArray>()
        f.add(intArrayOf(0, 1, 2, 3, 4, 5))
        for (i in 0 until 6) {
            val n = (i + 1) % 6
            f.add(intArrayOf(i, n, 6 + n))
            f.add(intArrayOf(i, 6 + n, 6 + i))
        }
        for (i in 0 until 6) f.add(intArrayOf(6 + i, 6 + (i + 1) % 6, 12))
        return f.toTypedArray()
    }
    private val gemFaceList = gemFaces()
    private val gemVerts = FloatArray(13 * 3).also { v ->
        for (i in 0 until 6) {
            val a = i * PI.toFloat() / 3f
            v[i * 3] = cos(a) * 0.52f; v[i * 3 + 1] = -0.72f; v[i * 3 + 2] = sin(a) * 0.52f
            val b = a + PI.toFloat() / 6f
            v[(6 + i) * 3] = cos(b) * 1f; v[(6 + i) * 3 + 1] = -0.18f; v[(6 + i) * 3 + 2] = sin(b) * 1f
        }
        v[36] = 0f; v[37] = 1.15f; v[38] = 0f
    }
    private val gemOut = FloatArray(13 * 3)

    private fun discPower(c: Canvas, w: Float, h: Float, t: Float, accent: Int, second: Int) {
        backdrop(c, w, h, accent)
        val period = 7f
        val p = (t % period) / period
        val out = ramp(p, 0.9f, 1f)
        val green = 0xFF34D399.toInt()
        val cdx = w * 0.235f
        val cdy = h * 0.5f
        val rr = h * 0.27f
        // Disc.
        fill.color = 0xFF000000.toInt()
        fill.shader = RadialGradient(cdx, cdy, rr * 1.5f, withAlpha(accent, 0.28f), withAlpha(accent, 0f), Shader.TileMode.CLAMP)
        c.drawCircle(cdx, cdy, rr * 1.5f, fill)
        fill.shader = null
        discFace(c, cdx, cdy, rr, t * 160f, accent)
        stroke.strokeWidth = 0.7f * d
        for (k in 0 until 7) {
            stroke.color = withAlpha(0xFF000000.toInt(), 0.16f)
            c.drawCircle(cdx, cdy, rr * (0.36f + 0.09f * k), stroke)
        }
        val headR = rr * (0.5f + 0.38f * (0.5f + 0.5f * sin(t * 0.9f)))
        stroke.color = withAlpha(accent, 0.9f)
        stroke.strokeWidth = 1.4f * d
        c.drawCircle(cdx, cdy, headR, stroke)
        // Rail and laser head.
        val headY = cdy + headR
        stroke.color = ink(if (light) 0.3f else 0.18f)
        stroke.strokeWidth = 1f * d
        c.drawLine(cdx, cdy + rr * 0.3f, cdx, cdy + rr * 1.12f, stroke)
        rect.set(cdx - rr * 0.2f, headY - rr * 0.09f, cdx + rr * 0.2f, headY + rr * 0.09f)
        fill.color = 0xFF171B26.toInt()
        c.drawRoundRect(rect, 2 * d, 2 * d, fill)
        stroke.color = withAlpha(accent, 0.8f)
        c.drawRoundRect(rect, 2 * d, 2 * d, stroke)
        fill.color = 0xFF000000.toInt()
        fill.shader = RadialGradient(cdx, headY, rr * 0.3f, withAlpha(accent, 0.9f), withAlpha(accent, 0f), Shader.TileMode.CLAMP)
        c.drawCircle(cdx, headY, rr * 0.3f, fill)
        fill.shader = null
        fill.color = 0xFFFFFFFF.toInt()
        c.drawCircle(cdx, headY, 1.5f * d, fill)
        // Screen.
        val sl = w * 0.49f
        val sr = w * 0.95f
        val st = h * 0.12f
        val sb = h * 0.74f
        // Bits along a wire from the disc to the screen.
        val wire = floatArrayOf(cdx + rr * 0.2f, headY, cdx + rr * 1.1f, cdy + rr * 0.1f, sl - 3 * d, cdy)
        path.reset()
        path.moveTo(wire[0], wire[1])
        path.lineTo(wire[2], wire[3])
        path.lineTo(wire[4], wire[5])
        stroke.color = withAlpha(accent, 0.22f)
        stroke.strokeWidth = 1.2f * d
        c.drawPath(path, stroke)
        for (k in 0 until 9) {
            val q = (t * 0.45f + k / 9f) % 1f
            val pt = pointOn(wire, q)
            val a = sin(q * PI.toFloat())
            fill.color = withAlpha(if (k % 3 == 0) ink(1f) else accent, a * (1f - out))
            c.drawRect(pt[0] - 1.4f * d, pt[1] - 1.4f * d, pt[0] + 1.4f * d, pt[1] + 1.4f * d, fill)
        }
        rect.set(sl, st, sr, sb)
        fill.color = 0xFF0C0F16.toInt()
        c.drawRoundRect(rect, 8 * d, 8 * d, fill)
        stroke.color = withAlpha(accent, 0.45f)
        stroke.strokeWidth = 1.4f * d
        c.drawRoundRect(rect, 8 * d, 8 * d, stroke)
        rect.set(sl + 3 * d, st + 3 * d, sr - 3 * d, sb - 3 * d)
        c.save()
        path2.reset()
        path2.addRoundRect(rect, 5 * d, 5 * d, Path.Direction.CW)
        c.clipPath(path2)
        fill.color = 0xFF000000.toInt()
        fill.shader = LinearGradient(0f, rect.top, 0f, rect.bottom, mix(0xFF0A1226.toInt(), accent, 0.3f), 0xFF05070C.toInt(), Shader.TileMode.CLAMP)
        c.drawRect(rect, fill)
        fill.shader = null
        // Floor grid.
        stroke.color = withAlpha(accent, 0.18f)
        stroke.strokeWidth = 0.8f * d
        val gy = rect.top + rect.height() * 0.78f
        for (k in 0..6) {
            val gx = rect.left + rect.width() * k / 6f
            c.drawLine(rect.centerX() + (gx - rect.centerX()) * 0.3f, gy, gx - (rect.centerX() - gx) * 0.9f, rect.bottom, stroke)
        }
        for (k in 0..2) {
            val yy = gy + (rect.bottom - gy) * (k / 2f) * (k / 2f + 0.15f)
            c.drawLine(rect.left, yy, rect.right, yy, stroke)
        }
        // Gem: wireframe first, then flat-shaded face by face.
        val gcx = rect.centerX()
        val gcy = rect.top + rect.height() * 0.47f
        val gs = rect.height() * 0.3f
        val ay = t * 0.9f
        val ax = 0.38f
        val sy = sin(ay); val cyv = cos(ay); val sxv = sin(ax); val cxv = cos(ax)
        for (v in 0 until 13) {
            val x = gemVerts[v * 3]; val y = gemVerts[v * 3 + 1]; val z = gemVerts[v * 3 + 2]
            val x1 = x * cyv + z * sy
            val z1 = -x * sy + z * cyv
            val y2 = y * cxv - z1 * sxv
            val z2 = y * sxv + z1 * cxv
            gemOut[v * 3] = x1; gemOut[v * 3 + 1] = y2; gemOut[v * 3 + 2] = z2
        }
        val build = ((p - 0.1f) / 0.55f).coerceIn(0f, 1f)
        val dark = mix(0xFF0B1220.toInt(), accent, 0.3f)
        val lightC = mix(accent, 0xFFFFFFFF.toInt(), 0.6f)
        val nf = gemFaceList.size
        for ((fi, f) in gemFaceList.withIndex()) {
            var mx = 0f; var my = 0f; var mz = 0f
            for (v in f) { mx += gemOut[v * 3]; my += gemOut[v * 3 + 1]; mz += gemOut[v * 3 + 2] }
            mx /= f.size; my /= f.size; mz /= f.size
            val a0 = f[0]; val a1 = f[1]; val a2 = f[2]
            val ux = gemOut[a1 * 3] - gemOut[a0 * 3]; val uy = gemOut[a1 * 3 + 1] - gemOut[a0 * 3 + 1]; val uz = gemOut[a1 * 3 + 2] - gemOut[a0 * 3 + 2]
            val vx = gemOut[a2 * 3] - gemOut[a0 * 3]; val vy = gemOut[a2 * 3 + 1] - gemOut[a0 * 3 + 1]; val vz = gemOut[a2 * 3 + 2] - gemOut[a0 * 3 + 2]
            var nx = uy * vz - uz * vy; var ny = uz * vx - ux * vz; var nz = ux * vy - uy * vx
            if (nx * mx + ny * my + nz * mz < 0f) { nx = -nx; ny = -ny; nz = -nz }
            if (nz <= 0f) continue
            val nl = kotlin.math.sqrt(nx * nx + ny * ny + nz * nz).coerceAtLeast(0.0001f)
            val lum = ((-nx * 0.4f - ny * 0.55f + nz * 0.7f) / nl).coerceIn(0f, 1f)
            path.reset()
            for ((j, v) in f.withIndex()) {
                val px = gcx + gemOut[v * 3] * gs
                val py = gcy + gemOut[v * 3 + 1] * gs
                if (j == 0) path.moveTo(px, py) else path.lineTo(px, py)
            }
            path.close()
            val fa = (build * (nf + 3) - fi).coerceIn(0f, 1f) * (1f - out)
            if (fa > 0f) {
                fill.color = withAlpha(mix(dark, if (fi % 2 == 0) lightC else mix(lightC, second, 0.4f), 0.15f + 0.85f * lum), fa)
                c.drawPath(path, fill)
            }
            stroke.color = withAlpha(mix(accent, 0xFFFFFFFF.toInt(), 0.5f), 0.95f - 0.5f * fa)
            stroke.strokeWidth = 1f * d
            c.drawPath(path, stroke)
        }
        c.restore()
        // Readout.
        rect.set(w * 0.6f, h * 0.8f, w * 0.95f, h * 0.95f)
        fill.color = if (light) 0xFF0D1512.toInt() else 0xCC0D1512.toInt()
        c.drawRoundRect(rect, 7 * d, 7 * d, fill)
        stroke.color = withAlpha(green, 0.35f)
        stroke.strokeWidth = 1f * d
        c.drawRoundRect(rect, 7 * d, 7 * d, stroke)
        text.color = 0xFFFFFFFF.toInt()
        text.textSize = h * 0.115f
        c.drawText("60", rect.left + rect.width() * 0.3f, rect.bottom - h * 0.03f, text)
        text.color = withAlpha(green, 0.95f)
        text.textSize = h * 0.07f
        c.drawText("FPS", rect.left + rect.width() * 0.7f, rect.bottom - h * 0.035f, text)
    }

    // ---- Library: square cases with a spine fan out in an arc, a memory card slides in and its blocks fill with saves ----

    private val jewelTints = intArrayOf(
        0xFFF97316.toInt(), 0xFF7C2D12.toInt(),
        0xFF22D3EE.toInt(), 0xFF0E3A5B.toInt(),
        0xFFA3E635.toInt(), 0xFF1A3B1F.toInt(),
        0xFFFACC15.toInt(), 0xFF3D2A05.toInt(),
        0xFF38BDF8.toInt(), 0xFF101C3A.toInt(),
        0xFFEF4444.toInt(), 0xFF450A0A.toInt()
    )

    private fun jewelCase(c: Canvas, s: Float, i: Int, t: Float, accent: Int) {
        val light = jewelTints[(i % 6) * 2]
        val dark = jewelTints[(i % 6) * 2 + 1]
        rect.set(-s / 2, -s / 2, s / 2, s / 2)
        fill.color = 0xFF000000.toInt()
        fill.shader = LinearGradient(rect.left, rect.top, rect.right, rect.bottom, mix(0xFF2A303E.toInt(), accent, 0.15f), 0xFF11141B.toInt(), Shader.TileMode.CLAMP)
        c.drawRoundRect(rect, 2 * d, 2 * d, fill)
        fill.shader = null
        // Cover art inside the clear case.
        val inset = s * 0.05f
        rect.set(-s / 2 + s * 0.15f, -s / 2 + inset, s / 2 - inset, s / 2 - inset)
        c.save()
        path.reset()
        path.addRoundRect(rect, 1.5f * d, 1.5f * d, Path.Direction.CW)
        c.clipPath(path)
        fill.color = 0xFF000000.toInt()
        fill.shader = LinearGradient(0f, rect.top, 0f, rect.bottom, dark, mix(dark, light, 0.55f), Shader.TileMode.CLAMP)
        c.drawRect(rect, fill)
        fill.shader = null
        val ax = rect.centerX()
        when (i % 3) {
            0 -> {
                fill.color = light
                c.drawCircle(ax, rect.top + rect.height() * 0.4f, s * 0.17f, fill)
                fill.color = withAlpha(dark, 0.95f)
                path2.reset()
                path2.moveTo(rect.left, rect.bottom)
                path2.lineTo(rect.left + rect.width() * 0.3f, rect.top + rect.height() * 0.62f)
                path2.lineTo(rect.left + rect.width() * 0.6f, rect.top + rect.height() * 0.78f)
                path2.lineTo(rect.right, rect.top + rect.height() * 0.6f)
                path2.lineTo(rect.right, rect.bottom)
                path2.close()
                c.drawPath(path2, fill)
            }
            1 -> {
                fill.color = light
                star(path2, ax, rect.top + rect.height() * 0.45f, s * 0.24f, s * 0.1f, 5, t * 0.3f)
                c.drawPath(path2, fill)
            }
            else -> {
                stroke.color = withAlpha(light, 0.9f)
                stroke.strokeWidth = s * 0.04f
                for (k in 0 until 4) {
                    val yy = rect.top + rect.height() * (0.35f + k * 0.12f)
                    c.drawLine(rect.left, yy + s * 0.15f, rect.right, yy - s * 0.2f, stroke)
                }
            }
        }
        fill.color = 0xD9FFFFFF.toInt()
        c.drawRoundRect(rect.left + rect.width() * 0.12f, rect.bottom - rect.height() * 0.2f, rect.right - rect.width() * 0.12f, rect.bottom - rect.height() * 0.13f, d, d, fill)
        c.restore()
        // Spine with title lines.
        fill.color = withAlpha(light, 0.9f)
        c.drawRect(-s / 2, -s / 2, -s / 2 + s * 0.12f, s / 2, fill)
        fill.color = 0x66000000
        for (k in 0 until 5) c.drawRect(-s / 2 + s * 0.03f, -s / 2 + s * (0.12f + k * 0.17f), -s / 2 + s * 0.09f, -s / 2 + s * (0.12f + k * 0.17f) + s * 0.08f, fill)
        // Glossy corner.
        path.reset()
        path.moveTo(-s / 2 + s * 0.12f, -s / 2)
        path.lineTo(s / 2 - s * 0.35f, -s / 2)
        path.lineTo(-s / 2 + s * 0.12f, -s / 2 + s * 0.6f)
        path.close()
        fill.color = 0xFF000000.toInt()
        fill.shader = LinearGradient(-s / 2, -s / 2, 0f, 0f, 0x55FFFFFF, 0x00FFFFFF, Shader.TileMode.CLAMP)
        c.drawPath(path, fill)
        fill.shader = null
        rect.set(-s / 2, -s / 2, s / 2, s / 2)
        stroke.color = withAlpha(0xFFFFFFFF.toInt(), 0.4f)
        stroke.strokeWidth = 1f * d
        c.drawRoundRect(rect, 2 * d, 2 * d, stroke)
    }

    private fun jewelShelf(c: Canvas, w: Float, h: Float, t: Float, accent: Int) {
        backdrop(c, w, h, accent)
        val period = 8f
        val round = floor(t / period).toInt()
        val p = (t % period) / period
        val out = ramp(p, 0.9f, 1f)
        val pivX = w * 0.37f
        val pivY = h * 1.18f
        val rad = h * 0.82f
        val s = h * 0.34f
        for (i in 0 until 5) {
            val f = ramp(p, 0.04f + i * 0.03f, 0.22f + i * 0.03f) * (1f - out)
            val ang = (i - 2) * 13f * f
            c.save()
            c.translate(pivX, pivY)
            c.rotate(ang)
            c.translate(0f, -rad)
            val sc = 0.6f + 0.4f * f
            c.scale(sc, sc)
            jewelCase(c, s, round * 3 + i, t, accent)
            c.restore()
        }
        // Memory card sliding in.
        val slide = ramp(p, 0.36f, 0.5f) * (1f - out)
        val cw = w * 0.29f
        val chh = h * 0.46f
        val cardX = lerp(w * 1.05f, w * 0.69f, slide)
        val cardY = h * 0.5f
        if (slide > 0f) {
            val x0 = cardX
            val y0 = cardY
            path.reset()
            path.moveTo(x0, y0)
            path.lineTo(x0 + cw - cw * 0.2f, y0)
            path.lineTo(x0 + cw, y0 + cw * 0.2f)
            path.lineTo(x0 + cw, y0 + chh)
            path.lineTo(x0, y0 + chh)
            path.close()
            fill.color = 0xFF000000.toInt()
            fill.shader = LinearGradient(x0, y0, x0 + cw, y0 + chh, mix(0xFF2E3647.toInt(), accent, 0.2f), 0xFF141822.toInt(), Shader.TileMode.CLAMP)
            c.drawPath(path, fill)
            fill.shader = null
            stroke.color = withAlpha(accent, 0.65f)
            stroke.strokeWidth = 1.3f * d
            c.drawPath(path, stroke)
            // Label strip and gold contacts.
            fill.color = withAlpha(0xFFFFFFFF.toInt(), 0.22f)
            c.drawRoundRect(x0 + cw * 0.08f, y0 + chh * 0.06f, x0 + cw * 0.62f, y0 + chh * 0.15f, d, d, fill)
            fill.color = 0xFFD4A94A.toInt()
            for (k in 0 until 6) {
                val gx = x0 + cw * (0.14f + 0.12f * k)
                c.drawRect(gx, y0 + chh * 0.93f, gx + cw * 0.07f, y0 + chh, fill)
            }
            // 15 blocks, filling with little save icons one after another.
            val iconCols = intArrayOf(0xFFF97316.toInt(), 0xFF22D3EE.toInt(), 0xFFA3E635.toInt(), 0xFFFACC15.toInt(), 0xFF38BDF8.toInt())
            val bw = cw * 0.15f
            val bhh = chh * 0.2f
            val gx0 = x0 + cw * 0.08f
            val gy0 = y0 + chh * 0.22f
            for (n in 0 until 15) {
                val col = n % 5
                val row = n / 5
                val bx = gx0 + col * (bw + cw * 0.04f)
                val by = gy0 + row * (bhh + chh * 0.04f)
                fill.color = withAlpha(0xFFFFFFFF.toInt(), 0.1f)
                c.drawRoundRect(bx, by, bx + bw, by + bhh, 1.5f * d, 1.5f * d, fill)
                val fa = pop(p, 0.52f + n * 0.02f, 0.58f + n * 0.02f) * (1f - out)
                if (fa > 0.01f) {
                    val tint = iconCols[(n * 2 + round) % 5]
                    fill.color = withAlpha(tint, 0.3f * fa.coerceAtMost(1f))
                    c.drawRoundRect(bx, by, bx + bw, by + bhh, 1.5f * d, 1.5f * d, fill)
                    fill.color = withAlpha(tint, fa.coerceIn(0f, 1f))
                    val icx = bx + bw / 2
                    val icy = by + bhh / 2
                    val ir = bw * 0.28f * fa
                    when (n % 4) {
                        0 -> c.drawCircle(icx, icy, ir, fill)
                        1 -> c.drawRect(icx - ir, icy - ir, icx + ir, icy + ir, fill)
                        2 -> {
                            path2.reset()
                            path2.moveTo(icx, icy - ir * 1.2f)
                            path2.lineTo(icx + ir * 1.1f, icy + ir)
                            path2.lineTo(icx - ir * 1.1f, icy + ir)
                            path2.close()
                            c.drawPath(path2, fill)
                        }
                        else -> {
                            star(path2, icx, icy, ir * 1.3f, ir * 0.55f, 4, 0f)
                            c.drawPath(path2, fill)
                        }
                    }
                }
            }
        }
    }

    // ---- Pro: a golden star with turning rays, a shine sweeping over it and sparkles in orbit ----

    private fun pro(c: Canvas, w: Float, h: Float, t: Float, accent: Int) {
        backdrop(c, w, h, accent)
        val cx = w / 2
        val cy = h / 2
        val gold = 0xFFFFC94A.toInt()
        // Rays.
        c.save()
        c.rotate(t * 12f, cx, cy)
        fill.color = if (light) withAlpha(0xFFF59E0B.toInt(), 0.14f) else withAlpha(gold, 0.08f)
        val rayLen = max(w, h)
        for (k in 0 until 12) {
            val a = k * (PI.toFloat() / 6)
            path.reset()
            path.moveTo(cx, cy)
            path.lineTo(cx + cos(a - 0.11f) * rayLen, cy + sin(a - 0.11f) * rayLen)
            path.lineTo(cx + cos(a + 0.11f) * rayLen, cy + sin(a + 0.11f) * rayLen)
            path.close()
            c.drawPath(path, fill)
        }
        c.restore()
        fill.color = 0xFF000000.toInt()
        fill.shader = RadialGradient(cx, cy, h * 0.5f, withAlpha(gold, 0.35f), 0, Shader.TileMode.CLAMP)
        c.drawCircle(cx, cy, h * 0.5f, fill)
        fill.shader = null
        // Star.
        val pulse = 1f + 0.04f * sin(t * 2.4f)
        val r = h * 0.3f * pulse
        star(path, cx, cy, r, r * 0.46f, 5, 0f)
        fill.color = 0xFF000000.toInt()
        fill.shader = LinearGradient(cx, cy - r, cx, cy + r, 0xFFFFE08A.toInt(), 0xFFF59E0B.toInt(), Shader.TileMode.CLAMP)
        c.drawPath(path, fill)
        fill.shader = null
        stroke.color = 0xFFFFF3C4.toInt()
        stroke.strokeWidth = 2f * d
        c.drawPath(path, stroke)
        // Shine.
        c.save()
        c.clipPath(path)
        val sweep = ((t * 0.45f) % 1.6f) - 0.3f
        val bx = cx - r * 1.4f + sweep * r * 2.8f
        fill.color = 0xFF000000.toInt()
        fill.shader = LinearGradient(bx - r * 0.3f, 0f, bx + r * 0.3f, 0f, intArrayOf(0, 0xB3FFFFFF.toInt(), 0), null, Shader.TileMode.CLAMP)
        c.save()
        c.skew(-0.35f, 0f)
        c.drawRect(bx - r * 0.3f + cy * 0.35f, cy - r, bx + r * 0.3f + cy * 0.35f, cy + r, fill)
        c.restore()
        fill.shader = null
        c.restore()
        // Orbiting sparkles.
        for (k in 0 until 7) {
            val a = t * 0.7f + k * (2 * PI.toFloat() / 7)
            val ox = cx + cos(a) * w * 0.36f
            val oy = cy + sin(a) * h * 0.36f
            val tw = 0.5f + 0.5f * sin(t * 3f + k * 1.3f)
            sparkle(c, ox, oy, (2.5f + 3.5f * tw) * d, withAlpha(if (k % 2 == 0) gold else 0xFFFFFFFF.toInt(), 0.5f + 0.5f * tw))
        }
    }

    private fun ease(x: Float) = x * x * (3f - 2f * x)

    private fun withAlpha(color: Int, alpha: Float): Int =
        (((color ushr 24) * alpha.coerceIn(0f, 1f)).toInt() shl 24) or (color and 0xFFFFFF)

    private fun mix(a: Int, b: Int, f: Float): Int {
        fun ch(s: Int) = (((a shr s) and 0xFF) * (1f - f) + ((b shr s) and 0xFF) * f).toInt() shl s
        return (0xFF shl 24) or ch(16) or ch(8) or ch(0)
    }
}
