// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.data

import android.content.Context
import androidx.core.content.edit
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import org.json.JSONArray
import org.json.JSONObject
import java.util.UUID

/** Play time on its way to the cloud. The [id] stays the same over retries, so the cloud can tell a repeat. */
data class InFlightPlayTime(val id: String, val entries: List<PlayerPlayTimeDelta>)

/** Pause after failed uploads in a row: 1, 2, 4 and so on up to 60 minutes. */
internal fun playTimeUploadPauseMs(failures: Int): Long =
    if (failures <= 0) 0L else (60_000L shl (failures - 1).coerceAtMost(16)).coerceAtMost(60L * 60_000L)

class PlayTimeSyncCacheRepository(context: Context) {

    private val preferences = context.applicationContext.getSharedPreferences(PREFERENCES_NAME, Context.MODE_PRIVATE)

    suspend fun add(entry: PlayerPlayTimeDelta) {
        if (entry.gamePath.isNullOrBlank() || entry.durationMs <= 0L || isAutotestPlayTimeEntry(entry)) return
        mutex.withLock {
            withContext(Dispatchers.IO) {
                val entries = readEntriesLocked().toMutableMap()
                val key = buildCacheKey(entry)
                val existing = entries[key]
                entries[key] = existing?.copy(
                    title = entry.title.ifBlank { existing.title },
                    serial = entry.serial ?: existing.serial,
                    coverArtPath = entry.coverArtPath ?: existing.coverArtPath,
                    durationMs = existing.durationMs + entry.durationMs,
                    sessionCount = existing.sessionCount + entry.sessionCount,
                    lastPlayedAtMs = maxOf(existing.lastPlayedAtMs, entry.lastPlayedAtMs)
                ) ?: entry
                writeEntriesLocked(entries.values.toList())
            }
        }
    }

    /** Read-only view of the play time the cloud has not confirmed yet: waiting and on its way. */
    suspend fun snapshotUnflushed(): List<PlayerPlayTimeDelta> {
        return mutex.withLock {
            withContext(Dispatchers.IO) { readInFlightLocked()?.entries.orEmpty() + readEntriesLocked().values }
        }
    }

    /**
     * The batch to upload: first the one that has not been confirmed, otherwise everything that waits.
     * It stays stored until [completeUpload], so neither a failure nor a killed process loses time.
     */
    suspend fun beginUpload(): InFlightPlayTime? {
        return mutex.withLock {
            withContext(Dispatchers.IO) {
                readInFlightLocked()?.let { return@withContext it }
                val entries = readEntriesLocked().values.toList()
                if (entries.isEmpty()) return@withContext null
                InFlightPlayTime(UUID.randomUUID().toString(), entries).also { batch ->
                    preferences.edit {
                        putString(KEY_IN_FLIGHT_ID, batch.id)
                        putString(KEY_IN_FLIGHT_ENTRIES, encodeEntries(entries))
                        remove(KEY_PENDING_ENTRIES)
                    }
                }
            }
        }
    }

    suspend fun completeUpload(id: String, nowMs: Long) {
        mutex.withLock {
            withContext(Dispatchers.IO) {
                preferences.edit {
                    if (preferences.getString(KEY_IN_FLIGHT_ID, null) == id) {
                        remove(KEY_IN_FLIGHT_ID)
                        remove(KEY_IN_FLIGHT_ENTRIES)
                    }
                    remove(KEY_FAILURES)
                    remove(KEY_NEXT_ATTEMPT_AT_MS)
                    putLong(KEY_LAST_CLOUD_SYNC_AT_MS, nowMs)
                }
            }
        }
    }

    suspend fun recordUploadFailure(nowMs: Long) {
        mutex.withLock {
            withContext(Dispatchers.IO) {
                val failures = preferences.getInt(KEY_FAILURES, 0) + 1
                preferences.edit {
                    putInt(KEY_FAILURES, failures)
                    putLong(KEY_NEXT_ATTEMPT_AT_MS, nowMs + playTimeUploadPauseMs(failures))
                }
            }
        }
    }

