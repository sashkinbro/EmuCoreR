// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.common.helppreview

import android.graphics.Canvas
import com.sbro.emucorer.R
import kotlin.math.abs
import kotlin.math.cos
import kotlin.math.floor
import kotlin.math.min
import kotlin.math.sign
import kotlin.math.sin

// Controller previews for the PlayStation core: the DualShock's analog mode, its stick scaling and rumble,
// the light gun and the twist controller, and the Multi Tap.

private val PLAIN_PAD = SceneOptions()
private val SHOULDERS = FloatArray(4)

/** Where the moving orb of a top-down "game" sits, as offsets in -1..1 driven by a stick or the D-pad. */
private fun orb(c: Canvas, cx: Float, cy: Float, half: Float, kx: Float, ky: Float, color: Int) {
    Ck.card(c, cx - half, cy - half, cx + half, cy + half, half * 0.14f)
    Ck.stroke.color = 0x1AFFFFFF
    Ck.stroke.strokeWidth = Ck.d
    c.drawLine(cx - half * 0.9f, cy, cx + half * 0.9f, cy, Ck.stroke)
    c.drawLine(cx, cy - half * 0.9f, cx, cy + half * 0.9f, Ck.stroke)
    val x = cx + kx * half * 0.72f
    val y = cy + ky * half * 0.72f
    Ck.glow(c, x, y, half * 0.12f, color, 1f)
    Ck.fill.color = color
    c.drawCircle(x, y, half * 0.1f, Ck.fill)
}

/**
 * Analog mode combo: holding the combination (lit on the pad) toggles analog mode and its red LED. The two
 * sides show two of the choices.
 */
internal val analogComboPreview = CustomPreview(
    layout = PreviewLayout.SideBySide,
    drawer = { c, w, h, t, after, _, d ->
        Ck.begin(c, w, h, d, panel = true)
        val s = min(w * 0.42f, h * 0.62f)
        val lt = t % 3f
        val hold = Ck.window(lt, 0.4f, 1.6f, 0.15f)
        val led = if (lt > 1.4f) 1f else 0f
        SHOULDERS.fill(0f)
        // L1 and R1 in both; L3 + R3 (sticks pressed) or Start.
        SHOULDERS[1] = hold
        SHOULDERS[2] = hold
        val sticksDown = !after
        Ps1Kit.pad(
            c, w / 2f, h * 0.52f, s, d, analog = led,
            shoulders = SHOULDERS, startPress = if (after) hold else 0f
        )
        if (sticksDown && hold > 0.01f) {
            Ck.glow(c, w / 2f - s * 0.27f, h * 0.52f + s * 0.14f, s * 0.13f, Ck.TEAL, hold)
            Ck.glow(c, w / 2f + s * 0.27f, h * 0.52f + s * 0.14f, s * 0.13f, Ck.TEAL, hold)
        }
    },
    labels = R.string.ecr_core_choice_l1_r1_l3_r3 to R.string.ecr_core_choice_l1_r1_start
)

/** Light gun crosshair: off, the player shoots blind; on, a crosshair follows the aim. */
internal val crosshairPreview = CustomPreview(
    drawer = { c, w, h, t, after, scene, d ->
        scene.draw(c, w, h, t, PLAIN_PAD)
        Ck.d = d
        val cx = EmuKit.sideX(w, after)
        val x = cx + sin(t * 0.9f) * w * 0.12f
        val y = h * 0.5f + sin(t * 1.3f) * h * 0.16f
        if (after) Ck.reticle(c, x, y, 14f * d, Ck.GOLD)
        // Muzzle flashes where the shots land.
        val shot = (t % 1.1f) < 0.12f
        if (shot) {
            Ck.glow(c, x, y, 6f * d, Ck.WHITE, 1f)
            Ck.fill.color = Ck.WHITE
            c.drawCircle(x, y, 3f * d, Ck.fill)
        }
    },
    usesScene = true,
    labels = HELP_OFF_ON
)

/**
 * Force analog mode: off, a game that never turns analog mode on itself ignores the sticks (the LED is dark
 * and the orb stays put); on, analog mode is on from the start and the stick moves it.
 */
