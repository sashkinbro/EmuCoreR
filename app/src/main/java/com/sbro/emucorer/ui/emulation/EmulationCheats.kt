package com.sbro.emucorer.ui.emulation

import android.content.Context
import com.sbro.emucorer.core.EmulatorBridge
import com.sbro.emucorer.core.GameMetadata
import com.sbro.emucorer.core.NativeApp
import com.sbro.emucorer.data.CheatBlock
import com.sbro.emucorer.data.CheatRepository
import com.sbro.emucorer.data.GamePatchRepository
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
import java.util.Locale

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
        val crc = metadata.serialWithCrc.extractCrc()
        val config = repository.getGameConfig(gameKeys = lookupKeys(metadata), serial = serial, crc = crc)
        _installed.value = GameCheats(config?.gameKey, config?.blocks.orEmpty())
        if (config != null && enabled) repository.syncActiveCheats(config.gameKey, serial, crc)
    }

    /** Reads the installed cheats again: the cheat manager may have changed them. */
    fun refresh() = refresh(always = false)

    private fun refresh(always: Boolean) {
        scope.launch(Dispatchers.IO) {
            mutex.withLock {
                val game = game()
                val metadata = game.key?.let(EmulatorBridge::getGameMetadata)
                val serial = game.serialOrNull ?: metadata?.serial?.takeIf(String::isNotBlank).orEmpty()
                val crc = game.crcOrNull ?: metadata?.serialWithCrc.extractCrc().orEmpty()
                val keys = linkedSetOf<String>()
                metadata?.let { keys.addAll(lookupKeys(it)) }
                if (serial.isNotBlank() && crc.isNotBlank()) keys.add("${serial}_$crc")
                if (crc.isNotBlank()) keys.add(crc)
                if (serial.isNotBlank()) keys.add(serial)
                val config = repository.getGameConfig(
                    gameKeys = keys.toList(),
                    serial = serial,
                    crc = crc.takeIf(String::isNotBlank)
                ) ?: return@withLock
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

    fun userPatchCount(): Int =
        runCatching { patches.countUserPatches(serial = game().serialOrNull, crc = game().crcOrNull) }.getOrDefault(0)

    private fun syncLocked() {
        val state = settings()
        val serial = game().serialOrNull
        val crc = game().crcOrNull
        val gameKey = _installed.value.gameKey ?: serial ?: crc ?: "game"
        val directives = patches.resolveDirectives(serial = serial, crc = crc, widescreen = state.widescreenPatches)
        if (directives.disableWidescreenHack) NativeApp.applyCoreOption("ecr_GPU_WidescreenHack", "false")
        if (directives.aspectRatioOverride?.equals("16:9", ignoreCase = true) == true) {
            NativeApp.applyCoreOption("ecr_Display_AspectRatio", "16:9")
        }
        repository.syncActiveCheats(
            gameKey = gameKey,
            serial = serial,
            crc = crc,
            includeCheats = state.enableCheats && allowed(),
            patchBlocks = patches.buildPatchBlocks(serial = serial, crc = crc, widescreen = state.widescreenPatches)
        )
        val file = repository.activeCoreCheatFile(gameKey, serial, crc)
        if (file != null) NativeApp.loadCheats(file.absolutePath) else NativeApp.clearCheats()
    }

    private fun lookupKeys(metadata: GameMetadata): List<String> = listOfNotNull(
        metadata.serialWithCrc?.trim(),
        metadata.serialWithCrc.extractSerialAndCrcKey(),
        metadata.serialWithCrc.extractCrc(),
        metadata.serial?.trim(),
        metadata.title.trim()
    ).filter(String::isNotBlank).distinct()

    /** Loads the online packs for the running game; [forceRefresh] asks again even if they are known. */
    fun loadPacks(forceRefresh: Boolean = false) {
        val game = game()
        val serial = game.serial.trim()
        val crc = game.crc.trim().uppercase(Locale.US)
        val title = game.title.trim().takeIf { game.key != null && it.isNotEmpty() }
        val identityKey = "$serial|$crc|${title.orEmpty()}"
        if (catalogJob?.isActive == true || installJob?.isActive == true) return
        val snapshot = _packs.value
        val known = snapshot.identityKey == identityKey &&
            (snapshot.phase == CheatPackBrowserPhase.Content || snapshot.phase == CheatPackBrowserPhase.Empty)
        if (!forceRefresh && known) return
        if (serial.isEmpty() && crc.isEmpty() && title == null) {
            _packs.value = CheatPackBrowserState(phase = CheatPackBrowserPhase.Empty, identityKey = identityKey)
            return
        }
        _packs.value = snapshot.beginCatalogLoad(identityKey, serial, crc)
        val gameKey = resolveCheatPackGameKey(serial, crc)
        catalogJob = scope.launch(Dispatchers.IO) {
            // What is installed is recorded on disk, so the marks survive a restart.
            val installedIds = gameKey
                ?.let { key -> runCatching { repository.getInstalledCheatPackIds(key) }.getOrNull() }
                .orEmpty()
            val entries = runCatching { catalog.loadCheatCatalog(forceRefresh) }.getOrNull()?.entries.orEmpty()
            val selection = if (entries.isEmpty()) null else runCatching {
                selectInGameCheatPacks(entries = entries, serial = serial, crc = crc, gameTitle = title.orEmpty())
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
        val gameKey = resolveCheatPackGameKey(game().serial.trim(), game().crc.trim().uppercase(Locale.US))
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
                        gameKey = gameKey,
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
        val gameKey = resolveCheatPackGameKey(serial = game().serial, crc = game().crc, fallbackName = fallbackName)
            ?: "cheat_${System.currentTimeMillis()}"
        _packs.update { it.startImport() }
        installJob = scope.launch(Dispatchers.IO) {
            val blocks = if (contents.isBlank()) 0 else runCatching {
                mutex.withLock {
                    repository.importCheatFile(gameKey = gameKey, contents = contents, enableAllByDefault = false)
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

private val CRC_TEXT = Regex("[0-9A-Fa-f]{8}")
private val LAST_CRC = Regex("([0-9A-Fa-f]{8})(?!.*[0-9A-Fa-f]{8})")
private val CRC_SUFFIX = Regex("_[0-9A-Fa-f]{8}$")

internal fun String?.extractCrc(): String? {
    val raw = this?.trim()?.takeIf(String::isNotEmpty) ?: return null
    val inBrackets = raw.substringAfter('(', "").substringBefore(')').trim()
    if (inBrackets.matches(CRC_TEXT)) return inBrackets.uppercase()
    return LAST_CRC.find(raw)?.groupValues?.get(1)?.uppercase()
}

private fun String?.extractSerialAndCrcKey(): String? {
    val raw = this?.trim()?.takeIf(String::isNotEmpty) ?: return null
    val crc = raw.extractCrc() ?: return null
    val serial = raw.substringBefore('(').replace(CRC_SUFFIX, "").trim()
    return if (serial.isBlank()) null else "${serial}_$crc"
}
