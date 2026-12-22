package com.sbro.emucorer.ui.settings

import android.content.Context
import android.net.Uri
import androidx.compose.foundation.background
import androidx.compose.runtime.Stable
import androidx.compose.runtime.derivedStateOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import com.sbro.emucorer.core.EmulatorBridge
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.GameItem
import com.sbro.emucorer.data.GameLibraryCacheRepository
import com.sbro.emucorer.data.PerGameInterfaceSettings
import com.sbro.emucorer.data.PerGameSettings
import com.sbro.emucorer.data.PerGameSettingsRepository
import com.sbro.emucorer.data.RemovedShaderPresetPaths
import com.sbro.emucorer.data.RetroArchShaderPreset
import com.sbro.emucorer.data.RetroArchShaderRepository
import com.sbro.emucorer.data.ShaderPresetSelectionCleanup
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.withContext
import org.json.JSONObject

/** The profiles of the games, the library and the shader presets behind the game manager. */
@Stable
internal class GameSettingsManagerState(private val context: Context) {
    private val preferences = AppPreferences(context)
    private val repository = PerGameSettingsRepository(context)
    private val shaders = RetroArchShaderRepository(context)
    private val library = GameLibraryCacheRepository(context)

    /** Null until they are read: before that an edit would replace a profile that isn't known yet. */
    var profiles by mutableStateOf<List<PerGameSettings>?>(null)
        private set
    var shaderPresets by mutableStateOf(emptyList<RetroArchShaderPreset>())
        private set
    private var libraryGames by mutableStateOf(emptyList<GameItem>())

    /** The library, and the games that are no longer in it but still have a profile. */
    val games: List<GameItem> by derivedStateOf {
        val inLibrary = libraryGames.mapTo(HashSet()) { it.path }
        val onlyProfiles = profiles.orEmpty().filterNot { it.gameKey in inLibrary }.map { profile ->
            GameItem(
                path = profile.gameKey,
                title = profile.gameTitle,
                fileName = profile.gameTitle,
                fileSize = 0L,
                lastModified = profile.updatedAt,
                serial = profile.gameSerial
            )
        }
        (libraryGames + onlyProfiles).sortedBy { it.title.lowercase() }
    }

    fun profile(gameKey: String): PerGameSettings? = profiles?.firstOrNull { it.gameKey == gameKey }

    suspend fun loadProfiles() {
        profiles = withContext(Dispatchers.IO) { repository.getAll() }
    }

    suspend fun loadShaderPresets() {
        shaderPresets = withContext(Dispatchers.IO) { shaders.listPresets() }
    }

    suspend fun loadLibrary(rootPaths: List<String>, preferEnglishTitles: Boolean) {
        libraryGames = withContext(Dispatchers.IO) {
            if (rootPaths.isEmpty()) emptyList()
            else library.loadSnapshot(GameLibraryCacheRepository.libraryKey(rootPaths), preferEnglishTitles).games
        }
    }

    /**
     * Kept in memory at once and written to the file in the background, so nothing is lost when the
     * screen is left right after a change. Interface options stay sparse: only values that differ from
     * the app settings belong to the game, so the rest keeps following later global changes.
     */
    fun save(draft: PerGameSettings, interfaceDefaults: PerGameInterfaceSettings) {
        repository.update(draft.gameKey) { existing ->
            draft.copy(
                // The layout editor writes these two behind the back of the draft.
                touchControlsLayout = existing?.touchControlsLayout,
                customTouchControls = existing?.customTouchControls,
                interfaceSettings = draft.interfaceSettings?.overridesComparedWith(interfaceDefaults),
                providedKeys = null
            )
        }
        profiles = repository.getAll()
    }

    fun delete(gameKey: String) {
        repository.delete(gameKey)
        profiles = repository.getAll()
    }

    fun deleteAll() {
        repository.deleteAll()
        profiles = repository.getAll()
    }

    suspend fun exportTo(uri: Uri): Boolean = withContext(Dispatchers.IO) {
        runCatching {
            context.contentResolver.openOutputStream(uri)?.use {
                it.write(repository.exportJson().toString(2).toByteArray())
            } != null
        }.getOrDefault(false)
    }

    suspend fun importFrom(uri: Uri): Boolean {
        val imported = withContext(Dispatchers.IO) {
            runCatching {
                val text = context.contentResolver.openInputStream(uri)?.use { it.readBytes().decodeToString() }
                    ?: return@runCatching false
                repository.importJson(JSONObject(text))
                true
            }.getOrDefault(false)
        }
        if (imported) loadProfiles()
        return imported
    }

    /** Deletes the presets; a profile, the settings of the app or a running game that used one lets it go. */
    suspend fun removeShaderPresets(paths: Set<String>): Boolean {
        var deleted = false
        return try {
            withContext(Dispatchers.IO) {
                val _ = shaders.removePresets(paths).getOrThrow()
                deleted = true
                ShaderPresetSelectionCleanup.clearRemovedSelections(preferences, repository, paths)
            }
            true
        } catch (cancelled: CancellationException) {
            throw cancelled
        } catch (_: Exception) {
            false
        } finally {
            if (deleted) withContext(NonCancellable) { forgetDeletedPresets(RemovedShaderPresetPaths(paths)) }
        }
    }

    private suspend fun forgetDeletedPresets(deleted: RemovedShaderPresetPaths) {
        val running = withContext(Dispatchers.IO) {
            EmulatorBridge.getSetting("EmuCore/GS", "ShaderChainPreset", "string")
        }
        if (deleted.contains(running)) {
            val _ = runCatching {
                EmulatorBridge.setSetting("EmuCore/GS", "ShaderChainEnabled", "bool", "false")
                EmulatorBridge.setSetting("EmuCore/GS", "ShaderChainPreset", "string", "")
            }
        }
        shaderPresets = runCatching { withContext(Dispatchers.IO) { shaders.listPresets() } }
            .getOrElse { shaderPresets.filterNot { deleted.contains(it.absolutePath) } }
        loadProfiles()
    }
}
