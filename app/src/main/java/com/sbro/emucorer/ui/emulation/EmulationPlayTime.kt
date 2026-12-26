// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import android.content.Context
import android.util.Log
import com.sbro.emucorer.EmuCoreRApp
import com.sbro.emucorer.data.PlayTimeRepository
import com.sbro.emucorer.data.PlayTimeSyncCacheRepository
import com.sbro.emucorer.data.PlayerPlayTimeDelta
import com.sbro.emucorer.data.PlayerProfileRepository
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import java.util.concurrent.atomic.AtomicLong

/** Counts the time played (no menu, pause or background) for the local log and the player's profile. */
internal class EmulationPlayTime(
    private val context: Context,
    private val scope: CoroutineScope,
    private val game: () -> PlayedGame
) {
    private val profile = PlayerProfileRepository(context)
    private val cache = PlayTimeSyncCacheRepository(context)
    private val sessions = PlayTimeSessionTracker(PlayTimeRepository(context)) { session ->
        profile.recordRecentSession(session)
    }
    private val _activeMs = MutableStateFlow(0L)
    val activeMs: StateFlow<Long> = _activeMs.asStateFlow()

    private val mutex = Mutex()
    private val unsyncedMs = AtomicLong()
    private var syncJob: Job? = null
    private var lastCloudSyncAtMs = 0L
    // Test runs may last for minutes, but must never enter the player's statistics.
    @Volatile
    private var tracked = false
    @Volatile
    private var sessionToCount = false

    val hasUnstored: Boolean get() = unsyncedMs.get() > 0L

    /** Ends what was counted before and starts from zero; nothing is recorded until [track]. */
    fun reset() {
        finish()
        _activeMs.value = 0L
        unsyncedMs.set(0L)
        tracked = false
        sessionToCount = false
    }

    fun track(fallbackPath: String) {
        val game = game()
        tracked = true
        sessionToCount = true
        val path = game.path ?: fallbackPath
        if (path.isNotBlank()) {
            sessions.begin(gamePath = path, serial = game.serial, title = game.title, coverArtPath = game.coverPath)
        }
    }

    /** One second of play; returns the time so far. */
    fun tick(): Long {
        val played = _activeMs.value + 1_000L
        _activeMs.value = played
        sessions.onActiveTick(played)
        if (tracked && unsyncedMs.addAndGet(1_000L) >= LOCAL_CACHE_INTERVAL_MS && syncJob?.isActive != true) {
            syncJob = scope.launch(Dispatchers.IO) { sync() }
        }
        return played
    }

    /** Before the app may be killed in the background. */
    fun flushLog() = sessions.flush(_activeMs.value)

    fun finish() = sessions.finish(_activeMs.value)

    suspend fun sync() {
        store()
        upload(force = false)
    }

    fun uploadInBackground() {
        (context.applicationContext as EmuCoreRApp).applicationScope.launch { upload(force = true) }
    }

    /** Keeps the time not uploaded yet in a file. */
    suspend fun store() = mutex.withLock {
        if (!tracked) {
            unsyncedMs.set(0L)
            sessionToCount = false
            return@withLock
        }
        val duration = unsyncedMs.getAndSet(0L)
        if (duration <= 0L) return@withLock
        val game = game()
        val stored = runCatching {
            cache.add(
                PlayerPlayTimeDelta(
                    gamePath = game.path,
                    title = game.title,
                    serial = game.serialOrNull,
                    coverArtPath = game.coverPath,
                    durationMs = duration,
                    sessionCount = if (sessionToCount) 1L else 0L
                )
            )
        }.isSuccess
        if (stored) sessionToCount = false else unsyncedMs.addAndGet(duration)
    }

    private suspend fun upload(force: Boolean) {
        try {
            uploadStored(force)
        } catch (error: CancellationException) {
            throw error
        } catch (error: Exception) {
            Log.w("EmulationPlayTime", "Could not upload the play time", error)
        }
    }

    private suspend fun uploadStored(force: Boolean) {
        val now = System.currentTimeMillis()
        val lastSync = maxOf(lastCloudSyncAtMs, cache.getLastCloudSyncAtMs())
        if (!force && (now - lastSync < CLOUD_SYNC_INTERVAL_MS || now < cache.getNextUploadAtMs())) return
        if (!profile.hasSignedInUser()) return
        // The batch left from a failed upload, then what has been played since.
        repeat(2) {
            val batch = cache.beginUpload() ?: return
            try {
                profile.recordPlayTimeBatch(batch.entries, batch.id)
            } catch (error: CancellationException) {
                throw error
            } catch (error: Exception) {
                cache.recordUploadFailure(now)
                throw error
            }
            lastCloudSyncAtMs = now
            cache.completeUpload(batch.id, now)
        }
    }

    private companion object {
        const val LOCAL_CACHE_INTERVAL_MS = 60_000L
        const val CLOUD_SYNC_INTERVAL_MS = 10L * 60_000L
    }
}
