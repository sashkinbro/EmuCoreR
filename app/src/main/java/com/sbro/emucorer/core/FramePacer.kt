// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later
package com.sbro.emucorer.core

/** The queue of samples waiting to be played, as [FramePacer] sees it. */
internal interface PacedAudio {
    /** Waiting frames, negative if unknown. */
    fun bufferedFrames(): Int
    /** Level the queue should stay under, 0 if there is no audio to follow. */
    val highWaterFrames: Int
    val sampleRate: Int
}

/**
 * Decides when the next frame starts. Frames follow the clock of the audio output, because the ear notices a missing
 * sample sooner than the eye a frame that is a fraction of a percent longer.
 */
internal class FramePacer(private val audio: PacedAudio) {
    private var nextStartNanos = 0L
    private var refilling = false

    /** To call while frames are not paced, so that they are not caught up with afterwards. */
    fun reset() {
        nextStartNanos = 0L
    }

    /**
     * Returns the [System.nanoTime] at which the next frame starts, which may have passed already. Without [followAudio]
     * only the period counts: a game that is slowed down or sped up makes too few or too many samples.
     */
    fun scheduleFrame(nowNanos: Long, periodNanos: Long, followAudio: Boolean = true): Long {
        var start = if (nextStartNanos == 0L) nowNanos else nextStartNanos
        var period = periodNanos

        val highWater = audio.highWaterFrames
        // Asked for in any case, because this is also how a lost output is noticed.
        val level = audio.bufferedFrames()
        val queued = if (followAudio && highWater > 0) level else -1
        if (queued >= 0) {
            val excess = queued - highWater
            if (excess > 0 && excess < audio.sampleRate / 5) {
                // Let the queue play down to its level, but not at the cost of a visible stop. An even longer queue
                // means that nobody plays it, and waiting would not help.
                val drainNanos = excess * NANOS_PER_SECOND / audio.sampleRate
                start = maxOf(start, nowNanos + minOf(drainNanos, periodNanos * MAX_DRAIN_PERIODS))
            }
            val target = highWater * TARGET_FRACTION
            if (queued < highWater / 4) refilling = true
            if (queued > target * 0.9) refilling = false
            period = if (refilling) {
                // Nearly empty: refill, at twice the speed at most. It takes a few frames, and half a minute without.
                periodNanos / 2
            } else {
                // Too little to hear, but enough to follow a clock that runs slightly faster or slower.
                val error = (queued - target) / highWater
                (periodNanos * (1.0 + (error * MAX_TRIM).coerceIn(-MAX_TRIM, MAX_TRIM))).toLong()
            }
        }

        nextStartNanos = start + period
        // After a long stop go on from here.
        val reached = maxOf(nowNanos, start)
        if (nextStartNanos < reached - period * 4) nextStartNanos = reached + period
        return start
    }

    private companion object {
        const val NANOS_PER_SECOND = 1_000_000_000L
        const val MAX_DRAIN_PERIODS = 2
        /** Part of [PacedAudio.highWaterFrames] the queue is steered to. audio_output.cpp has the same number. */
        const val TARGET_FRACTION = 0.75
        const val MAX_TRIM = 0.005
    }
}
