// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.data

import android.content.Context
import android.util.Log
import androidx.core.content.edit
import com.google.android.gms.tasks.Task
import com.google.firebase.Timestamp
import com.google.firebase.firestore.DocumentReference
import com.google.firebase.firestore.FieldValue
import com.google.firebase.firestore.FirebaseFirestore
import com.google.firebase.firestore.FirebaseFirestoreException
import com.google.firebase.firestore.Transaction
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.suspendCancellableCoroutine
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import org.json.JSONArray
import org.json.JSONObject
import java.util.Locale
import kotlin.coroutines.resume
import kotlin.coroutines.resumeWithException

/** Play time of one game that the community counters have not received yet. */
data class GameStatsDelta(
    val key: String,
    val serial: String?,
    val title: String,
    val durationMs: Long,
    val sessions: Long,
    val lastPlayedAtMs: Long,
    val firstPlay: Boolean
)

/** Names shared by the counters, the rules (firestore.rules) and the cloud function (functions/top.js). */
internal object GameStatsFields {
    const val ALL_TIME_COLLECTION = "gamePlayTimeStats"
    const val PERIOD_COLLECTION = "gamePeriodStats"
    const val DEVICE_COLLECTION = "gameDeviceStats"
    const val SUMMARY_COLLECTION = "gameTopSummary"

    const val KEY = "k"
    const val TITLE = "t"
    const val SERIAL = "s"
    const val TOTAL_MS = "ms"
    const val SESSIONS = "n"
    const val PLAYERS = "p"
    const val LAST_PLAYED_AT_MS = "lp"
    const val PERIOD_KEY = "pk"
    const val EXPIRE_AT = "expireAt"
    const val DEVICE_KEY = "dk"
    const val SOC = "soc"
    const val GPU = "gpu"
    const val RAM = "ram"
    const val UPDATED_AT = "u"
}

/**
 * Adds the play time to the community counters: all time, week, month and device of each game.
 * What was not accepted waits in a small stored queue. Whether a counter is created or increased is
 * decided from the server inside the transaction, so a stale guess can't get a write refused.
 */
class GameStatsUploader(context: Context) {

    private val appContext = context.applicationContext
    private val preferences = appContext.getSharedPreferences("game_stats_sync", Context.MODE_PRIVATE)
    private val firestore = FirebaseFirestore.getInstance()

    suspend fun record(deltas: List<GameStatsDelta>) = queueMutex.withLock {
        val incoming = deltas.filter { it.durationMs > 0L && isValidGameStatKey(it.key) }
        var queue = mergePendingGameStats(readQueue(), incoming)
        if (queue.isEmpty()) return@withLock
        writeQueue(queue)

        val device = DeviceFields.current(appContext)
        while (queue.isNotEmpty()) {
            // One delta per game and transaction: a document can't be written twice in one.
            val chunk = queue.distinctBy { it.key }.take(MAX_GAMES_PER_TRANSACTION)
            try {
                firestore.runTransaction { transaction ->
                    write(transaction, chunk, device)
                    null
                }.await()
            } catch (error: CancellationException) {
                throw error
            } catch (error: Exception) {
                val attempts = preferences.getInt(PREF_ATTEMPTS, 0) + if (isConnectivityFailure(error)) 0 else 1
                if (attempts < MAX_REFUSED_ATTEMPTS) {
                    preferences.edit { putInt(PREF_ATTEMPTS, attempts) }
                    throw error
                }
                Log.w(TAG, "Dropping ${chunk.size} game counters after $attempts refusals", error)
            }
            queue = queue - chunk.toSet()
            writeQueue(queue)
            preferences.edit { remove(PREF_ATTEMPTS) }
        }
    }

    private fun isConnectivityFailure(error: Exception): Boolean =
        when ((error as? FirebaseFirestoreException)?.code) {
            FirebaseFirestoreException.Code.UNAVAILABLE,
            FirebaseFirestoreException.Code.DEADLINE_EXCEEDED,
            FirebaseFirestoreException.Code.CANCELLED,
            // Several players of one game at once; the next attempt gets through.
            FirebaseFirestoreException.Code.ABORTED -> true
            else -> false
        }

