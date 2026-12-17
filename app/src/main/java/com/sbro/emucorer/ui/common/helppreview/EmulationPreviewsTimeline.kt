package com.sbro.emucorer.ui.common.helppreview

import android.graphics.Canvas
import com.sbro.emucorer.ui.common.helppreview.EmuKit.AMBER
import com.sbro.emucorer.ui.common.helppreview.EmuKit.BLUE
import com.sbro.emucorer.ui.common.helppreview.EmuKit.CORAL
import com.sbro.emucorer.ui.common.helppreview.EmuKit.GREEN
import com.sbro.emucorer.ui.common.helppreview.EmuKit.INK
import com.sbro.emucorer.ui.common.helppreview.EmuKit.TEAL
import com.sbro.emucorer.ui.common.helppreview.EmuKit.alpha
import com.sbro.emucorer.ui.common.helppreview.EmuKit.fill
import com.sbro.emucorer.ui.common.helppreview.EmuKit.rect
import com.sbro.emucorer.ui.common.helppreview.EmuKit.sideX
import com.sbro.emucorer.ui.common.helppreview.EmuKit.stroke
import kotlin.math.floor
import kotlin.math.max
import kotlin.math.min

/**
 * A scrolling profiler strip: lanes (threads or CPU cores) with blocks of work per frame, drawn up to a live
 * playhead on the right. Time runs in units of one display refresh ([vs] pixels); each frame has a dashed
 * deadline one refresh after it starts, and any work past it turns coral.
 */
private object Strip {
    var u = 0f
    var l = 0f
    var r = 0f
    var head = 0f
    var top = 0f
    var laneH = 0f
    var gap = 0f
    var vs = 0f
    var scroll = 0f
    var lanes = 1

    fun setup(w: Float, h: Float, t: Float, lanes: Int, topFrac: Float = 0.28f) {
        u = h / 100f
        this.lanes = lanes
        l = w * 0.13f
        r = w * 0.97f
        head = w * 0.9f
        laneH = if (lanes == 1) h * 0.24f else h * 0.16f
        gap = h * 0.07f
        top = h * topFrac
        vs = w * 0.27f
        scroll = t * vs * 0.5f
    }

    fun laneTop(i: Int) = top + i * (laneH + gap)
    val bottom: Float get() = laneTop(lanes - 1) + laneH
}

private val D_ONE = floatArrayOf(1f)

/** Backdrop, lane tracks and a chip per lane; [lit] dims lanes that have nothing to run. */
private fun stripBase(c: Canvas, w: Float, h: Float, tags: Array<String>, colors: IntArray, lit: FloatArray? = null) {
    EmuKit.backdrop(c, w, h)
    val u = Strip.u
    for (i in 0 until Strip.lanes) {
        val top = Strip.laneTop(i)
        rect.set(Strip.l - u, top, Strip.r, top + Strip.laneH)
        fill.color = 0x12FFFFFF
        c.drawRoundRect(rect, u * 2f, u * 2f, fill)
        val s = min(Strip.laneH * 0.62f, u * 12f)
        EmuKit.chip(c, Strip.l * 0.5f, top + Strip.laneH / 2f, s, colors[i], tags[i], u, lit?.get(i) ?: 1f)
    }
}

/** Calls [body] for every frame visible between the left edge and the playhead, oldest first. */
private inline fun frames(durations: FloatArray, body: (index: Int, x: Float) -> Unit) {
    var cycle = 0f
    for (d in durations) cycle += d
    val cyclePx = cycle * Strip.vs
    val k0 = floor((Strip.scroll - (Strip.head - Strip.l)) / cyclePx).toInt() - 1
    var x = Strip.head - Strip.scroll + k0 * cyclePx
    var i = 0
    while (x < Strip.head) {
        body(i, x)
        x += durations[i] * Strip.vs
        i = (i + 1) % durations.size
    }
}

