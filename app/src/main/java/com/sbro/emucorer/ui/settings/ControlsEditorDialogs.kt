// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Close
import androidx.compose.material3.Icon
import com.sbro.emucorer.ui.theme.style.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalResources
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import com.sbro.emucorer.ui.common.Dialog
import androidx.compose.ui.window.DialogProperties
import com.sbro.emucorer.R
import com.sbro.emucorer.data.CustomTouchControl
import com.sbro.emucorer.data.overlayControlActionId
import com.sbro.emucorer.ui.common.ActionSelector
import com.sbro.emucorer.ui.common.AppAlertDialog
import com.sbro.emucorer.ui.common.actionLabel
import com.sbro.emucorer.ui.theme.neon.neonShape
import com.sbro.emucorer.ui.theme.style.Button
import com.sbro.emucorer.ui.theme.style.Surface
import com.sbro.emucorer.ui.theme.style.TextButton

@Composable
internal fun ControlsEditorDialogs(model: ControlsEditorModel) {
    val resources = LocalResources.current
    val close = { model.dialog = null }
    when (val dialog = model.dialog) {
        null -> Unit
        EditorDialog.SavedLayouts -> AppThemed {
            TouchLayoutsDialog(
                current = model::currentDocument,
                onApply = model::apply,
                onDismiss = close
            )
        }
        EditorDialog.CreateButton -> ComboActionDialog(
            title = stringResource(R.string.touch_control_creator_create),
            initialActionId = CustomTouchControl.DEFAULT_ACTION_ID,
            initialSecondaryActionId = null,
            onDismiss = close,
            onConfirm = { actionId, secondaryActionId ->
                val number = model.customControls.controls.size + 1
                model.createCustomControl(
                    resources.getString(R.string.touch_control_creator_default_name, number),
                    actionId,
                    secondaryActionId
                )
                close()
            }
        )
        is EditorDialog.CustomCombo -> model.customControl(dialog.customId)?.let { control ->
            ComboActionDialog(
                title = stringResource(R.string.touch_control_creator_combo_action),
                initialActionId = control.actionId,
                initialSecondaryActionId = control.secondaryActionId,
                onDismiss = close,
                onConfirm = { actionId, secondaryActionId ->
                    model.setCustomCombo(control, actionId, secondaryActionId)
                    close()
                }
            )
        }
        is EditorDialog.StandardCombo -> overlayControlActionId(dialog.controlId)?.let { actionId ->
            ComboActionDialog(
                title = controlTitle(dialog.controlId),
                initialActionId = actionId,
                initialSecondaryActionId = model.secondaryActionOf(dialog.controlId),
                primaryEditable = false,
                onDismiss = close,
                onConfirm = { _, secondaryActionId ->
                    model.setSecondaryAction(dialog.controlId, secondaryActionId)
                    close()
                }
            )
        }
        is EditorDialog.DeleteCustom -> AppThemed {
            DeleteCustomControlDialog(
                name = dialog.control.name,
                onDismiss = close,
                onConfirm = {
                    model.deleteCustomControl(dialog.control)
                    close()
                }
            )
        }
    }
}

@Composable
private fun DeleteCustomControlDialog(name: String, onDismiss: () -> Unit, onConfirm: () -> Unit) {
    AppAlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(stringResource(R.string.touch_control_creator_delete_title)) },
        text = { Text(stringResource(R.string.touch_control_creator_delete_message, name)) },
        confirmButton = {
            TextButton(
                onClick = onConfirm,
                modifier = Modifier.testTag("controls_editor_confirm_delete_custom")
            ) {
                Text(stringResource(R.string.touch_control_creator_delete))
            }
        },
        dismissButton = {
            TextButton(onClick = onDismiss) {
                Text(stringResource(R.string.theme_manager_cancel))
            }
        }
    )
}

