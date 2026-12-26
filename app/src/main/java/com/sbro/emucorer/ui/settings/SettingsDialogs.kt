// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import com.sbro.emucorer.ui.common.tvFocusFrame
import android.content.ClipData
import android.widget.Toast
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.focusable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.DeleteOutline
import androidx.compose.material.icons.rounded.Save
import androidx.compose.material.icons.rounded.SaveAs
import androidx.compose.material.icons.rounded.WarningAmber
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.Stable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.listSaver
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.input.key.onPreviewKeyEvent
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalResources
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.lifecycle.viewmodel.compose.viewModel
import com.sbro.emucorer.R
import com.sbro.emucorer.core.DocumentPathResolver
import com.sbro.emucorer.core.EmulatorStorage
import com.sbro.emucorer.core.GamepadManager
import com.sbro.emucorer.data.CoverArtRepository
import com.sbro.emucorer.ui.common.AppAlertDialog as AlertDialog
import com.sbro.emucorer.ui.common.DestructiveConfirmDialog
import com.sbro.emucorer.ui.common.EmulatorDataLocationDialog
import com.sbro.emucorer.ui.common.SettingsStyledDialog
import com.sbro.emucorer.ui.common.gamepadActionLabel
import com.sbro.emucorer.ui.common.gamepadFocusableCard
import com.sbro.emucorer.ui.common.gamepadPlayerLabel
import com.sbro.emucorer.ui.profile.CloudProfilesDialog
import com.sbro.emucorer.ui.theme.neon.neonShape
import com.sbro.emucorer.ui.theme.style.Button
import com.sbro.emucorer.ui.theme.style.Surface
import com.sbro.emucorer.ui.theme.style.Switch
import com.sbro.emucorer.ui.theme.style.TextButton
import kotlinx.coroutines.launch

/** Opened from the settings, one at a time. */
internal enum class SettingsDialog {
    Bios, DataLocation, CoverUrl, PatchUrl, ClearCovers, ResetCovers, ExportBackup, CloudBackup, GamepadAssignment, ResetAll
}

/** The player and the action that wait for a button of the gamepad. */
internal data class PendingBinding(val padIndex: Int, val actionId: String)

@Stable
internal class SettingsDialogs(open: SettingsDialog? = null, includeSaveStates: Boolean = false) {
    var open by mutableStateOf(open)
    var binding by mutableStateOf<PendingBinding?>(null)

    /** Still needed when the file for the backup has been chosen, so it lives longer than its dialog. */
    var includeSaveStates by mutableStateOf(includeSaveStates)

    fun close() {
        open = null
    }

    companion object {
        val Saver = listSaver<SettingsDialogs, Any?>(
            save = { listOf(it.open?.name, it.includeSaveStates) },
            restore = { SettingsDialogs((it[0] as String?)?.let(SettingsDialog::valueOf), it[1] as Boolean) }
        )
    }
}

@Composable
internal fun SettingsDialogsHost(
    dialogs: SettingsDialogs,
    state: SettingsUiState,
    viewModel: SettingsViewModel,
    onChooseBios: () -> Unit,
    onExportBackup: () -> Unit
) {
    val close = dialogs::close
    when (dialogs.open) {
        SettingsDialog.Bios -> BiosDialog(state.biosPath, onChooseBios, close)
        SettingsDialog.DataLocation -> EmulatorDataLocationDialog(
            selectedLocation = EmulatorStorage.selectedStandardLocation(state.emulatorDataPath, state.sdCardDataPath),
            sdCardAvailable = state.sdCardDataPath != null,
            onSelect = { location ->
                close()
                viewModel.setEmulatorDataLocation(location)
            },
            onDismiss = close
        )
        SettingsDialog.CoverUrl -> CoverUrlDialog(state.coverDownloadBaseUrl, viewModel, close)
        SettingsDialog.PatchUrl -> PatchUrlDialog(state.patchDatabaseCustomUrl, viewModel, close)
        SettingsDialog.ClearCovers -> ClearCoversDialog(viewModel, close)
        SettingsDialog.ResetCovers -> ResetCoversDialog(viewModel, close)
        SettingsDialog.ExportBackup ->
            BackupExportDialog(dialogs.includeSaveStates, { dialogs.includeSaveStates = it }, onExportBackup, close)
        SettingsDialog.CloudBackup -> CloudProfilesDialog(onDismiss = close, firebaseAvailable = false, initialDrive = true)
        SettingsDialog.GamepadAssignment -> {
            val assignments by GamepadManager.gamepadDeviceAssignmentsState.collectAsState()
            val ignored by GamepadManager.ignoredGamepadDevicesState.collectAsState()
            GamepadAssignmentDialog(
                assignments = assignments,
                ignoredDevices = ignored,
                onAssign = viewModel::setGamepadDeviceAssignment,
                onIgnore = viewModel::setGamepadDeviceIgnored,
                onReset = viewModel::resetGamepadDeviceAssignments,
                onDismiss = close
            )
        }
        SettingsDialog.ResetAll -> ResetAllDialog(viewModel, close)
        null -> Unit
    }
    if (state.showMediatekCompatibilityNotice) MediatekNotice(viewModel)

    val binding = dialogs.binding
    DisposableEffect(binding) {
        if (binding != null) {
            GamepadManager.startBindingCapture(binding.padIndex) { keyCode ->
                viewModel.setGamepadBinding(binding.padIndex, binding.actionId, keyCode)
                dialogs.binding = null
            }
        }
        onDispose { GamepadManager.cancelBindingCapture() }
    }
    if (binding != null) BindingDialog(binding.padIndex, binding.actionId) { dialogs.binding = null }
}