internal val forceAnalogPreview = CustomPreview(
    layout = PreviewLayout.SideBySide,
    drawer = { c, w, h, t, after, _, d ->
        Ck.begin(c, w, h, d, panel = true)
        val s = min(w * 0.3f, h * 0.5f)
        val kx = cos(t * 1.4f) * 0.9f
        val ky = sin(t * 1.4f) * 0.9f
        Ps1Kit.pad(c, w * 0.3f, h * 0.55f, s, d, analog = if (after) 1f else 0f, lx = kx, ly = ky)
        val half = min(w * 0.17f, h * 0.3f)
        orb(c, w * 0.78f, h * 0.5f, half, if (after) kx else 0f, if (after) ky else 0f, if (after) Ck.GREEN else Ck.MUTED)
        if (!after) Ck.ban(c, w * 0.78f + half * 0.7f, h * 0.5f - half * 0.7f, half * 0.24f)
    },
    labels = HELP_OFF_ON
)

/**
 * Analog sticks as D-pad in digital mode: with the LED off, tilting the stick does nothing; on, the tilt is
 * turned into the matching D-pad direction, which lights up and moves the orb.
 */
internal val analogDpadPreview = CustomPreview(
    layout = PreviewLayout.SideBySide,
    drawer = { c, w, h, t, after, _, d ->
        Ck.begin(c, w, h, d, panel = true)
        val s = min(w * 0.3f, h * 0.5f)
        val phase = floor(t / 0.9f).toInt() % 4
        val kx = when (phase) { 1 -> 0.95f; 3 -> -0.95f; else -> 0f }
        val ky = when (phase) { 0 -> -0.95f; 2 -> 0.95f; else -> 0f }
        Ps1Kit.pad(c, w * 0.3f, h * 0.55f, s, d, analog = 0f, lx = kx, ly = ky, dpadDir = if (after) phase else -1, dpadPress = if (after) 1f else 0f)
        val half = min(w * 0.17f, h * 0.3f)
        orb(c, w * 0.78f, h * 0.5f, half, if (after) kx else 0f, if (after) ky else 0f, if (after) Ck.GREEN else Ck.MUTED)
        if (!after) Ck.ban(c, w * 0.78f + half * 0.7f, h * 0.5f - half * 0.7f, half * 0.24f)
    },
    labels = HELP_OFF_ON
)

/** A response graph whose curve is [curve], with the stick tilt sweeping across it. */
private fun responseGraph(c: Canvas, w: Float, h: Float, t: Float, d: Float, curve: Curve, color: Int) {
    Ck.begin(c, w, h, d, panel = true)
    val x = 0.5f + 0.48f * sin(t * 0.9f)
    val side = min(w * 0.7f, h * 0.78f)
    Ck.graph(c, (w - side) / 2f, (h - side) / 2f + h * 0.04f, (w + side) / 2f, (h + side) / 2f + h * 0.04f, curve, x.coerceIn(0f, 1f), color)
}

private val CURVE_LINEAR = Curve { it }
private val CURVE_AXIS_133 = Curve { min(1f, it * 1.33f) }
private val CURVE_QUADRATIC = Curve { it * it }

/** Axis scale: 1.33 reaches full output before the stick hits its edge, which square-gate pads need. */
internal val axisScalePreview = CustomPreview(
    layout = PreviewLayout.SideBySide,
    drawer = { c, w, h, t, after, _, d ->
        responseGraph(c, w, h, t, d, if (after) CURVE_AXIS_133 else CURVE_LINEAR, if (after) Ck.TEAL else Ck.AMBER)
    },
    labelText = previewTexts("1.00", "1.33")
)

/** Twist response: linear passes the twist on as it is; quadratic gives finer control over small moves. */
internal val twistResponsePreview = CustomPreview(
    layout = PreviewLayout.SideBySide,
    drawer = { c, w, h, t, after, _, d ->
        responseGraph(c, w, h, t, d, if (after) CURVE_QUADRATIC else CURVE_LINEAR, if (after) Ck.TEAL else Ck.AMBER)
    },
    labels = R.string.ecr_core_choice_linear to R.string.ecr_core_choice_quadratic
)