    private data class DeviceFields(val key: String, val soc: String, val gpu: String?, val ramMb: Int) {
        companion object {
            fun current(context: Context): DeviceFields {
                val device = ProfileDeviceInfoProvider.current(context)
                val key = normalizeGameDeviceKey(device.soc)
                return DeviceFields(
                    key = key,
                    soc = device.soc.take(MAX_SOC_LENGTH).ifBlank { key },
                    gpu = device.gpuFamily.take(MAX_GPU_LENGTH).takeIf { it.isNotBlank() },
                    ramMb = device.ramMb.coerceIn(0L, 262_144L).toInt()
                )
            }
        }
    }

    /** One counter document: [counters] always, [identity] only when it does not exist yet. */
    private class Counter(
        val reference: DocumentReference,
        val counters: Map<String, Any>,
        val identity: Map<String, Any>
    )

    private fun write(transaction: Transaction, deltas: List<GameStatsDelta>, device: DeviceFields) {
        // Every read of a transaction has to come before its first write.
        deltas.flatMap { countersOf(it, device) }
            .map { it to transaction.get(it.reference).exists() }
            .forEach { (counter, exists) ->
                if (exists) {
                    transaction.update(counter.reference, counter.counters)
                } else {
                    transaction.set(counter.reference, counter.identity + counter.counters)
                }
            }
    }

    private fun countersOf(delta: GameStatsDelta, device: DeviceFields): List<Counter> {
        val played = mapOf<String, Any>(
            GameStatsFields.TOTAL_MS to FieldValue.increment(delta.durationMs.coerceAtMost(MAX_DELTA_MS)),
            GameStatsFields.SESSIONS to FieldValue.increment(delta.sessions.coerceIn(0L, MAX_DELTA_SESSIONS)),
            GameStatsFields.UPDATED_AT to FieldValue.serverTimestamp()
        )
        val game = buildMap<String, Any> {
            put(GameStatsFields.KEY, delta.key)
            put(GameStatsFields.TITLE, delta.title.take(MAX_TITLE_LENGTH).ifBlank { delta.key })
            delta.serial?.takeIf { it.isNotBlank() }?.let { put(GameStatsFields.SERIAL, it.take(MAX_SERIAL_LENGTH)) }
        }
        val at = delta.lastPlayedAtMs
        fun period(periodKey: String, expireAtMs: Long) = Counter(
            firestore.collection(GameStatsFields.PERIOD_COLLECTION)
                .document(GameStatsPeriods.periodStatDocId(delta.key, periodKey)),
            played,
            game + mapOf(
                GameStatsFields.PERIOD_KEY to periodKey,
                GameStatsFields.EXPIRE_AT to Timestamp(expireAtMs / 1000L, 0)
            )
        )
        return listOf(
            Counter(
                firestore.collection(GameStatsFields.ALL_TIME_COLLECTION).document(delta.key),
                played + mapOf(
                    GameStatsFields.PLAYERS to FieldValue.increment(if (delta.firstPlay) 1L else 0L),
                    GameStatsFields.LAST_PLAYED_AT_MS to at
                ),
                game
            ),
            period(GameStatsPeriods.weekKey(at), GameStatsPeriods.weekExpireAtMs(at)),
            period(GameStatsPeriods.monthKey(at), GameStatsPeriods.monthExpireAtMs(at)),
            Counter(
                firestore.collection(GameStatsFields.DEVICE_COLLECTION).document("${delta.key}_${device.key}"),
                played,
                game + buildMap {
                    put(GameStatsFields.DEVICE_KEY, device.key)
                    put(GameStatsFields.SOC, device.soc)
                    put(GameStatsFields.RAM, device.ramMb)
                    device.gpu?.let { put(GameStatsFields.GPU, it) }
                }
            )
        )
    }

    private fun readQueue(): List<GameStatsDelta> = decodeGameStats(preferences.getString(PREF_QUEUE, null))