@Composable
private fun MediatekNotice(viewModel: SettingsViewModel) {
    AlertDialog(
        onDismissRequest = viewModel::dismissMediatekCompatibilityNotice,
        icon = {
            Icon(
                imageVector = Icons.Rounded.WarningAmber,
                contentDescription = null,
                tint = MaterialTheme.colorScheme.tertiary
            )
        },
        title = {
            Text(stringResource(R.string.settings_mediatek_notice_title))
        },
        text = {
            Text(stringResource(R.string.settings_mediatek_notice_message))
        },
        confirmButton = {
            TextButton(onClick = viewModel::dismissMediatekCompatibilityNotice) {
                Text(stringResource(android.R.string.ok))
            }
        }
    )
}

@Composable
private fun ResetAllDialog(viewModel: SettingsViewModel, onDismiss: () -> Unit) {
    DestructiveConfirmDialog(
        title = stringResource(R.string.settings_reset_all_title),
        message = stringResource(R.string.settings_reset_all_confirm),
        confirmLabel = stringResource(R.string.settings_reset_all_confirm_button),
        onConfirm = {
            onDismiss()
            viewModel.resetAllSettings()
        },
        onDismissRequest = onDismiss
    )
}

@Composable
private fun ClearCoversDialog(viewModel: SettingsViewModel, onDismiss: () -> Unit) {
    val context = LocalContext.current
    val resources = LocalResources.current
    AlertDialog(
        onDismissRequest = onDismiss,
        icon = {
            Icon(
                imageVector = Icons.Rounded.DeleteOutline,
                contentDescription = null,
                tint = MaterialTheme.colorScheme.primary
            )
        },
        title = { Text(stringResource(R.string.settings_clear_cover_cache_confirm_title)) },
        text = { Text(stringResource(R.string.settings_clear_cover_cache_confirm_body)) },
        confirmButton = {
            TextButton(
                onClick = {
                    onDismiss()
                    viewModel.clearCoverCache { result ->
                        Toast.makeText(
                            context,
                            resources.getString(
                                if (result.fullyCleared) {
                                    R.string.settings_clear_cover_cache_success
                                } else {
                                    R.string.settings_clear_cover_cache_partial
                                }
                            ),
                            Toast.LENGTH_SHORT
                        ).show()
                    }
                }
            ) {
                Text(stringResource(R.string.settings_clear_cover_cache_action))
            }
        },
        dismissButton = {
            TextButton(onClick = onDismiss) {
                Text(stringResource(android.R.string.cancel))
            }
        }
    )
}