    suspend fun getNextUploadAtMs(): Long {
        return mutex.withLock {
            withContext(Dispatchers.IO) { preferences.getLong(KEY_NEXT_ATTEMPT_AT_MS, 0L) }
        }
    }

    suspend fun getLastCloudSyncAtMs(): Long {
        return mutex.withLock {
            withContext(Dispatchers.IO) {
                preferences.getLong(KEY_LAST_CLOUD_SYNC_AT_MS, 0L)
            }
        }
    }

    private fun readInFlightLocked(): InFlightPlayTime? {
        val id = preferences.getString(KEY_IN_FLIGHT_ID, null) ?: return null
        val entries = decodeEntries(preferences.getString(KEY_IN_FLIGHT_ENTRIES, null))
        return if (entries.isEmpty()) null else InFlightPlayTime(id, entries.values.toList())
    }

    private fun readEntriesLocked(): Map<String, PlayerPlayTimeDelta> =
        decodeEntries(preferences.getString(KEY_PENDING_ENTRIES, null))

    private fun decodeEntries(stored: String?): Map<String, PlayerPlayTimeDelta> {
        val raw = stored.orEmpty()
        if (raw.isBlank()) return emptyMap()
        return runCatching {
            val array = JSONArray(raw)
            buildMap {
                repeat(array.length()) { index ->
                    val json = array.optJSONObject(index) ?: return@repeat
                    val entry = PlayerPlayTimeDelta(
                        gamePath = json.optString("path").takeIf { it.isNotBlank() },
                        title = json.optString("title"),
                        serial = json.optString("serial").takeIf { it.isNotBlank() },
                        coverArtPath = json.optString("cover").takeIf { it.isNotBlank() },
                        durationMs = json.optLong("durationMs"),
                        sessionCount = json.optLong("sessions"),
                        lastPlayedAtMs = json.optLong("lastPlayedAtMs")
                    )
                    if (!entry.gamePath.isNullOrBlank() && entry.durationMs > 0L && !isAutotestPlayTimeEntry(entry)) {
                        put(buildCacheKey(entry), entry)
                    }
                }
            }
        }.getOrDefault(emptyMap())
    }

    private fun writeEntriesLocked(entries: List<PlayerPlayTimeDelta>) =
        preferences.edit { putString(KEY_PENDING_ENTRIES, encodeEntries(entries)) }

    private fun encodeEntries(entries: List<PlayerPlayTimeDelta>): String {
        val array = JSONArray()
        entries.filterNot(::isAutotestPlayTimeEntry).forEach { entry ->
            array.put(
                JSONObject()
                    .put("path", entry.gamePath.orEmpty())
                    .put("title", entry.title)
                    .put("serial", entry.serial.orEmpty())
                    .put("cover", entry.coverArtPath.orEmpty())
                    .put("durationMs", entry.durationMs)
                    .put("sessions", entry.sessionCount)
                    .put("lastPlayedAtMs", entry.lastPlayedAtMs)
            )
        }
        return array.toString()
    }

    private fun buildCacheKey(entry: PlayerPlayTimeDelta): String {
        return entry.serial?.takeIf { it.isNotBlank() }?.uppercase()
            ?: entry.gamePath.orEmpty()
    }

    private companion object {
        const val PREFERENCES_NAME = "play_time_sync_cache"
        const val KEY_PENDING_ENTRIES = "pending_entries"
        const val KEY_LAST_CLOUD_SYNC_AT_MS = "last_cloud_sync_at_ms"
        const val KEY_IN_FLIGHT_ID = "in_flight_id"
        const val KEY_IN_FLIGHT_ENTRIES = "in_flight_entries"
        const val KEY_FAILURES = "upload_failures"
        const val KEY_NEXT_ATTEMPT_AT_MS = "next_upload_at_ms"

        // The emulation screen writes while the play time screen reads through its own repository.
        val mutex = Mutex()
    }
}
