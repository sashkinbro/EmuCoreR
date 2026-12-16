package com.sbro.emucorer.data

import android.content.Context
import com.sbro.emucorer.core.EmulatorStorage
import org.json.JSONObject
import java.io.File

data class InstalledRemoteTexture(
    val packId: String,
    val serial: String,
    val version: String,
    val installedAt: Long
)

data class InstalledRemoteCheat(
    val packId: String,
    val serial: String,
    val crc: String,
    val installedAt: Long
)

class RemoteContentInstallState(context: Context) {
    private val stateFile = File(EmulatorStorage.appStateDir(context.applicationContext), "remote-content.json")

    fun installedTextures(): Map<String, InstalledRemoteTexture> = synchronized(STATE_LOCK) {
        val textures = readState().optJSONObject("textures") ?: return@synchronized emptyMap()
        buildMap {
            textures.keys().forEach { id ->
                val value = textures.optJSONObject(id) ?: return@forEach
                val serial = value.optString("serial").trim()
                val version = value.optString("version").trim()
                if (serial.isNotEmpty() && version.isNotEmpty()) {
                    put(
                        id,
                        InstalledRemoteTexture(
                            packId = id,
                            serial = serial,
                            version = version,
                            installedAt = value.optLong("installedAt", 0L)
                        )
                    )
                }
            }
        }
    }

    fun installedCheats(): Map<String, InstalledRemoteCheat> = synchronized(STATE_LOCK) {
        val cheats = readState().optJSONObject("cheats") ?: return@synchronized emptyMap()
        buildMap {
            cheats.keys().forEach { id ->
                val value = cheats.optJSONObject(id) ?: return@forEach
                val serial = value.optString("serial").trim()
                if (serial.isNotEmpty()) {
                    put(
                        id,
                        InstalledRemoteCheat(
                            packId = id,
                            serial = serial,
                            crc = value.optString("crc").trim(),
                            installedAt = value.optLong("installedAt", 0L)
                        )
                    )
                }
            }
        }
    }

    fun recordTexture(pack: RemoteTexturePack, serial: String) =
        recordTexture(pack.id, pack.version, serial)

    fun recordTexture(packId: String, version: String, serial: String) = synchronized(STATE_LOCK) {
        val root = readState()
        val textures = root.optJSONObject("textures") ?: JSONObject().also { root.put("textures", it) }
        textures.put(
            packId,
            JSONObject()
                .put("serial", serial)
                .put("version", version)
                .put("installedAt", System.currentTimeMillis())
        )
        writeState(root)
    }

    fun recordCheat(pack: RemoteCheatPack, serial: String, crc: String?) = synchronized(STATE_LOCK) {
        val root = readState()
        val cheats = root.optJSONObject("cheats") ?: JSONObject().also { root.put("cheats", it) }
        cheats.put(
            pack.id,
            JSONObject()
                .put("serial", serial)
                .put("crc", crc.orEmpty())
                .put("installedAt", System.currentTimeMillis())
        )
        writeState(root)
    }

    /**
     * Forgets the packs recorded for [serial]. Packs of the split set [keepSetOf] (a catalog pack
     * shipped as "Part N of M") stay recorded, because their files are merged into the same folder.
     */
    fun removeTexturesForSerial(serial: String, keepSetOf: String? = null) = synchronized(STATE_LOCK) {
        val keepSet = keepSetOf?.let(::splitTexturePackSetKey)
        val root = readState()
        val textures = root.optJSONObject("textures") ?: return@synchronized
        textures.keys().asSequence().toList().forEach { id ->
            if (textures.optJSONObject(id)?.optString("serial").equals(serial, ignoreCase = true) &&
                (keepSet == null || splitTexturePackSetKey(id) != keepSet)
            ) {
                textures.remove(id)
            }
        }
        writeState(root)
    }

    /** True when another part of [packId]'s split set is already installed for [serial]. */
    fun hasInstalledSiblingPart(packId: String, serial: String): Boolean = synchronized(STATE_LOCK) {
        val set = splitTexturePackSetKey(packId) ?: return@synchronized false
        val textures = readState().optJSONObject("textures") ?: return@synchronized false
        textures.keys().asSequence().any { id ->
            id != packId &&
                splitTexturePackSetKey(id) == set &&
                textures.optJSONObject(id)?.optString("serial").equals(serial, ignoreCase = true)
        }
    }

    private fun readState(): JSONObject {
        if (!stateFile.exists()) return JSONObject()
        return runCatching { JSONObject(stateFile.readText()) }.getOrDefault(JSONObject())
    }

    private fun writeState(value: JSONObject) {
        stateFile.parentFile?.mkdirs()
        val temporary = File(stateFile.parentFile, "${stateFile.name}.tmp")
        temporary.writeText(value.toString())
        if (!temporary.renameTo(stateFile)) {
            temporary.copyTo(stateFile, overwrite = true)
            temporary.delete()
        }
    }

    private companion object {
        // Every instance points at the same JSON file, so the lock must be shared
        // across them: the worker, the texture screen and the cheat screen all
        // create their own RemoteContentInstallState.
        val STATE_LOCK = Any()
    }
}

private val SPLIT_TEXTURE_PACK_SUFFIX = Regex("-p\\d+of\\d+$", RegexOption.IGNORE_CASE)

/**
 * Catalog packs too big for one archive ship as "Part N of M" entries whose ids end in
 * "-p<N>of<M>". Returns the id shared by all parts of such a set, or null for a whole pack.
 */
internal fun splitTexturePackSetKey(packId: String): String? {
    val match = SPLIT_TEXTURE_PACK_SUFFIX.find(packId) ?: return null
    return packId.substring(0, match.range.first).lowercase().takeIf(String::isNotEmpty)
}
