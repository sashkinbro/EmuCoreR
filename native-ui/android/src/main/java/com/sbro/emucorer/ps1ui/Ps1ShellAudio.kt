// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ps1ui

import android.content.Context
import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import android.media.SoundPool
import android.os.SystemClock
import android.util.Log
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.FileOutputStream
import java.util.concurrent.ConcurrentHashMap
import kotlin.concurrent.thread
import kotlin.math.PI
import kotlin.math.exp
import kotlin.math.roundToInt
import kotlin.math.sin
import kotlin.math.tanh

/**
 * Procedural 44.1 kHz PCM sound synthesizer and ambient pad generator for the
 * PS1 BIOS shell. Synthesizes all samples deterministically at initialization
 * without bundling any external or copyrighted audio assets.
 */
object Ps1ShellAudio {
    const val SFX_MOVE = 0
    const val SFX_CONFIRM = 1
    const val SFX_CANCEL = 2
    const val SFX_ERROR = 3
    const val SFX_BOOT_INTRO = 4
    const val SFX_DISC_LAUNCH = 5

    private const val SAMPLE_RATE = 44100
    private const val BOOT_SOUND_LATEST_MS = 600L
    private const val SLOW_WAVE_SAMPLES = 32
    private val lock = Any()

    @Volatile
    var keyToneEnabled: Boolean = true

    @Volatile
    var ambientEnabled: Boolean = false
        set(value) {
            field = value
            syncAmbientPlayback()
        }

    @Volatile
    var hostVisible: Boolean = true
        set(value) {
            field = value
            syncAmbientPlayback()
        }

    private var initializing = false
    @Volatile
    private var initialized = false
    @Volatile
    private var pool: SoundPool? = null
    private val soundIds = IntArray(6)
    private val readyIds: MutableSet<Int> = ConcurrentHashMap.newKeySet()
    // The first boot sound is asked for before it has been loaded; it is played once it is, if that is soon.
    @Volatile
    private var bootAskedAt = -BOOT_SOUND_LATEST_MS

    private var ambient: AmbientPad? = null

    /** Synthesizes the sounds on a thread of its own, the first start has nothing to wait for here. */
    fun initialize(context: Context) {
        val appContext = context.applicationContext
        synchronized(lock) {
            if (initializing) return
            initializing = true
        }
        thread(isDaemon = true, name = "Ps1ShellSounds") { load(appContext) }
    }

    private fun load(context: Context) {
        val sfxDir = File(context.cacheDir, "ps1ui_sfx_v2").apply { mkdirs() }
        val sp = SoundPool.Builder()
            .setMaxStreams(6)
            .setAudioAttributes(
                AudioAttributes.Builder()
                    .setUsage(AudioAttributes.USAGE_GAME)
                    .setContentType(AudioAttributes.CONTENT_TYPE_SONIFICATION)
                    .build()
            )
            .build()
        sp.setOnLoadCompleteListener { _, sampleId, status ->
            if (status != 0) return@setOnLoadCompleteListener
            val boot = synchronized(lock) {
                readyIds.add(sampleId)
                sampleId == soundIds[SFX_BOOT_INTRO]
            }
            if (boot && hostVisible && SystemClock.uptimeMillis() - bootAskedAt < BOOT_SOUND_LATEST_MS) {
                playSfx(SFX_BOOT_INTRO)
            }
        }
        pool = sp

        // The boot sound first: it is the one that is needed at once.
        val generators: List<Pair<Int, () -> ShortArray>> = listOf(
            SFX_BOOT_INTRO to ::synthBootIntroSfx,
            SFX_MOVE to ::synthMoveSfx,
            SFX_CONFIRM to ::synthConfirmSfx,
            SFX_CANCEL to ::synthCancelSfx,
            SFX_ERROR to ::synthErrorSfx,
            SFX_DISC_LAUNCH to ::synthDiscLaunchSfx,
        )
        for ((index, gen) in generators) {
            val wavFile = File(sfxDir, "sfx_$index.wav")
            if (!wavFile.isFile || wavFile.length() < 128L) {
                val _ = runCatching {
                    val part = File(sfxDir, "sfx_$index.part")
                    writeWav(part, gen())
                    part.renameTo(wavFile)
                }
            }
            if (wavFile.isFile) synchronized(lock) { soundIds[index] = sp.load(wavFile.absolutePath, 1) }
        }
        initialized = true
        syncAmbientPlayback()
    }

