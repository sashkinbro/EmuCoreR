// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.data

import android.content.Context
import com.google.android.gms.tasks.Task
import com.google.firebase.firestore.FirebaseFirestore
import com.google.firebase.firestore.Query
import com.sbro.emucorer.data.ps1.Ps1CatalogMatcher
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.suspendCancellableCoroutine
import kotlinx.coroutines.withContext
import kotlin.coroutines.resume
import kotlin.coroutines.resumeWithException

data class TopGameStat(
    val key: String,
    val serial: String?,
    val title: String,
    val totalPlayTimeMs: Long,
    val sessions: Int,
    val players: Int,
    val lastPlayedAtMs: Long?,
    val catalogId: Long? = null,
    val coverUrl: String? = null,
    val fallbackCoverUrl: String? = null,
    /** Every regional release and disc counted here, [key] included. */
    val groupKeys: List<String> = listOf(key)
)

data class GameDeviceStat(
    val soc: String,
    val gpu: String?,
    val ramMb: Int,
    val totalPlayTimeMs: Long,
    val sessions: Int,
    val isCurrent: Boolean
)

data class TopGamesSnapshot(
    val period: GameTopPeriod,
    val entries: List<TopGameStat> = emptyList(),
    /** Zero until the cloud function has published the list for the first time. */
    val updatedAtMs: Long = 0L,
    val totalGames: Int = 0,
    val totalPlayTimeMs: Long = 0L,
    val totalPlayers: Int = 0,
    val fetchedAtMs: Long = 0L
)

enum class GameTopPeriod(val docId: String) {
    AllTime("allTime"),
    Week("week"),
    Month("month")
}

/** Reads the lists the cloud function builds once a day: one document for each period. */
class TopGamesRepository(context: Context) {

    private val appContext = context.applicationContext
    private val firestore = FirebaseFirestore.getInstance()
    private val catalog = Ps1CatalogMatcher(appContext)
    private val covers = CoverArtRepository(appContext)
    private val cache = HashMap<GameTopPeriod, TopGamesSnapshot>()

    suspend fun load(period: GameTopPeriod, forceRefresh: Boolean = false): TopGamesSnapshot {
        val cached = synchronized(cache) { cache[period] }
        if (!forceRefresh && cached != null && System.currentTimeMillis() - cached.fetchedAtMs in 0 until CACHE_TTL_MS) {
            return cached
        }
        val document = firestore.collection(GameStatsFields.SUMMARY_COLLECTION).document(period.docId).get().await()
        if (!document.exists()) return TopGamesSnapshot(period)
        return withContext(Dispatchers.IO) {
            val entries = (document.get("entries") as? List<*>).orEmpty().mapNotNull(::toTopGameStat)
            TopGamesSnapshot(
                period = period,
                entries = groupTopGames(withCatalog(entries)),
                updatedAtMs = document.getTimestamp("updatedAt")?.toDate()?.time ?: 0L,
                totalGames = document.getLong("totalGames").toCount(),
                totalPlayTimeMs = document.getLong("totalPlayTimeMs") ?: 0L,
                totalPlayers = document.getLong("totalPlayers").toCount(),
                fetchedAtMs = System.currentTimeMillis()
            )
        }.also { synchronized(cache) { cache[period] = it } }
    }

    suspend fun loadDevices(game: TopGameStat): List<GameDeviceStat> {
        val keys = game.groupKeys.filter(::isValidGameStatKey).distinct().take(MAX_DEVICE_QUERY_KEYS)
        if (keys.isEmpty()) return emptyList()
        val documents = firestore.collection(GameStatsFields.DEVICE_COLLECTION)
            .whereIn(GameStatsFields.KEY, keys)
            .orderBy(GameStatsFields.TOTAL_MS, Query.Direction.DESCENDING)
            // The same device may come once for every regional release.
            .limit(MAX_DEVICES * keys.size.toLong())
            .get()
            .await()
            .documents
        return withContext(Dispatchers.IO) {
            val current = normalizeGameDeviceKey(ProfileDeviceInfoProvider.current(appContext).soc)
            documents.groupBy { it.getString(GameStatsFields.DEVICE_KEY).orEmpty() }
                .map { (deviceKey, stats) ->
                    val first = stats.first()
                    GameDeviceStat(
                        soc = first.getString(GameStatsFields.SOC)?.takeIf { it.isNotBlank() } ?: deviceKey,
                        gpu = first.getString(GameStatsFields.GPU)?.takeIf { it.isNotBlank() },
                        ramMb = first.getLong(GameStatsFields.RAM).toCount(),
                        totalPlayTimeMs = stats.sumOf { it.getLong(GameStatsFields.TOTAL_MS) ?: 0L },
                        sessions = stats.sumOf { it.getLong(GameStatsFields.SESSIONS) ?: 0L }.toCount(),
                        isCurrent = deviceKey == current
                    )
                }
                .sortedByDescending { it.totalPlayTimeMs }
                .take(MAX_DEVICES)
        }
    }