/**
 * Vibration bias: the game asks for a weak rumble. With no bias the motor barely moves; a bias lifts small
 * vibrations so they can be felt. A bar shows the strength sent to the motor.
 */
internal val vibrationBiasPreview = CustomPreview(
    layout = PreviewLayout.SideBySide,
    drawer = { c, w, h, t, after, _, d ->
        Ck.begin(c, w, h, d, panel = true)
        val s = min(w * 0.36f, h * 0.55f)
        val pulse = 0.5f + 0.5f * sin(t * 2.2f)
        val amt = (if (after) 0.55f else 0.12f) * (0.6f + 0.4f * pulse)
        val shake = sin(t * 60f) * amt * 2.2f * d
        Ps1Kit.pad(c, w / 2f + shake, h * 0.47f, s, d, analog = 1f)
        Ck.buzz(c, w / 2f, h * 0.47f, s * 0.9f, s * 0.35f, amt * 1.6f, t)
        Ps1Kit.bar(c, w * 0.2f, h * 0.84f, w * 0.8f, h * 0.84f + 5f * d, amt, if (after) Ck.TEAL else Ck.AMBER)
    },
    labelText = previewTexts("0", "8")
)

/**
 * Light gun X / Y scale: shots land away from where the gun points the further it aims from the centre;
 * scaling the axis lines them up again. [vertical] picks the Y axis.
 */
internal fun gunScalePreview(vertical: Boolean) = CustomPreview(
    drawer = { c, w, h, t, after, scene, d ->
        scene.draw(c, w, h, t, PLAIN_PAD)
        Ck.d = d
        val cx = EmuKit.sideX(w, after)
        val ax = if (vertical) cx else cx + sin(t * 0.8f) * w * 0.17f
        val ay = if (vertical) h * 0.52f + sin(t * 0.8f) * h * 0.3f else h * 0.52f
        // Where the shot lands: pulled toward the centre unless the scale corrects it.
        val k = if (after) 1f else 0.7f
        val hx = if (vertical) ax else cx + (ax - cx) * k
        val hy = if (vertical) h * 0.52f + (ay - h * 0.52f) * k else ay
        Ck.reticle(c, ax, ay, 12f * d, Ck.GOLD)
        if (!after) {
            // How far the shot misses.
            Ck.stroke.pathEffect = Ck.dashed()
            Ck.stroke.color = Ck.alpha(Ck.RED, 0.8f)
            Ck.stroke.strokeWidth = 1.4f * d
            c.drawLine(ax, ay, hx, hy, Ck.stroke)
            Ck.stroke.pathEffect = null
        }
        Ck.glow(c, hx, hy, 5f * d, if (after) Ck.GREEN else Ck.RED, 1f)
        Ck.fill.color = if (after) Ck.GREEN else Ck.RED
        c.drawCircle(hx, hy, 3.2f * d, Ck.fill)
    },
    usesScene = true,
    labelText = previewTexts("1.00", "1.20")
)

/**
 * Steering dead zone: a twist controller never rests exactly in the middle. With no dead zone the jitter
 * steers the car; a dead zone (the shaded band) keeps it straight until the player really turns.
 */