@Composable
private fun ResetCoversDialog(viewModel: SettingsViewModel, onDismiss: () -> Unit) {
    val context = LocalContext.current
    val resources = LocalResources.current
    AlertDialog(
        onDismissRequest = onDismiss,
        icon = {
            Icon(
                imageVector = Icons.Rounded.DeleteOutline,
                contentDescription = null,
                tint = MaterialTheme.colorScheme.primary
            )
        },
        title = { Text(stringResource(R.string.settings_reset_custom_covers_confirm_title)) },
        text = { Text(stringResource(R.string.settings_reset_custom_covers_confirm_body)) },
        confirmButton = {
            TextButton(
                onClick = {
                    onDismiss()
                    viewModel.resetCustomCovers { result ->
                        Toast.makeText(
                            context,
                            resources.getString(
                                if (result) {
                                    R.string.settings_reset_custom_covers_success
                                } else {
                                    R.string.settings_reset_custom_covers_partial
                                }
                            ),
                            Toast.LENGTH_SHORT
                        ).show()
                    }
                }
            ) {
                Text(stringResource(R.string.settings_reset_custom_covers_action))
            }
        },
        dismissButton = {
            TextButton(onClick = onDismiss) {
                Text(stringResource(android.R.string.cancel))
            }
        }
    )
}

@Composable
private fun BackupExportDialog(
    includeSaveStates: Boolean,
    onIncludeSaveStates: (Boolean) -> Unit,
    onExport: () -> Unit,
    onDismiss: () -> Unit
) {
    SettingsStyledDialog(
        title = stringResource(R.string.settings_backup_export_title),
        eyebrow = stringResource(R.string.settings_backup_section_title),
        icon = Icons.Rounded.Save,
        onDismissRequest = onDismiss,
    ) {
        Text(
            text = stringResource(R.string.settings_backup_export_desc),
            style = MaterialTheme.typography.bodyLarge,
            color = MaterialTheme.colorScheme.onSurfaceVariant
        )
        Surface(
            modifier = Modifier
                .fillMaxWidth()
                .tvFocusFrame(neonShape(18.dp))
                .clickable {
                    onIncludeSaveStates(!includeSaveStates)
                },
            shape = neonShape(18.dp),
            color = MaterialTheme.colorScheme.primaryContainer.copy(alpha = 0.26f),
            border = BorderStroke(
                1.dp,
                MaterialTheme.colorScheme.primary.copy(alpha = 0.22f)
            )
        ) {
            Row(
                modifier = Modifier.padding(horizontal = 14.dp, vertical = 13.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(12.dp)
            ) {
                Icon(
                    imageVector = Icons.Rounded.SaveAs,
                    contentDescription = null,
                    tint = MaterialTheme.colorScheme.primary,
                    modifier = Modifier.size(22.dp)
                )
                Column(modifier = Modifier.weight(1f)) {
                    Text(
                        text = stringResource(R.string.settings_backup_include_save_states),
                        style = MaterialTheme.typography.titleSmall,
                        fontWeight = FontWeight.SemiBold,
                        color = MaterialTheme.colorScheme.onSurface
                    )
                    Text(
                        text = stringResource(R.string.settings_backup_include_save_states_desc),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant
                    )
                }
                Switch(
                    checked = includeSaveStates,
                    onCheckedChange = onIncludeSaveStates
                )
            }
        }

        Button(
            onClick = {
                onDismiss()
                onExport()
            },
            modifier = Modifier.fillMaxWidth(),
            shape = neonShape(18.dp)
        ) {
            Text(
                text = stringResource(R.string.settings_backup_export_action),
                style = MaterialTheme.typography.titleMedium,
                fontWeight = FontWeight.SemiBold,
                modifier = Modifier.padding(vertical = 6.dp)
            )
        }
        TextButton(
            onClick = onDismiss,
            modifier = Modifier.fillMaxWidth()
        ) {
            Text(stringResource(android.R.string.cancel))
        }
    }
}

@Composable
private fun BiosDialog(biosPath: String?, onChoose: () -> Unit, onDismiss: () -> Unit) {
    val biosDisplayName = biosPath?.let { DocumentPathResolver.getFallbackDisplayName(it) }
        ?: stringResource(R.string.settings_not_set)
    AlertDialog(
        onDismissRequest = onDismiss,
        title = {
            Text(stringResource(R.string.settings_bios_picker_title))
        },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                Text(
                    text = stringResource(R.string.settings_bios_picker_desc),
                    style = MaterialTheme.typography.bodyMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant
                )
                Surface(
                    modifier = Modifier.fillMaxWidth(),
                    shape = neonShape(18.dp),
                    color = MaterialTheme.colorScheme.surfaceContainerHighest.copy(alpha = 0.55f)
                ) {
                    Column(
                        modifier = Modifier.padding(horizontal = 14.dp, vertical = 12.dp),
                        verticalArrangement = Arrangement.spacedBy(6.dp)
                    ) {
                        Text(
                            text = stringResource(R.string.settings_bios_picker_current),
                            style = MaterialTheme.typography.labelLarge,
                            color = MaterialTheme.colorScheme.primary
                        )
                        Text(
                            text = biosDisplayName,
                            style = MaterialTheme.typography.bodyMedium,
                            color = MaterialTheme.colorScheme.onSurface
                        )
                    }
                }
            }
        },
        confirmButton = {
            TextButton(
                onClick = {
                    onDismiss()
                    onChoose()
                }
            ) {
                Text(stringResource(R.string.settings_bios_picker_action))
            }
        },
        dismissButton = {
            TextButton(onClick = onDismiss) {
                Text(stringResource(android.R.string.cancel))
            }
        }
    )
}

