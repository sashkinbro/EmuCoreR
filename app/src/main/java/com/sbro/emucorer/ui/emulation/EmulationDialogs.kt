// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.ExitToApp
import androidx.compose.material.icons.rounded.Save
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.Stable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.lifecycle.viewmodel.compose.viewModel
import com.sbro.emucorer.R
import com.sbro.emucorer.core.KeyboardMouseManager
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.ui.common.AppAlertDialog as AlertDialog
import com.sbro.emucorer.ui.common.rememberDebouncedClick
import com.sbro.emucorer.ui.settings.KeyboardMouseSettingsDialog
import com.sbro.emucorer.ui.theme.neon.neonShape
import com.sbro.emucorer.ui.theme.style.TextButton

internal enum class EmulationDialog { Exit, Save, Load, LoadAutomatic, GamepadMapping, KeyboardMouse, Guide }

/** The button of a gamepad the player is choosing now. */
internal data class ListeningFor(val padIndex: Int, val actionId: String)

/** Which dialog is over the game; at most one, and over the gamepad one the wait for a button. */
@Stable
internal class EmulationDialogs {
    var open by mutableStateOf<EmulationDialog?>(null)
    var listening by mutableStateOf<ListeningFor?>(null)

    /** The player whose buttons the gamepad dialog shows; it opens where it was left. */
    var mappedPad by mutableIntStateOf(0)

    val anyOpen: Boolean get() = open != null || listening != null

    fun close() {
        open = null
    }

    /** Closes the topmost dialog; false if there was none. */
    fun back(): Boolean = when {
        listening != null -> {
            listening = null
            true
        }
        open != null -> {
            open = null
            true
        }
        else -> false
    }
}

@Composable
internal fun EmulationDialogsHost(
    dialogs: EmulationDialogs,
    viewModel: EmulationViewModel,
    state: EmulationUiState,
    preferences: AppPreferences,
    gamePath: String?,
    onExit: () -> Unit
) {
    if (state.runtimeFailure != null) {
        RuntimeFailureDialog(state.runtimeFailure, onExit = onExit)
        return
    }
    val close = rememberDebouncedClick(onClick = dialogs::close)
    when (dialogs.open) {
        EmulationDialog.Exit -> ExitDialog(onConfirm = onExit, onDismiss = close)

        EmulationDialog.Save -> SlotDialog(
            title = stringResource(R.string.emulation_quick_save_confirm_title),
            text = stringResource(R.string.emulation_quick_save_confirm_desc, state.currentSlot),
            action = stringResource(R.string.emulation_quick_save),
            onConfirm = {
                dialogs.close()
                viewModel.quickSave()
            },
            onDismiss = close
        )

        EmulationDialog.Load -> LoadDialog(state.currentSlot, onDismiss = close) {
            dialogs.close()
            viewModel.quickLoad()
        }

        EmulationDialog.LoadAutomatic -> LoadDialog(AUTO_SAVE_SLOT, onDismiss = close) {
            dialogs.close()
            viewModel.loadAutoSave()
        }

        EmulationDialog.GamepadMapping -> GamepadMappingDialog(dialogs, viewModel.settings, state, preferences)

        EmulationDialog.KeyboardMouse -> {
            val ofGame by viewModel.keyboardMouseOverride.collectAsState()
            val ofApp by KeyboardMouseManager.globalSettings.collectAsState()
            KeyboardMouseSettingsDialog(
                settings = ofGame ?: ofApp,
                onSettingsChange = viewModel.settings::setKeyboardMouse,
                onUseGlobal = if (ofGame != null) {
                    { viewModel.settings.setKeyboardMouse(null) }
                } else {
                    null
                },
                onDismiss = dialogs::close
            )
        }

        EmulationDialog.Guide -> GuideReader(
            gameKey = remember { viewModel.guideKey(gamePath) },
            gameTitle = state.currentGameTitle,
            onClose = dialogs::close
        )

        null -> Unit
    }
    dialogs.listening?.let { ListeningDialog(it, dialogs, viewModel.settings, state, preferences) }
}

@Composable
private fun ExitDialog(onConfirm: () -> Unit, onDismiss: () -> Unit) {
    AlertDialog(
        onDismissRequest = onDismiss,
        icon = {
            Icon(
                imageVector = Icons.AutoMirrored.Rounded.ExitToApp,
                contentDescription = null,
                tint = MaterialTheme.colorScheme.error
            )
        },
        title = {
            Text(
                text = stringResource(R.string.emulation_exit_confirm),
                style = MaterialTheme.typography.titleLarge
            )
        },
        text = {
            Text(
                text = stringResource(R.string.emulation_exit_confirm_desc),
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant
            )
        },
        confirmButton = {
            TextButton(onClick = onConfirm) {
                Text(
                    text = stringResource(R.string.yes),
                    color = MaterialTheme.colorScheme.error
                )
            }
        },
        dismissButton = {
            TextButton(onClick = onDismiss) {
                Text(stringResource(R.string.no))
            }
        }
    )
}

@Composable
private fun LoadDialog(slot: Int, onDismiss: () -> Unit, onConfirm: () -> Unit) = SlotDialog(
    title = stringResource(R.string.emulation_quick_load_confirm_title),
    text = stringResource(R.string.emulation_quick_load_confirm_desc, slot),
    action = stringResource(R.string.save_manager_load_action),
    onConfirm = onConfirm,
    onDismiss = onDismiss
)

@Composable
private fun SlotDialog(title: String, text: String, action: String, onConfirm: () -> Unit, onDismiss: () -> Unit) {
    AlertDialog(
        onDismissRequest = onDismiss,
        containerColor = MaterialTheme.colorScheme.surface,
        shape = neonShape(24.dp),
        title = { Text(title, style = MaterialTheme.typography.titleLarge) },
        text = {
            Text(
                text,
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant
            )
        },
        confirmButton = { TextButton(onClick = rememberDebouncedClick(onClick = onConfirm)) { Text(action) } },
        dismissButton = { TextButton(onClick = onDismiss) { Text(stringResource(R.string.no)) } }
    )
}
