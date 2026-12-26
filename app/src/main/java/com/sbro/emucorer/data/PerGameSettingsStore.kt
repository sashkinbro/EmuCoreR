// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.data

import android.content.Context
import android.util.Log
import com.sbro.emucorer.core.EmulatorStorage
import org.json.JSONException
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.util.concurrent.Executor
import java.util.concurrent.Executors

/**
 * The profiles of all games in memory, with their file behind them. Reading never waits for a write,
 * and changes made while one is running go to the file together.
 */
internal class PerGameSettingsStore(private val file: File, private val writer: Executor) {
    private val stateLock = Any()
    private val fileLock = Any()
    @Volatile
    private var loaded: Map<String, PerGameSettings>? = null
    private var version = 0L
    private var writtenVersion = 0L
    private var writeQueued = false

    /** By game, sorted by title. */
    fun profiles(): Map<String, PerGameSettings> = loaded ?: synchronized(stateLock) { load() }.orEmpty()

    fun change(transform: (Map<String, PerGameSettings>) -> Map<String, PerGameSettings>) {
        synchronized(stateLock) {
            // An unreadable file must not be replaced by the little that is known here.
            val before = load() ?: return
            val after = transform(before)
            if (after === before) return
            // Values a profile doesn't own are not stored: keep here what the file would give back.
            loaded = after.mapValues { (gameKey, profile) ->
                if (before[gameKey] === profile) profile else profile.toJson().toPerGameSettings()
            }.sortedByTitle()
            version++
            if (writeQueued) return
            writeQueued = true
        }
        writer.execute(::write)
    }

    fun flush() = write()

    private fun load(): Map<String, PerGameSettings>? {
        loaded?.let { return it }
        val profiles = when {
            !file.exists() -> emptyList()
            else -> try {
                JSONObject(file.readText()).toProfiles()
            } catch (error: JSONException) {
                keepDamagedFile(error)
                emptyList()
            } catch (error: IOException) {
                // The file may be fine: nothing is remembered, so the next call reads it again.
                Log.e(TAG, "Can't read the settings of the games", error)
                return null
            }
        }
        return profiles.associateBy { it.gameKey }.sortedByTitle().also { loaded = it }
    }

    private fun keepDamagedFile(error: JSONException) {
        val copy = File(file.path + ".damaged")
        Log.e(TAG, "The settings of the games are damaged, a copy stays in ${copy.name}", error)
        runCatching { file.copyTo(copy, overwrite = true) }
            .onFailure { Log.w(TAG, "Could not keep the damaged file", it) }
    }

    private fun write() {
        synchronized(fileLock) {
            val profiles: Map<String, PerGameSettings>
            val writing: Long
            synchronized(stateLock) {
                writeQueued = false
                if (version == writtenVersion) return
                profiles = loaded.orEmpty()
                writing = version
            }
            try {
                val text = profiles.values.toList().toProfilesJson().toString(2)
                file.parentFile?.mkdirs()
                file.replaceAtomically { it.write(text.toByteArray()) }
                synchronized(stateLock) { writtenVersion = writing }
            } catch (error: IOException) {
                // Still newer than the file: the next change or flush writes it.
                Log.e(TAG, "Can't write the settings of the games", error)
            }
        }
    }

    private fun Map<String, PerGameSettings>.sortedByTitle(): Map<String, PerGameSettings> =
        values.sortedBy { it.gameTitle.lowercase() }.associateBy { it.gameKey }

    companion object {
        private const val TAG = "PerGameSettings"
        private val stores = HashMap<String, PerGameSettingsStore>()
        private val sharedWriter = Executors.newSingleThreadExecutor { task ->
            Thread(task, "GameSettingsWriter").apply { isDaemon = true }
        }

        fun shared(context: Context): PerGameSettingsStore {
            val file = File(EmulatorStorage.appStateDir(context), "per-game-settings.json")
            return synchronized(stores) {
                stores.getOrPut(file.absolutePath) { PerGameSettingsStore(file, sharedWriter) }
            }
        }
    }
}
