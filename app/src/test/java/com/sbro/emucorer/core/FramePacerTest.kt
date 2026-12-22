// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
package com.sbro.emucorer.core

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class FramePacerTest {
    private class Queue(override val highWaterFrames: Int = 3200, override val sampleRate: Int = 48_000) : PacedAudio {
        var level = 0.0
        var underruns = 0
        /** Speed of the device clock. */
        var clock = 1.0
        var playing = true
        /** The device takes this many frames at a time. */
        var burst = 1
        private var due = 0.0

        override fun bufferedFrames() = level.toInt()

        fun advance(nanos: Long) {
            if (!playing) return
            due += nanos * sampleRate * clock / 1e9
            while (due >= burst) {
                due -= burst
                level -= burst
                if (level < 0) {
                    level = 0.0
                    underruns++
                }
            }
        }
    }

    private val period = 1_000_000_000L * 100 / 5983
    private var now = 5_000_000_000L

    /** Runs frames that take [work] each and returns the longest time between two starts. */
    private fun run(pacer: FramePacer, queue: Queue, frames: Int, period: Long = this.period,
                    work: (Int) -> Long = { 5_000_000L }): Long {
        var longest = 0L
        var lastStart = 0L
        repeat(frames) { frame ->
            val start = maxOf(now, pacer.scheduleFrame(now, period, period == this.period))
            queue.advance(start - now)
            if (lastStart != 0L) longest = maxOf(longest, start - lastStart)
            lastStart = start
            val duration = work(frame)
            queue.advance(duration)
            now = start + duration
            queue.level += this.period * queue.sampleRate / 1e9
        }
        return longest
    }

    @Test
    fun keepsTheQueueFilledWithAClockThatIsOff() {
        for (clock in doubleArrayOf(0.998, 1.0, 1.002)) {
            val queue = Queue().apply { this.clock = clock }
            val pacer = FramePacer(queue)
            run(pacer, queue, 300)
            queue.underruns = 0
            val from = now
            run(pacer, queue, 6000)
            assertEquals(0, queue.underruns)
            assertTrue("level ${queue.level}", queue.level > queue.highWaterFrames / 4 && queue.level < queue.highWaterFrames + 1600)
            assertEquals(6000 * period / clock, (now - from).toDouble(), 6000 * period * 0.001)
        }
    }

    @Test
    fun burstsOfTheDeviceDoNotShowInTheFrames() {
        // Fast path, usual path, and one that takes far more at a time; the levels are those of audio_output.cpp.
        for ((burst, highWater) in listOf(96 to 3200, 960 to 3200, 1920 to 5120, 2180 to 5813)) {
            val queue = Queue(highWaterFrames = highWater).apply { this.burst = burst }
            val pacer = FramePacer(queue)
            // Filled soon after the start, and after a gap.
            run(pacer, queue, 20)
            queue.underruns = 0
            // Every tenth frame takes as long as two.
            val longest = run(pacer, queue, 3000) { if (it % 10 == 0) 30_000_000L else 5_000_000L }
            assertEquals("burst $burst", 0, queue.underruns)
            assertTrue("burst $burst longest ${longest / 1e6} ms", longest <= 31_000_000L)
        }
    }

    @Test
    fun runsAtMostTwiceAsFastToRefill() {
        val queue = Queue()
        val pacer = FramePacer(queue)
        run(pacer, queue, 600)
        queue.level = 0.0
        val from = now
        run(pacer, queue, 4, work = { 1_000_000L })
        assertTrue(now - from >= 3 * period / 2)
    }

    @Test
    fun aFullQueueNeverStopsTheGame() {
        val queue = Queue()
        val pacer = FramePacer(queue)
        run(pacer, queue, 600)
        queue.level = queue.highWaterFrames + 1900.0
        assertTrue(run(pacer, queue, 60) <= period * 4)
        assertTrue(queue.level <= queue.highWaterFrames + 1000)
    }

    @Test
    fun aDeadOutputDoesNotSlowTheGame() {
        val queue = Queue().apply {
            playing = false
            level = 65_000.0
        }
        val from = now
        run(FramePacer(queue), queue, 600)
        assertEquals(600.0 * period, (now - from).toDouble(), 600 * period * 0.02)
    }

    @Test
    fun aManualRateIsKeptWhateverTheQueueHolds() {
        for (fps in intArrayOf(30, 120)) {
            val queue = Queue()
            val from = now
            run(FramePacer(queue), queue, 600, period = 1_000_000_000L / fps)
            assertEquals(600e9 / fps, (now - from).toDouble(), 600e9 / fps * 0.02)
        }
    }

    @Test
    fun doesNotCatchUpAfterALongStop() {
        val queue = Queue().apply { level = 2400.0 }
        val pacer = FramePacer(queue)
        run(pacer, queue, 100)
        now += 2_000_000_000L
        queue.level = 2400.0
        val from = now
        run(pacer, queue, 60)
        assertTrue(now - from > 55 * period)
    }

    @Test
    fun followsThePeriodWithoutAudio() {
        val pacer = FramePacer(Queue(highWaterFrames = 0))
        val first = pacer.scheduleFrame(now, period)
        assertEquals(now, first)
        assertEquals(first + period, pacer.scheduleFrame(now + 1, period))
        pacer.reset()
        assertEquals(now + 7, pacer.scheduleFrame(now + 7, period))
    }
}