private fun beginContent(c: Canvas) {
    c.save()
    c.clipRect(Strip.l, Strip.top - Strip.u * 4f, Strip.head, Strip.bottom + Strip.u * 30f)
}

/** Ends the clipped content and draws the glowing playhead. */
private fun endContent(c: Canvas) {
    c.restore()
    val u = Strip.u
    stroke.color = alpha(INK, 0.18f)
    stroke.strokeWidth = u * 2.2f
    c.drawLine(Strip.head, Strip.top - u * 3f, Strip.head, Strip.bottom + u * 3f, stroke)
    stroke.color = alpha(INK, 0.85f)
    stroke.strokeWidth = u * 0.6f
    c.drawLine(Strip.head, Strip.top - u * 3f, Strip.head, Strip.bottom + u * 3f, stroke)
    EmuKit.glow(c, Strip.head, Strip.top - u * 3f, u * 1.2f, INK)
}

/** A frame's start line across all lanes and its deadline one refresh later. */
private fun frameMarks(c: Canvas, x: Float) {
    val u = Strip.u
    stroke.color = alpha(INK, 0.3f)
    stroke.strokeWidth = u * 0.45f
    c.drawLine(x, Strip.top - u * 2f, x, Strip.bottom + u * 2f, stroke)
    stroke.color = alpha(INK, 0.16f)
    var y = Strip.top - u * 2f
    val d = x + Strip.vs
    while (y < Strip.bottom + u * 2f) {
        c.drawLine(d, y, d, min(y + u * 1.6f, Strip.bottom + u * 2f), stroke)
        y += u * 3.2f
    }
}

/** A block of work in [lane] from [from] to [to] (in refreshes after [x]); work after the deadline turns coral. */
private fun work(c: Canvas, lane: Int, x: Float, from: Float, to: Float, color: Int, tag: String? = null) {
    val u = Strip.u
    val l = x + from * Strip.vs + u * 0.35f
    val r = x + to * Strip.vs - u * 0.35f
    val top = Strip.laneTop(lane) + Strip.laneH * 0.16f
    val b = Strip.laneTop(lane) + Strip.laneH * 0.84f
    EmuKit.block(c, l, top, r, b, color, u)
    val deadline = x + Strip.vs
    if (r > deadline) {
        c.save()
        c.clipRect(max(deadline, l), top - u * 2f, r + u * 2f, b + u * 2f)
        EmuKit.block(c, l, top, r, b, CORAL, u)
        c.restore()
    }
    if (tag != null && r - l > Strip.laneH * 0.9f) {
        EmuKit.label(c, tag, (l + r) / 2f, (top + b) / 2f, Strip.laneH * 0.3f, 0xE60B121B.toInt())
    }
}

/** A lane with nothing to do: a faint dashed line. */
private fun idle(c: Canvas, lane: Int, x: Float, from: Float, to: Float) {
    val u = Strip.u
    val y = Strip.laneTop(lane) + Strip.laneH / 2f
    stroke.color = 0x22FFFFFF
    stroke.strokeWidth = u * 0.5f
    var px = x + from * Strip.vs
    val end = x + to * Strip.vs
    while (px < end) {
        c.drawLine(px, y, min(px + u * 1.5f, end), y, stroke)
        px += u * 3.5f
    }
}

private fun fps(c: Canvas, w: Float, h: Float, after: Boolean, value: Int) {
    EmuKit.readout(c, sideX(w, after), h * 0.86f, EmuKit.num(value), "FPS", if (value >= 60) GREEN else AMBER, Strip.u, 9f)
}

private val LIT_SECOND_IDLE = floatArrayOf(1f, 0.25f)
// ---------------------------------------------------------------------------------------------------
// PlayStation (EmuCoreR) timelines.
// ---------------------------------------------------------------------------------------------------

