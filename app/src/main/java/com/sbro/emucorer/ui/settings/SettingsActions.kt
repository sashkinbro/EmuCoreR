// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import android.net.Uri
import android.widget.Toast
import androidx.activity.compose.ManagedActivityResultLauncher
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.runtime.Composable
import androidx.compose.runtime.Stable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalResources
import androidx.lifecycle.viewmodel.compose.viewModel
import com.sbro.emucorer.EmuCoreRApp
import com.sbro.emucorer.R
import com.sbro.emucorer.core.LocalTvUiEnvironment
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.CheatRepository
import com.sbro.emucorer.data.PerGameSettingsRepository
import com.sbro.emucorer.data.SettingsBackupRepository
import com.sbro.emucorer.data.UiSoundKind
import com.sbro.emucorer.ui.common.TvStoragePickerHost
import com.sbro.emucorer.ui.common.TvStorageRequest
import com.sbro.emucorer.ui.common.rememberDebouncedClick
import com.sbro.emucorer.ui.common.safeLaunch
import com.sbro.emucorer.ui.common.showNoDocumentPickerMessage
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

/** What the tabs ask the screen around them for. The places that don't exist everywhere can be null. */
@Stable
internal class SettingsActions(
    val chooseBios: () -> Unit,
    val addGameFolder: () -> Unit,
    val chooseDataLocation: () -> Unit,
    val pickBackground: () -> Unit,
    val pickSideArtwork: () -> Unit,
    val pickFont: () -> Unit,
    val pickSound: (UiSoundKind) -> Unit,
    val pickShaderPack: () -> Unit,
    val editCoverUrl: () -> Unit,
    val editPatchUrl: () -> Unit,
    val clearCovers: () -> Unit,
    val resetCovers: () -> Unit,
    val exportBackup: () -> Unit,
    val importBackup: () -> Unit,
    val openCloudBackup: () -> Unit,
    val bindGamepad: (padIndex: Int, actionId: String) -> Unit,
    val assignGamepads: () -> Unit,
    val openLanguages: () -> Unit,
    val openMemoryCards: (() -> Unit)?,
    val editControls: (() -> Unit)?,
    val openFiles: (() -> Unit)?,
    val openThemes: (() -> Unit)?,
    val createTouchControl: (() -> Unit)?,
    val openPro: () -> Unit
)

/** The files and folders the settings ask the system for. */
@Stable
internal class SettingsPickers(
    val bios: () -> Unit,
    val gameFolder: () -> Unit,
    val background: () -> Unit,
    val sideArtwork: () -> Unit,
    val font: () -> Unit,
    val sound: (UiSoundKind) -> Unit,
    val shaderPack: () -> Unit,
    val backupTarget: () -> Unit,
    val backupSource: () -> Unit
)

@Composable
internal fun rememberSettingsPickers(viewModel: SettingsViewModel, dialogs: SettingsDialogs): SettingsPickers {
    val context = LocalContext.current
    val television = LocalTvUiEnvironment.current.enabled
    val bios = folderPicker(viewModel::setBiosPath)
    val games = folderPicker(viewModel::setGamePath)
    val background = filePicker(viewModel::installHomeBackground)
    val sideArtwork = filePicker(viewModel::installEmulationSideArtwork)
    val font = filePicker(viewModel::installCustomFont)
    val shaderPack = filePicker(viewModel::importShaderPack)
    // The app may be recreated while the file is being chosen.
    var soundKind by rememberSaveable { mutableStateOf<String?>(null) }
    val sound = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        val kind = UiSoundKind.fromId(soundKind)
        soundKind = null
        if (uri != null && kind != null) viewModel.installUiSound(kind, uri)
    }
    var tvRequest by remember { mutableStateOf<TvStorageRequest?>(null) }
    TvStoragePickerHost(
        request = tvRequest,
        onDismiss = { tvRequest = null },
        onBiosSelected = viewModel::setBiosPath,
        onGameFolderSelected = viewModel::setGamePath
    )

    val resources = LocalResources.current
    val backups = remember(context) {
        SettingsBackupRepository(
            context = context,
            preferences = AppPreferences(context),
            perGameSettingsRepository = PerGameSettingsRepository(context),
            cheatRepository = CheatRepository(context)
        )
    }
    fun runBackup(success: Int, failure: Int, work: suspend () -> Boolean) {
        val texts = resources.getString(success) to resources.getString(failure)
        val app = context.applicationContext as EmuCoreRApp
        // Leaving the settings must not stop it halfway.
        app.applicationScope.launch {
            val done = work()
            withContext(Dispatchers.Main) {
                Toast.makeText(app, if (done) texts.first else texts.second, Toast.LENGTH_SHORT).show()
            }
        }
    }
    val exporter = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/zip")) { uri ->
        if (uri != null) runBackup(R.string.settings_backup_export_success, R.string.settings_backup_export_failed) {
            backups.backup(destination = uri, includeSaveStates = dialogs.includeSaveStates)
        }
    }
    val importer = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) runBackup(R.string.settings_backup_restore_success, R.string.settings_backup_restore_failed) {
            backups.restore(uri)
        }
    }

    val chooseBios = rememberDebouncedClick(onClick = {
        if (television) tvRequest = TvStorageRequest.BIOS_FOLDER
        else bios.safeLaunch(null) { context.showNoDocumentPickerMessage() }
    })
    val chooseGames = rememberDebouncedClick(onClick = {
        if (television) tvRequest = TvStorageRequest.GAME_FOLDER
        else games.safeLaunch(null) { context.showNoDocumentPickerMessage() }
    })
    return remember(viewModel, dialogs, television, context) {
        fun open(launcher: ManagedActivityResultLauncher<Array<String>, Uri?>, vararg types: String) =
            launcher.safeLaunch(arrayOf(*types)) { context.showNoDocumentPickerMessage() }
        SettingsPickers(
            bios = chooseBios,
            gameFolder = chooseGames,
            background = { open(background, "image/*", "video/*") },
            sideArtwork = { open(sideArtwork, "image/*") },
            font = {
                open(
                    font,
                    "font/ttf",
                    "font/otf",
                    "application/x-font-ttf",
                    "application/x-font-opentype",
                    "application/vnd.ms-opentype",
                    "application/octet-stream"
                )
            },
            sound = { kind ->
                soundKind = kind.id
                open(sound, "audio/*", "application/ogg")
            },
            shaderPack = { open(shaderPack, "application/zip", "application/octet-stream") },
            backupTarget = {
                exporter.safeLaunch("emucorer-settings-backup.zip") { context.showNoDocumentPickerMessage() }
            },
            backupSource = { open(importer, "application/zip", "*/*") }
        )
    }
}

@Composable
private fun filePicker(onPicked: (Uri) -> Unit): ManagedActivityResultLauncher<Array<String>, Uri?> =
    rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri -> uri?.let(onPicked) }

@Composable
private fun folderPicker(onPicked: (Uri) -> Unit): ManagedActivityResultLauncher<Uri?, Uri?> =
    rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri -> uri?.let(onPicked) }