internal val steeringDeadzonePreview = CustomPreview(
    layout = PreviewLayout.SideBySide,
    drawer = { c, w, h, t, after, _, d ->
        Ck.begin(c, w, h, d, panel = true)
        val l = w * 0.12f
        val r = w * 0.88f
        val mid = (l + r) / 2f
        val y = h * 0.3f
        val half = (r - l) / 2f
        val dz = if (after) 0.1f else 0f
        // Input: mostly small jitter around the middle, with a real turn now and then.
        val turn = Ck.window(t % 4f, 2.4f, 3.6f, 0.3f)
        val input = 0.07f * sin(t * 9f) + 0.035f * sin(t * 23f) + 0.75f * turn
        Ck.card(c, l, y - h * 0.1f, r, y + h * 0.1f, h * 0.05f)
        Ck.stroke.color = 0x33FFFFFF
        Ck.stroke.strokeWidth = Ck.d
        c.drawLine(mid, y - h * 0.08f, mid, y + h * 0.08f, Ck.stroke)
        if (dz > 0f) {
            Ck.fill.color = Ck.alpha(Ck.TEAL, 0.28f)
            c.drawRect(mid - dz * half * 1.5f, y - h * 0.085f, mid + dz * half * 1.5f, y + h * 0.085f, Ck.fill)
        }
        Ck.glow(c, mid + input * half, y, 5f * d, Ck.INK, 0.6f)
        Ck.fill.color = Ck.INK
        c.drawCircle(mid + input * half, y, 5.5f * d, Ck.fill)
        // Output: the car's heading.
        val band = dz * 1.5f
        val out = if (abs(input) < band) 0f else (input - sign(input) * band) / (1f - band)
        val cx = mid
        val cy = h * 0.7f
        val cs = h * 0.012f
        c.save()
        c.rotate(out * 60f, cx, cy)
        Ck.fill.color = if (abs(out) > 0.02f && turn < 0.2f) Ck.AMBER else Ck.TEAL
        EmuKit.rect.set(cx - 10f * cs, cy - 17f * cs, cx + 10f * cs, cy + 17f * cs)
        c.drawRoundRect(EmuKit.rect, 5f * cs, 5f * cs, Ck.fill)
        Ck.fill.color = 0xCC0B121B.toInt()
        EmuKit.rect.set(cx - 7f * cs, cy - 11f * cs, cx + 7f * cs, cy - 3f * cs)
        c.drawRoundRect(EmuKit.rect, 2f * cs, 2f * cs, Ck.fill)
        for (sx in 0..1) for (sy in 0..1) {
            EmuKit.rect.set(cx + (if (sx == 0) -13f else 10f) * cs, cy + (if (sy == 0) -13f else 6f) * cs, cx + (if (sx == 0) -10f else 13f) * cs, cy + (if (sy == 0) -6f else 13f) * cs)
            c.drawRoundRect(EmuKit.rect, cs, cs, Ck.fill)
        }
        c.restore()
    },
    labelText = previewTexts("0.00", "0.10")
)

/**
 * Multi Tap: off, only the two controller ports are used; on, an adapter in port 1 takes four controllers,
 * each lighting up with its player number.
 */
internal val multitapPreview = CustomPreview(
    layout = PreviewLayout.SideBySide,
    drawer = { c, w, h, t, after, _, d ->
        Ck.begin(c, w, h, d, panel = true)
        val u = h / 100f
        val consoleX = w * 0.2f
        val consoleY = h * 0.52f
        Ps1Kit.console(c, consoleX, consoleY, min(w * 0.15f, u * 26f))
        val n = if (after) 4 else 2
        val s = if (after) min(w * 0.085f, u * 16f) else min(w * 0.11f, u * 21f)
        val hubX = w * 0.44f
        Ck.stroke.strokeWidth = 1.6f * d
        if (after) {
            // The adapter on port 1 fans out to four controllers.
            Ck.stroke.color = Ck.alpha(Ck.INK, 0.35f)
            c.drawLine(consoleX, consoleY, hubX, consoleY, Ck.stroke)
            Ck.card(c, hubX - u * 7f, consoleY - u * 9f, hubX + u * 7f, consoleY + u * 9f, u, 1f, Ck.TEAL)
            Ck.label(c, "×4", hubX, consoleY, u * 6f, Ck.TEAL)
        }
        for (i in 0 until n) {
            val col = if (after) i % 2 else 0
            val row = if (after) i / 2 else i
            val x = if (after) w * (0.66f + 0.2f * col) else w * 0.72f
            val y = h * (0.3f + 0.42f * row)
            Ck.stroke.color = Ck.alpha(Ck.INK, 0.25f)
            c.drawLine(if (after) hubX + u * 7f else consoleX, consoleY, x - s * 0.6f, y, Ck.stroke)
            Ps1Kit.pad(c, x, y, s, d, analog = 0f)
            val lit = Ck.window((t * 0.8f + i * 0.25f) % 1f, 0f, 0.5f, 0.1f)
            Ck.badge(c, x, y - s * 0.62f, s * 0.17f, i + 1, Ck.TEAL, 0.6f + 0.4f * lit)
        }
    },
    labels = R.string.settings_multitap_off to R.string.settings_multitap_port1
)
