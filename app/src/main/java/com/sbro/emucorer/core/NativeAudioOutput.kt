// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later
package com.sbro.emucorer.core

import android.util.Log

/**
 * Owns the native AAudio stream. Sample data never crosses JNI: the output callback pulls from the native queue and
 * the frame loop only keeps its level under [highWaterFrames].
 *
 * A stream is lost when its device goes away, such as headphones that are unplugged. [bufferedFrames] notices that and
 * opens another one, and the game goes on without sound until it succeeds.
 */
internal class NativeAudioOutput : PacedAudio {
    private val bridge = NativeCoreBridge()
    // Another stream may have another rate.
    @Volatile override var highWaterFrames = 0
        private set
    @Volatile override var sampleRate = 0
        private set
    /** 0 while there is no stream. */
    private var handle = 0L
    private var playing = false
    private var released = false
    private var nextAttemptNanos = System.nanoTime()

    init {
        // The device may be changing right now. The game starts anyway, and the sound follows.
        if (!open()) Log.w(TAG, "AAudio output is not available yet")
    }

    private fun open(): Boolean {
        handle = bridge.createAudioOutput()
        if (handle == 0L) return false
        highWaterFrames = bridge.audioOutputPacingHighWaterFrames(handle)
        sampleRate = bridge.audioOutputStats(handle)?.get(2)?.toInt() ?: 0
        return true
    }

    private fun close() {
        if (handle != 0L) bridge.destroyAudioOutput(handle)
        handle = 0L
    }

    private fun reopen() {
        close()
        nextAttemptNanos = System.nanoTime() + RETRY_NANOS
        if (!open() || (playing && bridge.startAudioOutput(handle) != 0)) {
            close()
            Log.w(TAG, "AAudio output is not available, trying again later")
        }
    }

    @Synchronized fun play() {
        playing = true
        if (handle == 0L || bridge.startAudioOutput(handle) != 0) reopen()
    }

    @Synchronized fun pause() {
        playing = false
        if (handle != 0L && bridge.pauseAudioOutput(handle) != 0) reopen()
    }

    @Synchronized fun flush() {
        if (handle != 0L && bridge.flushAudioOutput(handle) != 0) reopen()
    }

    @Synchronized fun release() {
        released = true
        playing = false
        close()
    }

    @Synchronized fun stats(): LongArray? =
        if (handle == 0L) null else bridge.audioOutputStats(handle)

    @Synchronized override fun bufferedFrames(): Int {
        val frames = if (handle == 0L) -1 else bridge.audioOutputBufferedFrames(handle)
        if (frames < 0 && !released && System.nanoTime() - nextAttemptNanos >= 0L) reopen()
        return frames
    }

    private companion object {
        const val TAG = "NativeAudioOutput"
        const val RETRY_NANOS = 1_000_000_000L
    }
}
