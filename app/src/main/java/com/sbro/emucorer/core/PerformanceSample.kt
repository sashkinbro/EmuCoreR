// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.core

import java.util.Locale

/**
 * One second of play in numbers, taken down by the emulation thread. The text is made by whoever shows it.
 * [fps] is how many new pictures the game made, [vps] how many the console sent to the TV. Many games make a new one only
 * for every second or third of those, so the speed comes from [vps].
 */
internal class PerformanceSample(
    val fps: Double,
    val vps: Double,
    val targetFps: Double,
    val details: Details? = null
) {
    class Details(
        val rendererName: String,
        val softwareRenderer: Boolean,
        val frameMs: Double,
        /** Width in the upper half, height in the lower one. */
        val frameSize: Int,
        val coreLoadPercent: Double,
        /** Null when the renderer has no thread of its own. */
        val videoLoadPercent: Double?,
        val audioRate: Long?,
        val audioQueue: Long?
    )

    /** Both rates, speed and the lines of the overlay. */
    fun text(gpuLoadPercent: Float?): String {
        val speed = vps / targetFps * 100.0
        return buildString {
            append(format("%.3f\n%.3f\n%.3f\n", fps, vps, speed))
            append(format("FPS:%.1f | VPS:%.1f | Speed:%.1f%% | Target:%.2f", fps, vps, speed, targetFps))
            if (details == null) return@buildString
            // The renderer line must end with " HW" or " SW" so the overlay recognises it as the active backend
            // and keeps it on its own bottom line instead of duplicating it inline.
            append('\n').append(details.rendererName).append(if (details.softwareRenderer) " SW" else " HW")
            append('\n').append("CPU:Host")
            append('\n').append(format("Core:%.1f%%", details.coreLoadPercent))
            if (details.videoLoadPercent != null) append(format(" | Video:%.1f%%", details.videoLoadPercent))
            append('\n').append("GPU:Host")
            if (gpuLoadPercent != null) append(format(" | %.1f%%", gpuLoadPercent))
            append('\n').append("Res:").append(details.frameSize ushr 16).append('x').append(details.frameSize and 0xFFFF)
            append('\n').append(format("Frame:%.1f ms", details.frameMs))
            if (details.audioRate != null && details.audioQueue != null) {
                append('\n').append(format("Audio:%d Hz | queue %d", details.audioRate, details.audioQueue))
            }
        }
    }

    private fun format(pattern: String, vararg values: Any): String = String.format(Locale.US, pattern, *values)
}

/**
 * How much of one CPU core a thread took between two readings of its CPU time, in percent. A thread that limits the
 * speed shows 100 here, however many cores the device has. Null when there is no thread, or another one since.
 */
internal fun threadLoadPercent(startCpuNanos: Long, endCpuNanos: Long, elapsedNanos: Long): Double? {
    if (startCpuNanos <= 0L || endCpuNanos < startCpuNanos || elapsedNanos <= 0L) return null
    return ((endCpuNanos - startCpuNanos) * 100.0 / elapsedNanos).coerceAtMost(100.0)
}