    /** The name comes from the catalog where the game is known there: the counted one is whatever the first player's file was called. */
    private fun withCatalog(entries: List<TopGameStat>): List<TopGameStat> {
        fun game(entry: TopGameStat) = Ps1CatalogMatcher.Game(entry.title, entry.serial ?: entry.key)
        val known = catalog.match(entries.map(::game))
        return entries.map { entry ->
            val match = known[game(entry)]
            val serialCover = covers.buildPublicCoverUrl(entry.serial ?: entry.key)
            entry.copy(
                title = match?.name ?: entry.title,
                catalogId = match?.igdbId,
                // One look for the whole list; the jewel case only where the catalog has no cover.
                coverUrl = match?.coverUrl ?: serialCover,
                fallbackCoverUrl = serialCover
            )
        }
    }

    private suspend fun <T> Task<T>.await(): T = suspendCancellableCoroutine { continuation ->
        addOnSuccessListener { result -> continuation.resume(result) }
        addOnFailureListener { error -> continuation.resumeWithException(error) }
        addOnCanceledListener { continuation.cancel() }
    }

    private companion object {
        const val CACHE_TTL_MS = 6L * 60L * 60L * 1000L
        const val MAX_DEVICE_QUERY_KEYS = 10
        const val MAX_DEVICES = 5
    }
}

private fun Long?.toCount(): Int = (this ?: 0L).coerceIn(0L, Int.MAX_VALUE.toLong()).toInt()

internal fun toTopGameStat(raw: Any?): TopGameStat? {
    val map = raw as? Map<*, *> ?: return null
    val key = (map[GameStatsFields.KEY] as? String)?.takeIf(::isValidGameStatKey) ?: return null
    fun number(name: String) = (map[name] as? Number)?.toLong()
    return TopGameStat(
        key = key,
        serial = (map[GameStatsFields.SERIAL] as? String)?.takeIf { it.isNotBlank() },
        title = (map[GameStatsFields.TITLE] as? String)?.takeIf { it.isNotBlank() } ?: key,
        totalPlayTimeMs = (number(GameStatsFields.TOTAL_MS) ?: 0L).coerceAtLeast(0L),
        sessions = number(GameStatsFields.SESSIONS).toCount(),
        players = number(GameStatsFields.PLAYERS).toCount(),
        lastPlayedAtMs = number(GameStatsFields.LAST_PLAYED_AT_MS)?.takeIf { it > 0L }
    )
}

/** Regional releases and discs of one game become one line, most played first. */
internal fun groupTopGames(entries: List<TopGameStat>): List<TopGameStat> =
    entries.groupBy { it.catalogId?.toString() ?: it.key }
        .values
        .map { group ->
            val dominant = group.maxBy { it.totalPlayTimeMs }
            dominant.copy(
                totalPlayTimeMs = group.sumOf { it.totalPlayTimeMs },
                sessions = group.sumOf { it.sessions.toLong() }.toCount(),
                players = group.sumOf { it.players.toLong() }.toCount(),
                lastPlayedAtMs = group.mapNotNull { it.lastPlayedAtMs }.maxOrNull(),
                groupKeys = group.flatMap { it.groupKeys }.distinct()
            )
        }
        .sortedByDescending { it.totalPlayTimeMs }

enum class TopGamesSort {
    PlayTime,
    Players,
    Sessions,
    Recent
}

/** The week and the month count only time and sessions. */
internal fun topGamesSorts(period: GameTopPeriod): List<TopGamesSort> =
    if (period == GameTopPeriod.AllTime) TopGamesSort.entries else listOf(TopGamesSort.PlayTime, TopGamesSort.Sessions)

data class RankedTopGame(val rank: Int, val game: TopGameStat)

/** The place belongs to the game in the whole list; a search only hides the others. */
internal fun rankTopGames(entries: List<TopGameStat>, sort: TopGamesSort, query: String): List<RankedTopGame> {
    val order = when (sort) {
        TopGamesSort.PlayTime -> compareByDescending<TopGameStat> { it.totalPlayTimeMs }
        TopGamesSort.Players -> compareByDescending { it.players }
        TopGamesSort.Sessions -> compareByDescending { it.sessions }
        TopGamesSort.Recent -> compareByDescending { it.lastPlayedAtMs ?: 0L }
    }
    val wanted = query.trim()
    return entries.sortedWith(order.thenByDescending { it.totalPlayTimeMs })
        .mapIndexed { index, game -> RankedTopGame(index + 1, game) }
        .filter { (_, game) ->
            wanted.isEmpty() || game.title.contains(wanted, ignoreCase = true) ||
                game.groupKeys.any { it.contains(wanted, ignoreCase = true) }
        }
}