@Composable
private fun CoverUrlDialog(current: String?, viewModel: SettingsViewModel, onDismiss: () -> Unit) {
    val coverUrlFocusRequester = remember { FocusRequester() }
    val exampleBundle = remember {
        "${CoverArtRepository.DEFAULT_COVER_BASE_URL} ${CoverArtRepository.DEFAULT_COVER_3D_BASE_URL}"
    }
    val context = LocalContext.current
    val resources = LocalResources.current
    val scope = rememberCoroutineScope()
    var url by rememberSaveable { mutableStateOf(current.orEmpty()) }
    LaunchedEffect(Unit) { coverUrlFocusRequester.requestFocus() }
    AlertDialog(
        onDismissRequest = onDismiss,
        title = {
            Text(stringResource(R.string.settings_cover_download_url_dialog_title))
        },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                Text(
                    text = stringResource(R.string.settings_cover_download_url_dialog_body),
                    style = MaterialTheme.typography.bodyMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant
                )
                OutlinedTextField(
                    value = url,
                    onValueChange = { url = it },
                    modifier = Modifier
                        .fillMaxWidth()
                        .focusRequester(coverUrlFocusRequester),
                    minLines = 2,
                    maxLines = 4,
                    shape = neonShape(18.dp),
                    label = { Text(stringResource(R.string.settings_cover_download_url)) },
                    placeholder = { Text(stringResource(R.string.settings_cover_download_url_placeholder)) }
                )
                Surface(
                    modifier = Modifier.fillMaxWidth(),
                    shape = neonShape(18.dp),
                    color = MaterialTheme.colorScheme.surfaceContainerHighest.copy(alpha = 0.55f)
                ) {
                    Column(
                        modifier = Modifier.padding(horizontal = 14.dp, vertical = 12.dp),
                        verticalArrangement = Arrangement.spacedBy(8.dp)
                    ) {
                        Text(
                            text = stringResource(R.string.settings_cover_download_url_example),
                            style = MaterialTheme.typography.labelLarge,
                            color = MaterialTheme.colorScheme.onSurface
                        )
                        CoverUrlExampleRow(
                            label = stringResource(R.string.settings_cover_download_url_example_hint),
                            onClick = {
                                url = exampleBundle
                                scope.launch { coverUrlFocusRequester.requestFocus() }
                            },
                            onLongClick = {
                                val clipboardManager = context.getSystemService(android.content.ClipboardManager::class.java)
                                clipboardManager?.setPrimaryClip(
                                    ClipData.newPlainText("cover_urls", exampleBundle)
                                )
                                Toast.makeText(
                                    context,
                                    resources.getString(R.string.settings_cover_download_url_copied),
                                    Toast.LENGTH_SHORT
                                ).show()
                            }
                        )
                    }
                }
                TextButton(
                    onClick = {
                        url = ""
                        viewModel.setCoverDownloadBaseUrl(null)
                        onDismiss()
                    },
                    modifier = Modifier.fillMaxWidth()
                ) {
                    Text(stringResource(R.string.settings_cover_download_url_use_default))
                }
            }
        },
        confirmButton = {
            TextButton(
                onClick = {
                    val parts = url.trim()
                        .split(Regex("\\s+"))
                        .filter { it.isNotBlank() }
                    val value = parts.joinToString(" ")
                    val hasInvalidPart = parts.any {
                        !it.startsWith("http://") && !it.startsWith("https://")
                    }
                    if (hasInvalidPart || parts.size > 2) {
                        Toast.makeText(
                            context,
                            resources.getString(R.string.settings_cover_download_url_invalid),
                            Toast.LENGTH_SHORT
                        ).show()
                        return@TextButton
                    }
                    viewModel.setCoverDownloadBaseUrl(value.ifBlank { null })
                    onDismiss()
                }
            ) {
                Text(stringResource(R.string.save))
            }
        },
        dismissButton = {
            TextButton(onClick = onDismiss) {
                Text(stringResource(android.R.string.cancel))
            }
        }
    )
}