    private fun writeQueue(queue: List<GameStatsDelta>) = preferences.edit {
        if (queue.isEmpty()) remove(PREF_QUEUE) else putString(PREF_QUEUE, encodeGameStats(queue))
    }

    private suspend fun <T> Task<T>.await(): T = suspendCancellableCoroutine { continuation ->
        addOnSuccessListener { result -> continuation.resume(result) }
        addOnFailureListener { error -> continuation.resumeWithException(error) }
        addOnCanceledListener { continuation.cancel() }
    }

    private companion object {
        const val TAG = "GameStatsUploader"
        const val PREF_QUEUE = "pending_deltas"
        const val PREF_ATTEMPTS = "pending_attempts"
        const val MAX_GAMES_PER_TRANSACTION = 25
        const val MAX_REFUSED_ATTEMPTS = 5
        const val MAX_TITLE_LENGTH = 120
        const val MAX_SERIAL_LENGTH = 32
        const val MAX_SOC_LENGTH = 80
        const val MAX_GPU_LENGTH = 40
        // The rules refuse more at once.
        const val MAX_DELTA_MS = 604_800_000L
        const val MAX_DELTA_SESSIONS = 100L

        // One queue for the whole app, while repositories are created wherever they are needed.
        val queueMutex = Mutex()
    }
}

/** Joins the waiting play time with the new; the same game within one UTC week and month becomes one. */
internal fun mergePendingGameStats(
    existing: List<GameStatsDelta>,
    incoming: List<GameStatsDelta>,
    maxEntries: Int = 50
): List<GameStatsDelta> {
    val merged = LinkedHashMap<List<String>, GameStatsDelta>()
    (existing + incoming).forEach { delta ->
        val key = listOf(
            delta.key,
            GameStatsPeriods.weekKey(delta.lastPlayedAtMs),
            GameStatsPeriods.monthKey(delta.lastPlayedAtMs)
        )
        merged[key] = merged[key]?.let {
            delta.copy(
                serial = delta.serial ?: it.serial,
                title = delta.title.ifBlank { it.title },
                durationMs = it.durationMs + delta.durationMs,
                sessions = it.sessions + delta.sessions,
                lastPlayedAtMs = maxOf(it.lastPlayedAtMs, delta.lastPlayedAtMs),
                firstPlay = it.firstPlay || delta.firstPlay
            )
        } ?: delta
    }
    return merged.values.toList().takeLast(maxEntries)
}

internal fun encodeGameStats(queue: List<GameStatsDelta>): String = JSONArray().apply {
    queue.forEach { delta ->
        put(
            JSONObject().put("k", delta.key).put("s", delta.serial.orEmpty()).put("t", delta.title)
                .put("ms", delta.durationMs).put("n", delta.sessions).put("lp", delta.lastPlayedAtMs)
                .put("f", delta.firstPlay)
        )
    }
}.toString()

internal fun decodeGameStats(raw: String?): List<GameStatsDelta> {
    if (raw.isNullOrBlank()) return emptyList()
    return runCatching {
        val array = JSONArray(raw)
        (0 until array.length()).mapNotNull { index ->
            val json = array.optJSONObject(index) ?: return@mapNotNull null
            GameStatsDelta(
                key = json.optString("k"),
                serial = json.optString("s").takeIf { it.isNotBlank() },
                title = json.optString("t"),
                durationMs = json.optLong("ms"),
                sessions = json.optLong("n"),
                lastPlayedAtMs = json.optLong("lp"),
                firstPlay = json.optBoolean("f")
            ).takeIf { it.durationMs > 0L && isValidGameStatKey(it.key) }
        }
    }.getOrDefault(emptyList())
}

internal fun normalizeGameDeviceKey(soc: String?): String = soc.orEmpty()
    .trim()
    .uppercase(Locale.ROOT)
    .replace(Regex("[^A-Z0-9_-]"), "_")
    .trim('_')
    .take(32)
    .ifBlank { "UNKNOWN" }
