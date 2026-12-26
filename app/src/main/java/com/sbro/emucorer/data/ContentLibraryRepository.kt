// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.data

import android.content.Context
import com.sbro.emucorer.core.EmulatorBridge
import kotlinx.coroutines.flow.first
import java.util.Locale

data class SelectedGameIdentity(val serial: String?)

class ContentLibraryRepository(context: Context) {
    private val appContext = context.applicationContext
    private val preferences = AppPreferences(appContext)
    private val cache = GameLibraryCacheRepository(appContext)

    suspend fun loadGames(): List<GameItem> {
        return cache.loadLibrary(preferences.gamePaths.first(), preferences.preferEnglishGameTitles.first())
            .filter { !it.serial.isNullOrBlank() }
            .sortedBy { it.title.lowercase(Locale.getDefault()) }
    }

    fun resolveIdentity(game: GameItem): SelectedGameIdentity {
        val metadata = runCatching { EmulatorBridge.getGameMetadata(game.path) }.getOrNull()
        val serial = metadata?.serial?.normalizeGameSerial() ?: game.serial?.normalizeGameSerial()
        return SelectedGameIdentity(serial = serial)
    }
}

private fun String.normalizeGameSerial(): String? {
    val compact = trim().uppercase(Locale.US).replace(Regex("[-_ ]"), "")
    if (!compact.matches(Regex("[A-Z]{4}[0-9]{5}"))) return null
    return "${compact.take(4)}-${compact.drop(4)}"
}