@Composable
private fun PatchUrlDialog(current: String?, viewModel: SettingsViewModel, onDismiss: () -> Unit) {
    val patchUrlFocusRequester = remember { FocusRequester() }
    val context = LocalContext.current
    val resources = LocalResources.current
    var url by rememberSaveable { mutableStateOf(current.orEmpty()) }
    LaunchedEffect(Unit) { patchUrlFocusRequester.requestFocus() }
    AlertDialog(
        onDismissRequest = onDismiss,
        title = {
            Text(stringResource(R.string.settings_patches_custom_url_dialog_title))
        },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                Text(
                    text = stringResource(R.string.settings_patches_custom_url_dialog_body),
                    style = MaterialTheme.typography.bodyMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant
                )
                OutlinedTextField(
                    value = url,
                    onValueChange = { url = it },
                    modifier = Modifier
                        .fillMaxWidth()
                        .focusRequester(patchUrlFocusRequester),
                    minLines = 2,
                    maxLines = 4,
                    shape = neonShape(18.dp),
                    label = { Text(stringResource(R.string.settings_patches_custom_url)) },
                    placeholder = { Text(stringResource(R.string.settings_patches_custom_url_placeholder)) }
                )
                TextButton(
                    onClick = {
                        url = ""
                        viewModel.setPatchDatabaseCustomUrl(null)
                        onDismiss()
                    },
                    modifier = Modifier.fillMaxWidth()
                ) {
                    Text(stringResource(R.string.settings_patches_custom_url_clear))
                }
            }
        },
        confirmButton = {
            TextButton(
                onClick = {
                    val value = url.trim()
                    if (value.isNotBlank() &&
                        !value.startsWith("http://") &&
                        !value.startsWith("https://")
                    ) {
                        Toast.makeText(
                            context,
                            resources.getString(R.string.settings_patches_custom_url_invalid),
                            Toast.LENGTH_SHORT
                        ).show()
                        return@TextButton
                    }
                    viewModel.setPatchDatabaseCustomUrl(value.ifBlank { null })
                    onDismiss()
                }
            ) {
                Text(stringResource(R.string.save))
            }
        },
        dismissButton = {
            TextButton(onClick = onDismiss) {
                Text(stringResource(android.R.string.cancel))
            }
        }
    )
}

@Composable
private fun BindingDialog(padIndex: Int, actionId: String, onDismiss: () -> Unit) {
    val dialogFocusRequester = remember { FocusRequester() }

    LaunchedEffect(Unit) {
        dialogFocusRequester.requestFocus()
    }

    AlertDialog(
        onDismissRequest = onDismiss,
        modifier = Modifier
            .focusRequester(dialogFocusRequester)
            .focusable()
            .onPreviewKeyEvent { keyEvent ->
                GamepadManager.handleBindingCapture(keyEvent.nativeKeyEvent)
            },
        title = {
            Text(stringResource(R.string.settings_gamepad_mapping_listening_title))
        },
        text = {
            Text(
                stringResource(
                    R.string.settings_gamepad_mapping_listening_player_desc,
                    gamepadPlayerLabel(padIndex),
                    gamepadActionLabel(actionId)
                )
            )
        },
        confirmButton = {
            TextButton(onClick = onDismiss) {
                Text(stringResource(android.R.string.cancel))
            }
        }
    )
}

@Composable
private fun CoverUrlExampleRow(
    label: String,
    onClick: () -> Unit,
    onLongClick: () -> Unit
) {
    val interactionSource = remember { MutableInteractionSource() }
    val shape = neonShape(14.dp)
    Surface(
        modifier = Modifier
            .fillMaxWidth()
            .gamepadFocusableCard(
                shape = shape,
                interactionSource = interactionSource,
                addFocusTarget = false
            )
            .combinedClickable(
                interactionSource = interactionSource,
                indication = null,
                onClick = onClick,
                onLongClick = onLongClick
            ),
        shape = shape,
        color = MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.22f)
    ) {
        Text(
            text = label,
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            modifier = Modifier.padding(horizontal = 12.dp, vertical = 10.dp)
        )
    }
}