    @JvmStatic
    fun playSfx(kind: Int) {
        if (!keyToneEnabled || kind !in soundIds.indices) return
        val sp = pool
        val id = soundIds[kind]
        if (sp == null || id == 0 || id !in readyIds) {
            if (kind == SFX_BOOT_INTRO) bootAskedAt = SystemClock.uptimeMillis()
            return
        }
        val vol = when (kind) {
            SFX_MOVE -> 0.42f
            SFX_CONFIRM -> 0.54f
            SFX_CANCEL -> 0.48f
            SFX_ERROR -> 0.48f
            SFX_BOOT_INTRO -> 0.58f
            SFX_DISC_LAUNCH -> 0.56f
            else -> 0.45f
        }
        sp.play(id, vol, vol, 1, 0, 1.0f)
    }

    fun pauseAudio() {
        hostVisible = false
    }

    fun resumeAudio() {
        hostVisible = true
    }

    private fun syncAmbientPlayback() {
        val shouldPlay = initialized && ambientEnabled && hostVisible
        synchronized(lock) {
            if (!shouldPlay) {
                // It ends by itself within one chunk; nobody waits for it.
                ambient?.stopped = true
                ambient = null
            } else if (ambient == null) {
                ambient = AmbientPad().also { it.start() }
            }
        }
    }

    private class AmbientPad : Thread("Ps1AmbientPad") {
        @Volatile
        var stopped = false

        init {
            isDaemon = true
        }

        override fun run() = runAmbientLoop { stopped }
    }

    private fun runAmbientLoop(stopped: () -> Boolean) {
        val minBuf = AudioTrack.getMinBufferSize(
            SAMPLE_RATE,
            AudioFormat.CHANNEL_OUT_MONO,
            AudioFormat.ENCODING_PCM_16BIT
        ).coerceAtLeast(4096)
        val track = runCatching {
            AudioTrack.Builder()
                .setAudioAttributes(
                    AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_GAME)
                        .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                        .build()
                )
                .setAudioFormat(
                    AudioFormat.Builder()
                        .setSampleRate(SAMPLE_RATE)
                        .setChannelMask(AudioFormat.CHANNEL_OUT_MONO)
                        .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                        .build()
                )
                .setBufferSizeInBytes(minBuf * 2)
                .setTransferMode(AudioTrack.MODE_STREAM)
                .build()
        }.getOrNull() ?: return

        val chunk = ShortArray(2048)
        val freqs = doubleArrayOf(110.0, 164.81, 220.0, 246.94, 329.63)
        val amps = doubleArrayOf(0.28, 0.22, 0.16, 0.12, 0.09)
        // Phases are added up: computed from the time, the slow detuning would grow with every minute.
        val phases = DoubleArray(freqs.size)
        val steps = DoubleArray(freqs.size)
        val gains = DoubleArray(freqs.size)
        var sampleIdx = 0L
        var fadeGain = 0.0