@Composable
private fun ComboActionDialog(
    title: String,
    initialActionId: String,
    initialSecondaryActionId: String?,
    onDismiss: () -> Unit,
    onConfirm: (String, String?) -> Unit,
    primaryEditable: Boolean = true
) {
    var actionId by remember(initialActionId) { mutableStateOf(initialActionId) }
    var secondaryActionId by remember(initialSecondaryActionId) {
        mutableStateOf(initialSecondaryActionId)
    }
    AppThemed {
        Dialog(
            onDismissRequest = onDismiss,
            properties = DialogProperties(usePlatformDefaultWidth = false)
        ) {
            Surface(
                modifier = Modifier
                    .padding(horizontal = 24.dp, vertical = 16.dp)
                    .widthIn(max = 560.dp)
                    .fillMaxWidth()
                    .testTag("controls_editor_combo_dialog"),
                shape = neonShape(24.dp),
                color = MaterialTheme.colorScheme.surface,
                border = BorderStroke(1.dp, MaterialTheme.colorScheme.outlineVariant.copy(alpha = 0.7f)),
                shadowElevation = 16.dp
            ) {
                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .verticalScroll(rememberScrollState())
                        .padding(20.dp),
                    verticalArrangement = Arrangement.spacedBy(16.dp)
                ) {
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        Text(
                            text = title,
                            modifier = Modifier.weight(1f),
                            style = MaterialTheme.typography.titleMedium.copy(fontWeight = FontWeight.Bold),
                            color = MaterialTheme.colorScheme.onSurface,
                            maxLines = 1
                        )
                        IconButton(onClick = onDismiss) {
                            Icon(
                                imageVector = Icons.Rounded.Close,
                                contentDescription = stringResource(R.string.theme_manager_cancel),
                                tint = MaterialTheme.colorScheme.onSurfaceVariant
                            )
                        }
                    }

                    ComboActionPreview(
                        primaryLabel = actionLabel(actionId),
                        secondaryLabel = secondaryActionId?.let { action -> actionLabel(action) }
                    )

                    ComboActionSection(
                        title = stringResource(R.string.touch_control_creator_action)
                    ) {
                        if (primaryEditable) {
                            ActionSelector(
                                selectedActionId = actionId,
                                testTagPrefix = "controls_editor_combo_primary",
                                onSelect = { selected ->
                                    selected?.let { action ->
                                        actionId = action
                                        if (secondaryActionId == action) secondaryActionId = null
                                    }
                                }
                            )
                        } else {
                            ComboActionBadge(
                                label = actionLabel(actionId),
                                highlighted = true
                            )
                        }
                    }

                    ComboActionSection(
                        title = stringResource(R.string.touch_control_creator_combo_action),
                        description = stringResource(R.string.touch_control_creator_combo_action_desc)
                    ) {
                        ActionSelector(
                            selectedActionId = secondaryActionId,
                            excludedActionId = actionId,
                            allowNone = true,
                            testTagPrefix = "controls_editor_combo_secondary",
                            onSelect = { secondaryActionId = it }
                        )
                    }

                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.End,
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        TextButton(onClick = onDismiss) {
                            Text(stringResource(R.string.theme_manager_cancel))
                        }
                        Button(
                            onClick = { onConfirm(actionId, secondaryActionId) },
                            modifier = Modifier
                                .padding(start = 8.dp)
                                .testTag("controls_editor_combo_confirm"),
                            shape = neonShape(14.dp)
                        ) {
                            Text(stringResource(R.string.controls_editor_done))
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun ComboActionPreview(
    primaryLabel: String,
    secondaryLabel: String?
) {
    Surface(
        color = MaterialTheme.colorScheme.onSurface.copy(alpha = 0.05f),
        shape = neonShape(16.dp),
        border = BorderStroke(1.dp, MaterialTheme.colorScheme.outlineVariant.copy(alpha = 0.6f))
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 16.dp, vertical = 14.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.Center
        ) {
            ComboActionBadge(label = primaryLabel, highlighted = true)
            Text(
                text = "+",
                modifier = Modifier.padding(horizontal = 12.dp),
                style = MaterialTheme.typography.titleLarge,
                color = MaterialTheme.colorScheme.onSurfaceVariant
            )
            if (secondaryLabel != null) {
                ComboActionBadge(label = secondaryLabel, highlighted = false)
            } else {
                Text(
                    text = "—",
                    style = MaterialTheme.typography.titleLarge,
                    color = MaterialTheme.colorScheme.onSurfaceVariant.copy(alpha = 0.6f)
                )
            }
        }
    }
}

@Composable
private fun ComboActionBadge(
    label: String,
    highlighted: Boolean
) {
    Surface(
        color = if (highlighted) {
            MaterialTheme.colorScheme.primary.copy(alpha = 0.18f)
        } else {
            MaterialTheme.colorScheme.tertiary.copy(alpha = 0.16f)
        },
        shape = neonShape(12.dp),
        border = BorderStroke(
            width = 1.dp,
            color = if (highlighted) {
                MaterialTheme.colorScheme.primary.copy(alpha = 0.6f)
            } else {
                MaterialTheme.colorScheme.tertiary.copy(alpha = 0.5f)
            }
        )
    ) {
        Text(
            text = label,
            modifier = Modifier.padding(horizontal = 14.dp, vertical = 6.dp),
            style = MaterialTheme.typography.labelLarge.copy(fontWeight = FontWeight.Bold),
            color = MaterialTheme.colorScheme.onSurface
        )
    }
}

@Composable
private fun ComboActionSection(
    title: String,
    description: String? = null,
    content: @Composable () -> Unit
) {
    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
        Text(
            text = title,
            style = MaterialTheme.typography.labelLarge.copy(fontWeight = FontWeight.SemiBold),
            color = MaterialTheme.colorScheme.primary
        )
        description?.let {
            Text(
                text = it,
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant
            )
        }
        content()
    }
}