private val TAGS_CPU_GPU = arrayOf("CPU", "GPU")
private val COLORS_CPU_GPU = intArrayOf(TEAL, BLUE)
private val TAGS_CPU_CD = arrayOf("CPU", "CD")
private val COLORS_CPU_CD = intArrayOf(TEAL, AMBER)
private val TAGS_CPU_SPU = arrayOf("CPU", "SPU")
private val COLORS_CPU_SPU = intArrayOf(TEAL, GREEN)
private val D_122 = floatArrayOf(1.22f)
private val D_READ = floatArrayOf(0.92f, 0.92f, 1.55f, 0.92f)
private val D_AUDIO = floatArrayOf(1.12f)

/** Threaded software rendering: off, the CPU draws the picture after running the game; on, a second thread draws it. */
internal val ps1GpuThreadPreview = CustomPreview(drawer = { c, w, h, t, after, _, _ ->
    Strip.setup(w, h, t, 2)
    stripBase(c, w, h, TAGS_CPU_GPU, COLORS_CPU_GPU, if (after) null else LIT_SECOND_IDLE)
    beginContent(c)
    frames(if (after) D_ONE else D_122) { _, x ->
        frameMarks(c, x)
        work(c, 0, x, 0f, 0.6f, TEAL, "CPU")
        if (after) {
            work(c, 1, x, 0.08f, 0.7f, BLUE, "GPU")
        } else {
            work(c, 0, x, 0.6f, 1.22f, BLUE, "GPU")
            idle(c, 1, x, 0f, 1.22f)
        }
    }
    endContent(c)
    fps(c, w, h, after, if (after) 60 else 49)
})

/** CD-ROM read thread: off, every disc read stalls the game for a moment; on, a second thread reads ahead. */
internal val ps1ReadThreadPreview = CustomPreview(drawer = { c, w, h, t, after, _, _ ->
    Strip.setup(w, h, t, 2)
    stripBase(c, w, h, TAGS_CPU_CD, COLORS_CPU_CD, if (after) null else LIT_SECOND_IDLE)
    beginContent(c)
    frames(if (after) D_ONE else D_READ) { i, x ->
        frameMarks(c, x)
        work(c, 0, x, 0f, 0.62f, TEAL)
        if (after) {
            // Small reads on their own thread, always ahead of what the game asks for.
            work(c, 1, x, 0.05f, 0.25f, AMBER)
            work(c, 1, x, 0.5f, 0.68f, AMBER)
        } else {
            work(c, 0, x, 0.62f, 0.82f, AMBER)
            // Every few frames the storage answers slowly and the frame overruns.
            if (i == 2) work(c, 0, x, 0.82f, 1.48f, AMBER, "CD")
            idle(c, 1, x, 0f, D_READ[i])
        }
    }
    endContent(c)
    fps(c, w, h, after, if (after) 60 else 52)
})

/** Per-frame audio batching: off, the CPU hands every few samples to the sound unit; on, one batch per frame. */
internal val ps1AudioBatchPreview = CustomPreview(drawer = { c, w, h, t, after, _, _ ->
    Strip.setup(w, h, t, 2)
    stripBase(c, w, h, TAGS_CPU_SPU, COLORS_CPU_SPU)
    beginContent(c)
    frames(if (after) D_ONE else D_AUDIO) { _, x ->
        frameMarks(c, x)
        if (after) {
            work(c, 0, x, 0f, 0.7f, TEAL, "CPU")
            work(c, 0, x, 0.7f, 0.78f, GREEN)
            work(c, 1, x, 0.78f, 0.98f, GREEN)
        } else {
            // Many tiny hand-overs, each with its own overhead, push the frame past its deadline.
            for (k in 0 until 8) {
                work(c, 0, x, k * 0.14f, k * 0.14f + 0.105f, TEAL)
                work(c, 0, x, k * 0.14f + 0.105f, k * 0.14f + 0.14f, GREEN)
                work(c, 1, x, k * 0.14f + 0.105f, k * 0.14f + 0.135f, GREEN)
            }
        }
    }
    endContent(c)
    fps(c, w, h, after, if (after) 60 else 53)
})
