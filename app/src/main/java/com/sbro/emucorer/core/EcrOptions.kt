// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.core

import android.content.Context
import android.content.SharedPreferences

/**
 * The player's own values for the options of the `libecr` core. They are pushed to the core before
 * every launch and persisted in a dedicated SharedPreferences file so the settings UI stays
 * synchronous. The options themselves are described by [EcrCoreOptions].
 */
object EcrOptions {
    internal const val PREFS_NAME = "ecr_core_options"
    internal const val LEGACY_PREFS_NAME = "swanstation_core_options"
    internal const val KEY_PREFIX = "ecr_"
    internal const val LEGACY_KEY_PREFIX = "swanstation_"
    private const val MIGRATION_MARKER_KEY = "__migrated_from_swanstation"
    private var prefs: SharedPreferences? = null
    private val cache = HashMap<String, String>()

    fun normalizeOptionKey(key: String): String =
        if (key.startsWith(LEGACY_KEY_PREFIX)) KEY_PREFIX + key.removePrefix(LEGACY_KEY_PREFIX) else key

    /** "Enabled" was offered once, but the core never knew it and used its default, MMap. */
    internal fun normalizeOptionValue(key: String, value: String): String =
        if (key == "ecr_CPU_FastmemMode" && value == "Enabled") "MMap" else value

    fun value(key: String): String? = cache[normalizeOptionKey(key)]

    /** All persisted core option overrides. */
    fun persistedEntries(): Map<String, String> = cache.filterKeys { !isRetired(it) }

    /** Options that are always on now. What was once stored for them, or for a game, no longer counts. */
    fun isRetired(key: String): Boolean = normalizeOptionKey(key) == "ecr_GPU_UseThread"

    fun set(key: String, value: String) {
        val normalizedKey = normalizeOptionKey(key)
        cache[normalizedKey] = value
        prefs?.edit()?.putString(normalizedKey, value)?.apply()
    }

    /** Drops a persisted override so the option falls back to its default. */
    fun remove(key: String): Boolean {
        val normalizedKey = normalizeOptionKey(key)
        val removed = cache.remove(normalizedKey) != null
        val editor = prefs?.edit()
        var touched = false
        if (prefs?.contains(normalizedKey) == true) {
            editor?.remove(normalizedKey)
            touched = true
        }
        if (key != normalizedKey && prefs?.contains(key) == true) {
            editor?.remove(key)
            touched = true
        }
        if (touched) editor?.apply()
        return removed || touched
    }

    /** Global core option overrides for backups (local file, Google Drive, Firebase profiles). */
    @Synchronized
    fun exportJson(context: Context): org.json.JSONObject {
        if (prefs == null) initialize(context)
        return org.json.JSONObject().apply {
            cache.toSortedMap().forEach { (key, value) -> put(key, value) }
        }
    }

    /**
     * Replaces the global overrides with a backup's (a full restore, not a merge). Keys this build
     * does not know and oversized values are ignored; legacy `swanstation_` keys are renamed.
     */
    @Synchronized
    fun importJson(context: Context, json: org.json.JSONObject) {
        if (prefs == null) initialize(context)
        val incoming = buildMap {
            json.keys().forEach { rawKey ->
                val value = json.opt(rawKey) as? String ?: return@forEach
                val key = normalizeOptionKey(rawKey)
                if (isKnownOptionKey(key) && value.length <= MAX_IMPORTED_VALUE_LENGTH) {
                    put(key, normalizeOptionValue(key, value))
                }
            }
        }
        val stale = cache.keys.filter { it !in incoming }
        stale.forEach(cache::remove)
        cache.putAll(incoming)
        prefs?.edit()?.apply {
            stale.forEach(::remove)
            incoming.forEach { (key, value) -> putString(key, value) }
        }?.commit()
    }

    /** Not offered any more, but the core still reads them and older backups hold them. */
    private val legacyOptionKeys = setOf(
        "ecr_GPU_ScaledDithering",
        "ecr_GPU_TrueColor",
        "ecr_GPU_DisableInterlacing",
    )

    private fun isKnownOptionKey(key: String): Boolean =
        key in legacyOptionKeys || EcrCoreOptions.option(key) != null

    private const val MAX_IMPORTED_VALUE_LENGTH = 1024

    internal fun migrateEntriesMap(
        legacyEntries: Map<String, *>,
        existingTargetEntries: Map<String, *>
    ): Map<String, String> {
        val migrated = LinkedHashMap<String, String>()
        existingTargetEntries.forEach { (key, value) ->
            if (!key.startsWith("__") && value is String) {
                val normalized = normalizeOptionKey(key)
                // Prefer already-migrated ecr_* keys over legacy keys within target.
                if (normalized == key || !migrated.containsKey(normalized)) {
                    migrated[normalized] = value
                }
            }
        }
        legacyEntries.forEach { (key, value) ->
            if (!key.startsWith("__") && value is String) {
                val normalized = normalizeOptionKey(key)
                if (!migrated.containsKey(normalized)) {
                    migrated[normalized] = value
                }
            }
        }
        return migrated
    }

    @Synchronized
    fun initialize(context: Context) {
        val appContext = context.applicationContext
        val targetPrefs = appContext.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
        prefs = targetPrefs
        if (!targetPrefs.getBoolean(MIGRATION_MARKER_KEY, false)) {
            val legacyPrefs = appContext.getSharedPreferences(LEGACY_PREFS_NAME, Context.MODE_PRIVATE)
            val migrated = migrateEntriesMap(legacyPrefs.all, targetPrefs.all)
            val editor = targetPrefs.edit()
            targetPrefs.all.keys.filter { it.startsWith(LEGACY_KEY_PREFIX) }.forEach { editor.remove(it) }
            migrated.forEach { (key, value) -> editor.putString(key, value) }
            editor.putBoolean(MIGRATION_MARKER_KEY, true)
            editor.commit()
        }
        cache.clear()
        targetPrefs.all.forEach { (key, value) ->
            if (!key.startsWith("__") && value is String) {
                val normalizedKey = normalizeOptionKey(key)
                cache[normalizedKey] = normalizeOptionValue(normalizedKey, value)
            }
        }
    }
}
