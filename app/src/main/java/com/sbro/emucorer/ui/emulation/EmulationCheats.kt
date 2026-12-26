// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import android.content.Context
import com.sbro.emucorer.core.EmulatorBridge
import com.sbro.emucorer.core.GameMetadata
import com.sbro.emucorer.core.NativeApp
import com.sbro.emucorer.data.CheatBlock
import com.sbro.emucorer.data.CheatRepository
import com.sbro.emucorer.data.GamePatchRepository
import com.sbro.emucorer.data.GamePatches
import com.sbro.emucorer.data.InstalledCheatPack
import com.sbro.emucorer.data.RemoteCheatPack
import com.sbro.emucorer.data.RemoteContentCatalogRepository
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock

/** Automatic (16:9 with a wide view), stretched and 16:9. */
private val WIDE_ASPECT_RATIOS = setOf(0, 1, 3)

/** The cheats installed for the running game. */
internal data class GameCheats(val gameKey: String? = null, val blocks: List<CheatBlock> = emptyList())

/** Cheats and patches of the running game: the installed ones, the online packs, and what the core gets. */
internal class EmulationCheats(
    context: Context,
    private val scope: CoroutineScope,
    private val game: () -> PlayedGame,
    private val settings: () -> EmulationUiState,
    /** Turns cheats on in the settings of the game; choosing a cheat means the player wants them. */
    private val enableCheats: () -> Unit,
    /** False while the game counts for hardcore achievements. */
    private val allowed: () -> Boolean
) {
    private val repository = CheatRepository(context)
    private val patches = GamePatchRepository(context)
    private val catalog = RemoteContentCatalogRepository(context)

    private val _installed = MutableStateFlow(GameCheats())
    val installed: StateFlow<GameCheats> = _installed.asStateFlow()
    // Lives here and not in the menu, so a download goes on when the menu is closed.
    private val _packs = MutableStateFlow(CheatPackBrowserState())
    val packs: StateFlow<CheatPackBrowserState> = _packs.asStateFlow()

    /** The list of cheats and the file for the core are changed by one at a time. */
    private val mutex = Mutex()
    private var catalogJob: Job? = null
    private var installJob: Job? = null

    fun clear() {
        _installed.value = GameCheats()
    }

    /** At launch: [metadata] is read already, and [enabled] comes from the launch settings. */
    suspend fun load(metadata: GameMetadata, enabled: Boolean) = mutex.withLock {
        val serial = metadata.serial.orEmpty()
        val config = repository.getGameConfig(gameKeys = lookupKeys(metadata), serial = serial)
        _installed.value = GameCheats(config?.gameKey, config?.blocks.orEmpty())
        if (config != null && enabled) repository.syncActiveCheats(config.gameKey, serial)
    }

    /** Reads the installed cheats again: the cheat manager may have changed them. */
    fun refresh() = refresh(always = false)

    private fun refresh(always: Boolean) {
        scope.launch(Dispatchers.IO) {
            mutex.withLock {
                val game = game()
                val metadata = game.key?.let(EmulatorBridge::getGameMetadata)
                val serial = game.serialOrNull ?: metadata?.serial?.takeIf(String::isNotBlank).orEmpty()
                val keys = linkedSetOf<String>()
                metadata?.let { keys.addAll(lookupKeys(it)) }
                if (serial.isNotBlank()) keys.add(serial)
                val config = repository.getGameConfig(gameKeys = keys.toList(), serial = serial) ?: return@withLock
                val before = _installed.value
                _installed.value = GameCheats(config.gameKey, config.blocks)
                if (settings().enableCheats && (always || _installed.value != before)) syncLocked()
            }
        }
    }

    fun setEnabled(blockIds: Collection<String>, enabled: Boolean) {
        val gameKey = _installed.value.gameKey ?: return
        val ids = blockIds.toSet()
        if (ids.isEmpty()) return
        _installed.update { cheats ->
            cheats.copy(blocks = cheats.blocks.map { if (it.id in ids) it.copy(enabled = enabled) else it })
        }
        // Turning all of them off is not a wish to turn cheats on.
        if (enabled || ids.size < _installed.value.blocks.size) enableCheats()
        scope.launch(Dispatchers.IO) {
            mutex.withLock {
                // Only these are written: the cheat manager works on the same file.
                repository.setBlocksEnabled(gameKey, ids, enabled)
                syncLocked()
            }
        }
    }

    fun setAllEnabled(enabled: Boolean) = setEnabled(_installed.value.blocks.map { it.id }, enabled)

    /** Gives the core the cheats and patches that are on now. */
    suspend fun sync() = mutex.withLock { syncLocked() }

    /** How many patches the core got the last time. */
    @Volatile var activePatchCount: Int = 0
        private set

    private fun syncLocked() {
        val state = settings()
        val serial = game().serialOrNull
        val gameKey = _installed.value.gameKey ?: serial ?: "game"
        // On a picture of 4:3 a wide view would only be narrow.
        val wide = state.widescreenPatches && state.aspectRatio in WIDE_ASPECT_RATIOS
        val gamePatches = if (!wide) GamePatches() else runCatching {
            patches.widescreenPatches(
                serial = serial,
                bigMemory = NativeApp.getCoreOption("ecr_Console_Enable8MBRAM").toBoolean() ||
                    state.perGameCoreOptions["ecr_Console_Enable8MBRAM"].toBoolean(),
                hardcore = !allowed(),
                gameHash = NativeApp::getRunningGameHash
            )
        }.getOrDefault(GamePatches())
        activePatchCount = gamePatches.blocks.size
        NativeApp.applyCoreOption(
            "ecr_GPU_WidescreenHack",
            (state.widescreenPatches && !gamePatches.replacesCoreWidescreen).toString()
        )
        repository.syncActiveCheats(
            gameKey = gameKey,
            serial = serial,
            includeCheats = state.enableCheats && allowed(),
            patchBlocks = gamePatches.blocks
        )
        val file = repository.activeCoreCheatFile(gameKey, serial)
        if (file != null) NativeApp.loadCheats(file.absolutePath) else NativeApp.clearCheats()
    }

    private fun lookupKeys(metadata: GameMetadata): List<String> = listOfNotNull(
        metadata.serial?.trim(),
        metadata.title.trim()
    ).filter(String::isNotBlank).distinct()

    /** Loads the online packs for the running game; [forceRefresh] asks again even if they are known. */
    fun loadPacks(forceRefresh: Boolean = false) {
        val game = game()
        val serial = game.serial.trim()
        val title = game.title.trim().takeIf { game.key != null && it.isNotEmpty() }
        val identityKey = "$serial|${title.orEmpty()}"
        if (catalogJob?.isActive == true || installJob?.isActive == true) return
        val snapshot = _packs.value
        val known = snapshot.identityKey == identityKey &&
            (snapshot.phase == CheatPackBrowserPhase.Content || snapshot.phase == CheatPackBrowserPhase.Empty)
        if (!forceRefresh && known) return
        if (serial.isEmpty() && title == null) {
            _packs.value = CheatPackBrowserState(phase = CheatPackBrowserPhase.Empty, identityKey = identityKey)
            return
        }
        _packs.value = snapshot.beginCatalogLoad(identityKey, serial)
        val gameKey = resolveCheatPackGameKey(serial)
        catalogJob = scope.launch(Dispatchers.IO) {
            // What is installed is recorded on disk, so the marks survive a restart.
            val installedIds = gameKey
                ?.let { key -> runCatching { repository.getInstalledCheatPackIds(repository.storedGameKey(key)) }.getOrNull() }
                .orEmpty()
            val entries = runCatching { catalog.loadCheatCatalog(forceRefresh) }.getOrNull()?.entries.orEmpty()
            val selection = if (entries.isEmpty()) null else runCatching {
                selectInGameCheatPacks(entries = entries, serial = serial, gameTitle = title.orEmpty())
            }.getOrNull()
            _packs.update { current ->
                if (current.identityKey != identityKey) current
                else current.applyCatalogSelection(selection).copy(installedPackIds = current.installedPackIds + installedIds)
            }
        }
    }

    /** Adds a pack to the cheats of the game: enabled ones stay enabled, new ones start disabled. */
    fun installPack(pack: RemoteCheatPack) {
        if (installJob?.isActive == true) return
        val gameKey = resolveCheatPackGameKey(game().serial)
        if (gameKey == null) {
            _packs.update { it.failPackInstall(pack.id) }
            return
        }
        _packs.update { it.startPackInstall(pack.id) }
        installJob = scope.launch(Dispatchers.IO) {
            val blocks = runCatching {
                val contents = catalog.downloadCheatText(pack)
                mutex.withLock {
                    repository.importCheatFile(
                        gameKey = repository.storedGameKey(gameKey),
                        contents = contents,
                        enableAllByDefault = false,
                        mergeWithExisting = true,
                        installedPack = InstalledCheatPack(
                            id = pack.id,
                            title = pack.title,
                            crc = pack.crc,
                            blockCount = pack.blockCount
                        )
                    )
                }
            }.getOrDefault(0)
            if (blocks > 0) finishInstall(pack.id) else _packs.update { it.failPackInstall(pack.id) }
        }
    }

    /** A file chosen by the player replaces the cheats of the game; all of it starts disabled. */
    fun importFile(contents: String, fallbackName: String?) {
        if (installJob?.isActive == true) return
        val gameKey = resolveCheatPackGameKey(serial = game().serial, fallbackName = fallbackName)
            ?: "cheat_${System.currentTimeMillis()}"
        _packs.update { it.startImport() }
        installJob = scope.launch(Dispatchers.IO) {
            val blocks = if (contents.isBlank()) 0 else runCatching {
                mutex.withLock {
                    repository.importCheatFile(repository.storedGameKey(gameKey), contents, enableAllByDefault = false)
                }
            }.getOrDefault(0)
            if (blocks > 0) finishInstall(null) else _packs.update { it.failImport() }
        }
    }

    private fun finishInstall(packId: String?) {
        _packs.update { it.finishInstall(packId) }
        enableCheats()
        // The same cheats again may have been off until now.
        refresh(always = true)
    }
}