        try {
            track.play()
            while (!stopped()) {
                for (i in chunk.indices) {
                    // The slow waves move far too little to be computed for every sample.
                    if (i % SLOW_WAVE_SAMPLES == 0) {
                        val t = sampleIdx.toDouble() / SAMPLE_RATE
                        val lfo1 = 0.72 + 0.28 * sin(2.0 * PI * 0.11 * t)
                        val lfo2 = 0.75 + 0.25 * sin(2.0 * PI * 0.07 * t + 1.4)
                        for (f in freqs.indices) {
                            val detune = 1.0 + 0.0014 * sin(2.0 * PI * (0.05 + f * 0.017) * t)
                            steps[f] = 2.0 * PI * freqs[f] * detune / SAMPLE_RATE
                            gains[f] = amps[f] * if (f % 2 == 0) lfo1 else lfo2
                        }
                    }
                    var sum = 0.0
                    for (f in freqs.indices) {
                        sum += gains[f] * sin(phases[f])
                        phases[f] += steps[f]
                        if (phases[f] >= 2.0 * PI) phases[f] -= 2.0 * PI
                    }
                    fadeGain = (fadeGain + 1.0 / (SAMPLE_RATE * 1.2)).coerceAtMost(1.0)
                    val s = tanh(sum * 0.22 * fadeGain)
                    chunk[i] = (s * 32767.0).roundToInt().coerceIn(-32767, 32767).toShort()
                    sampleIdx++
                }
                // A track that is gone returns at once: without this the loop would spin on a whole core.
                if (track.write(chunk, 0, chunk.size) < 0) break
            }
        } catch (_: Throwable) {
        } finally {
            val stop = runCatching { track.stop() }
            track.release()
            if (stop.isFailure) Log.w("Ps1ShellAudio", "The ambient track ended early", stop.exceptionOrNull())
        }
    }

    private fun synthMoveSfx(): ShortArray {
        val len = (SAMPLE_RATE * 0.065).toInt()
        return ShortArray(len) { i ->
            val t = i.toDouble() / SAMPLE_RATE
            val env = (1.0 - exp(-t * 900.0)) * exp(-t * 62.0)
            val f = 1320.0 - 110.0 * (t / 0.065)
            val tone = 0.72 * sin(2.0 * PI * f * t) + 0.28 * sin(2.0 * PI * (f * 2.0) * t)
            (tone * env * 0.55 * 32767.0).roundToInt().coerceIn(-32767, 32767).toShort()
        }
    }

    private fun synthConfirmSfx(): ShortArray {
        val len = (SAMPLE_RATE * 0.22).toInt()
        return ShortArray(len) { i ->
            val t = i.toDouble() / SAMPLE_RATE
            val env1 = (1.0 - exp(-t * 600.0)) * exp(-t * 24.0)
            val s1 = 0.6 * sin(2.0 * PI * 880.0 * t) + 0.3 * sin(2.0 * PI * 1318.5 * t)
            val t2 = (t - 0.045).coerceAtLeast(0.0)
            val env2 = if (t >= 0.045) (1.0 - exp(-t2 * 500.0)) * exp(-t2 * 16.0) else 0.0
            val s2 = 0.65 * sin(2.0 * PI * 1318.5 * t) + 0.35 * sin(2.0 * PI * 1760.0 * t)
            val mixed = tanh((s1 * env1 + s2 * env2) * 0.48)
            (mixed * 32767.0).roundToInt().coerceIn(-32767, 32767).toShort()
        }
    }

    private fun synthCancelSfx(): ShortArray {
        val len = (SAMPLE_RATE * 0.16).toInt()
        return ShortArray(len) { i ->
            val t = i.toDouble() / SAMPLE_RATE
            val env = (1.0 - exp(-t * 500.0)) * exp(-t * 26.0)
            val f = 780.0 * exp(-t * 2.4)
            val tone = 0.75 * sin(2.0 * PI * f * t) + 0.25 * sin(2.0 * PI * (f * 1.5) * t)
            (tone * env * 0.55 * 32767.0).roundToInt().coerceIn(-32767, 32767).toShort()
        }
    }

    private fun synthErrorSfx(): ShortArray {
        val len = (SAMPLE_RATE * 0.18).toInt()
        return ShortArray(len) { i ->
            val t = i.toDouble() / SAMPLE_RATE
            val p1 = (1.0 - exp(-t * 600.0)) * exp(-t * 40.0)
            val t2 = (t - 0.075).coerceAtLeast(0.0)
            val p2 = if (t >= 0.075) (1.0 - exp(-t2 * 600.0)) * exp(-t2 * 34.0) else 0.0
            val tone = sin(2.0 * PI * 210.0 * t) + 0.4 * sin(2.0 * PI * 315.0 * t)
            (tanh(tone * (p1 + p2) * 0.45) * 32767.0).roundToInt().coerceIn(-32767, 32767).toShort()
        }
    }

    private fun synthBootIntroSfx(): ShortArray {
        val dur = 2.45
        val len = (SAMPLE_RATE * dur).toInt()
        // Act 1 deep warm console wash -> Act 2 bright crystalline resolve chime
        val chord1 = doubleArrayOf(98.0, 146.83, 196.0, 293.66, 392.0)
        val w1 = doubleArrayOf(0.45, 0.34, 0.28, 0.22, 0.15)
        val chord2 = doubleArrayOf(130.81, 196.0, 261.63, 392.0, 523.25, 659.25, 783.99)
        val w2 = doubleArrayOf(0.32, 0.26, 0.24, 0.20, 0.16, 0.12, 0.09)
        return ShortArray(len) { i ->
            val t = i.toDouble() / SAMPLE_RATE
            val env1 = (1.0 - exp(-t * 3.5)) * exp(-((t - 0.55).coerceAtLeast(0.0)) * 1.45)
            var s1 = 0.0
            for (k in chord1.indices) {
                val detune = 1.0 + 0.0022 * sin(2.0 * PI * 0.35 * t + k)
                s1 += w1[k] * sin(2.0 * PI * chord1[k] * detune * t)
            }
            val t2 = (t - 1.18).coerceAtLeast(0.0)
            val env2 = if (t > 1.18) (1.0 - exp(-t2 * 14.0)) * exp(-t2 * 1.85) else 0.0
            var s2 = 0.0
            if (env2 > 0.0005) {
                for (k in chord2.indices) {
                    val detune = 1.0 + 0.0016 * sin(2.0 * PI * 0.55 * t2 + k * 0.9)
                    s2 += w2[k] * sin(2.0 * PI * chord2[k] * detune * t2)
                }
            }
            val shimmer = if (t > 1.24) {
                val ts = t - 1.24
                (0.20 * sin(2.0 * PI * 1046.5 * ts) + 0.14 * sin(2.0 * PI * 1567.98 * ts)) *
                    (1.0 - exp(-ts * 32.0)) * exp(-ts * 2.8)
            } else {
                0.0
            }
            val mixed = tanh((s1 * env1 + s2 * env2 + shimmer) * 0.52)
            (mixed * 32767.0).roundToInt().coerceIn(-32767, 32767).toShort()
        }
    }

    private fun synthDiscLaunchSfx(): ShortArray {
        val dur = 0.95
        val len = (SAMPLE_RATE * dur).toInt()
        return ShortArray(len) { i ->
            val t = i.toDouble() / SAMPLE_RATE
            val env = (1.0 - exp(-t * 8.0)) * exp(-((t - 0.18).coerceAtLeast(0.0)) * 3.4)
            val sweepFreq = 220.0 + 440.0 * (1.0 - exp(-t * 3.5))
            val tone = 0.5 * sin(2.0 * PI * sweepFreq * t) +
                0.35 * sin(2.0 * PI * 659.25 * t) +
                0.28 * sin(2.0 * PI * 987.77 * t)
            val mixed = tanh(tone * env * 0.55)
            (mixed * 32767.0).roundToInt().coerceIn(-32767, 32767).toShort()
        }
    }

    private fun writeWav(file: File, pcm: ShortArray) {
        val dataBytes = pcm.size * 2
        val header = ByteArrayOutputStream(44)
        fun writeAscii(s: String) = s.forEach { header.write(it.code) }
        fun writeIntLE(v: Int) {
            header.write(v and 0xFF)
            header.write((v ushr 8) and 0xFF)
            header.write((v ushr 16) and 0xFF)
            header.write((v ushr 24) and 0xFF)
        }
        fun writeShortLE(v: Int) {
            header.write(v and 0xFF)
            header.write((v ushr 8) and 0xFF)
        }
        writeAscii("RIFF")
        writeIntLE(36 + dataBytes)
        writeAscii("WAVE")
        writeAscii("fmt ")
        writeIntLE(16)
        writeShortLE(1)
        writeShortLE(1)
        writeIntLE(SAMPLE_RATE)
        writeIntLE(SAMPLE_RATE * 2)
        writeShortLE(2)
        writeShortLE(16)
        writeAscii("data")
        writeIntLE(dataBytes)

        val pcmBytes = ByteArray(dataBytes)
        var p = 0
        for (sample in pcm) {
            val s = sample.toInt()
            pcmBytes[p] = (s and 0xFF).toByte()
            pcmBytes[p + 1] = ((s ushr 8) and 0xFF).toByte()
            p += 2
        }
        FileOutputStream(file).use { out ->
            out.write(header.toByteArray())
            out.write(pcmBytes)
        }
    }
}
