// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.data.ps1

import android.content.Context

/** Finds the catalog entries (name, IGDB cover) of played games; what was looked up once stays in memory. */
class Ps1CatalogMatcher(context: Context) {

    data class Game(val title: String, val serial: String?)

    private val catalog = Ps1CatalogRepository(context.applicationContext)
    private val titles = Ps1TitleIndexRepository(context.applicationContext)

    /** Reads the catalog, so not for the main thread. Games the catalog does not know are left out. */
    fun match(games: Collection<Game>): Map<Game, Ps1CatalogMatch> = synchronized(known) {
        val missing = games.filterNot { it in known }
        if (missing.isNotEmpty() && catalog.ensureDatabaseReady()) {
            // A player's file may be called anything; the serial still says which game it is.
            val names = missing.associateWith { game ->
                val written = listOfNotNull(game.title, titles.titleForSerial(game.serial))
                written + written.mapNotNull(Ps1CatalogAliases::catalogName)
            }
            val found = catalog.matchTitles(names.values.flatten())
            names.forEach { (game, candidates) -> known[game] = candidates.firstNotNullOfOrNull(found::get) }
        }
        buildMap { games.forEach { game -> known[game]?.let { put(game, it) } } }
    }

    private companion object {
        const val MAX_KNOWN = 2_000
        val known = object : LinkedHashMap<Game, Ps1CatalogMatch?>() {
            override fun removeEldestEntry(eldest: MutableMap.MutableEntry<Game, Ps1CatalogMatch?>) = size > MAX_KNOWN
        }
    }
}
