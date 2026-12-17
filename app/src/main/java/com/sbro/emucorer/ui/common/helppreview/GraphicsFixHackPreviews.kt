package com.sbro.emucorer.ui.common.helppreview

import android.graphics.Bitmap
import android.graphics.Canvas

// Hardware renderer fixes: what each glitch looks like before the fix and the clean picture after it.

/** A badge plate in this side's corner; returns its centre x (centre y is [badgeY]). */
private fun badge(c: Canvas, w: Float, d: Float, after: Boolean, hw: Float, hh: Float): Float {
    val cx = GfxKit.badgeX(after, w, hw, d)
    GfxIcons.plate(c, cx, GfxKit.badgeTop(d) + hh, hw, hh, d)
    return cx
}

private fun badgeY(d: Float, hh: Float) = GfxKit.badgeTop(d) + hh

private val NEON = intArrayOf(0xFF3FE0C8.toInt(), 0xFFFFB347.toInt(), 0xFF4EA8FF.toInt(), 0xFFFF6B5B.toInt(), 0xFF62D98A.toInt())
private var signBitmap: Bitmap? = null

/** A small billboard picture: a checkered flag on blue with a gold ring. */
private fun sign(): Bitmap {
    signBitmap?.let { return it }
    val sw = 48
    val sh = 24
    val px = IntArray(sw * sh)
    for (y in 0 until sh) for (x in 0 until sw) {
        val dx = x - 34
        val dy = y - 12
        val d2 = dx * dx + dy * dy
        px[y * sw + x] = when {
            x in 6..25 && y in 5..18 -> if (((x - 6) / 4 + (y - 5) / 4) % 2 == 0) 0xFFF4EFE3.toInt() else 0xFF15181D.toInt()
            d2 in 30..56 -> 0xFFF2C230.toInt()
            d2 < 30 -> 0xFFE0573E.toInt()
            else -> if (y < 3 || y > sh - 4) 0xFF0F2A4A.toInt() else 0xFF1F4FD1.toInt()
        }
    }
    return Bitmap.createBitmap(px, sw, sh, Bitmap.Config.ARGB_8888).also { signBitmap = it }
}

