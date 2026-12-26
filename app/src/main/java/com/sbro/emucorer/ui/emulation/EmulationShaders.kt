// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import android.content.Context
import android.net.Uri
import android.util.Log
import com.sbro.emucorer.core.EmulatorBridge
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.PerGameSettings
import com.sbro.emucorer.data.RetroArchShaderRepository
import com.sbro.emucorer.data.ShaderPackInstallProgress
import com.sbro.emucorer.data.ShaderPackInstallStage
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock

/** The Shaders tab of the game menu: the presets on the device, the pack download and the choice for this game. */
internal class EmulationShaders(
    context: Context,
    private val preferences: AppPreferences,
    private val scope: CoroutineScope,
    /** Whether a game runs, whose own settings can be changed. */
    private val hasGame: () -> Boolean,
    private val profile: () -> PerGameSettings?,
    private val saveToProfile: suspend (ShaderChainUpdate) -> Unit
) {
    private val repository = RetroArchShaderRepository(context)
    private val _state = MutableStateFlow(ShaderBrowserState())
    val state: StateFlow<ShaderBrowserState> = _state.asStateFlow()
    private val selectionMutex = Mutex()
    private var scanJob: Job? = null
    private var installJob: Job? = null

    /** Shows what is chosen now, and looks for presets if that wasn't done yet. */
    fun refresh() {
        if (scanJob?.isActive == true || installJob?.isActive == true) return
        val scan = !_state.value.scanned
        _state.update { it.copy(loading = scan, message = null) }
        scanJob = scope.launch(Dispatchers.IO) {
            refreshSelection()
            if (scan) scanPresets() else _state.update { it.copy(loading = false) }
        }
    }

    suspend fun refreshSelection() {
        val selection = loadSelection()
        _state.update { it.copy(selection = selection) }
    }

    private suspend fun loadSelection(): ShaderChainSelection {
        val settings = preferences.settingsSnapshot.first()
        return resolveShaderChainSelection(
            globalEnabled = settings.shaderChainEnabled,
            globalPreset = settings.shaderChainPreset,
            profile = profile()
        )
    }

    private fun scanPresets() {
        val presets = runCatching { repository.listPresets() }
        val installed = runCatching { repository.hasInstalledPack() }.getOrDefault(false)
        _state.update {
            it.copy(
                loading = false,
                presets = presets.getOrDefault(emptyList()),
                installed = installed,
                scanned = presets.isSuccess
            )
        }
    }

    fun downloadOfficialPack() = install(ShaderPackInstallStage.DOWNLOADING) {
        repository.downloadOfficialPack { progress -> _state.update { it.copy(progress = progress) } }
    }

    fun importPack(uri: Uri) = install(ShaderPackInstallStage.INSTALLING) { repository.importArchive(uri) }

    private fun install(stage: ShaderPackInstallStage, action: () -> Result<Int>) {
        if (installJob?.isActive == true || _state.value.busy) return
        _state.update { it.copy(busy = true, progress = ShaderPackInstallProgress(stage), message = null) }
        val scan = scanJob
        installJob = scope.launch(Dispatchers.IO) {
            // A scan of the presets from before the installation must not finish after it.
            scan?.join()
            val succeeded = action().onFailure { Log.w("EmulationShaders", "Could not install the shader pack", it) }.isSuccess
            scanPresets()
            refreshSelection()
            _state.update {
                it.copy(
                    busy = false,
                    progress = null,
                    message = if (succeeded) ShaderPackMessage.Installed else ShaderPackMessage.Failed
                )
            }
        }
    }

    /** Chooses a preset for the running game only. */
    fun select(path: String) {
        val preset = path.trim()
        apply(if (preset.isEmpty()) ShaderChainUpdate.GameDisabled else ShaderChainUpdate.gameEnabled(preset))
    }

    fun useGlobal() = apply(ShaderChainUpdate.InheritGlobal)

    /** Turning shaders off keeps the preset, so turning them on brings it back. */
    fun setEnabled(enabled: Boolean) {
        val selection = _state.value.selection
        val hasGamePreset = selection.gamePreset.isNotEmpty()
        val hasGlobalPreset = selection.globalPreset.isNotEmpty()
        apply(
            when {
                !enabled -> ShaderChainUpdate(false, if (hasGame()) selection.gamePreset else selection.globalPreset)
                selection.usesGameProfile && hasGamePreset -> ShaderChainUpdate.gameEnabled(selection.gamePreset)
                hasGlobalPreset && selection.globalEnabled -> ShaderChainUpdate.InheritGlobal
                hasGlobalPreset -> ShaderChainUpdate.gameEnabled(selection.globalPreset)
                hasGamePreset -> ShaderChainUpdate.gameEnabled(selection.gamePreset)
                else -> return
            }
        )
    }

    private fun apply(update: ShaderChainUpdate) {
        if (hasGame()) {
            // Shown at once; the file and the core follow.
            _state.update {
                it.copy(
                    selection = it.selection.copy(overrideEnabled = update.overrideEnabled, profilePreset = update.preset.trim()),
                    message = null
                )
            }
        }
        scope.launch(Dispatchers.IO) {
            selectionMutex.withLock {
                runCatching {
                    if (hasGame()) {
                        // Following the app needs no profile: don't make one only for that.
                        if (profile() != null || update.overrideEnabled != null) saveToProfile(update)
                        // A game that turned shaders on turns on the switch of the app too, unless
                        // the player chose a preset there and switched it off.
                        val global = preferences.settingsSnapshot.first()
                        if (update.overrideEnabled == true && !global.shaderChainEnabled && global.shaderChainPreset.isBlank()) {
                            preferences.setShaderChain(enabled = true, preset = "")
                        }
                    } else {
                        when (update.overrideEnabled) {
                            null -> Unit
                            true -> preferences.setShaderChain(true, update.preset)
                            false -> preferences.setShaderChain(false, update.preset)
                        }
                    }
                    val selection = loadSelection()
                    _state.update { it.copy(selection = selection, message = null) }
                    // The preset first: with the switch first the core would load the one from before.
                    EmulatorBridge.setSetting("EmuCore/GS", "ShaderChainPreset", selection.effectivePreset)
                    EmulatorBridge.setSetting(
                        "EmuCore/GS", "ShaderChainEnabled", selection.effectiveEnabled.toString()
                    )
                }.onFailure { Log.w("EmulationShaders", "Could not apply the shader", it) }
            }
        }
    }
}
