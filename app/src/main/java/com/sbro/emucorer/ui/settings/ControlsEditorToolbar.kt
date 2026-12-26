// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import android.widget.Toast
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.Redo
import androidx.compose.material.icons.automirrored.rounded.Undo
import androidx.compose.material.icons.rounded.Add
import androidx.compose.material.icons.rounded.Bookmarks
import androidx.compose.material.icons.rounded.ContentCopy
import androidx.compose.material.icons.rounded.Grid4x4
import androidx.compose.material.icons.rounded.GridOn
import androidx.compose.material.icons.rounded.MoreVert
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material.icons.rounded.RestartAlt
import androidx.compose.material.icons.rounded.TouchApp
import androidx.compose.material.icons.rounded.Tune
import androidx.compose.material.icons.rounded.Visibility
import androidx.compose.material.icons.rounded.VisibilityOff
import androidx.compose.material3.ButtonDefaults
import com.sbro.emucorer.ui.theme.style.DropdownMenuItem
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalResources
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.sbro.emucorer.R
import com.sbro.emucorer.ui.common.fadingHorizontalScroll
import com.sbro.emucorer.ui.theme.neon.neonShape
import com.sbro.emucorer.ui.theme.style.Button
import com.sbro.emucorer.ui.theme.style.DropdownMenu
import com.sbro.emucorer.ui.theme.style.OutlinedButton
import com.sbro.emucorer.ui.theme.style.Surface

/** The name of what is edited, the row of tools under it and Done. */
@Composable
internal fun ControlsEditorToolbar(
    model: ControlsEditorModel,
    subtitle: String?,
    onDone: () -> Unit
) {
    EditorTitle(model, subtitle)
    Row(
        modifier = Modifier.padding(top = 10.dp),
        verticalAlignment = Alignment.CenterVertically
    ) {
        // Small screens cannot fit every tool: the tools scroll right up to the screen edges,
        // while Done stays pinned so it never scrolls out of reach.
        Row(
            modifier = Modifier
                .weight(1f, fill = false)
                .fadingHorizontalScroll(rememberScrollState())
                .padding(start = 16.dp, end = 8.dp),
            horizontalArrangement = Arrangement.spacedBy(8.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            if (model.canRestoreLayout) HistoryTools(model)
            SelectedControlTools(model)
            GridTools(model)
            MoreMenu(model)
        }
        Button(
            onClick = onDone,
            shape = neonShape(16.dp),
            contentPadding = ToolPadding,
            colors = ButtonDefaults.buttonColors(
                containerColor = editorAccent(),
                contentColor = editorOnAccent()
            ),
            modifier = Modifier.padding(end = 16.dp)
        ) {
            Text(stringResource(R.string.controls_editor_done), maxLines = 1)
        }
    }
}

private val ToolPadding = PaddingValues(horizontal = 14.dp, vertical = 10.dp)

@Composable
private fun EditorTitle(model: ControlsEditorModel, subtitle: String?) {
    val typography = MaterialTheme.typography
    // Room for the name of the selected control from the start, or the tools below jump away from the finger.
    val textRoom = with(LocalDensity.current) {
        typography.titleMedium.lineHeight.toDp() +
            typography.labelMedium.lineHeight.toDp() * (if (subtitle == null) 1 else 2)
    }
    Surface(
        modifier = Modifier.padding(horizontal = 16.dp),
        color = editorAccent().copy(alpha = 0.9f),
        shape = neonShape(16.dp)
    ) {
        Column(
            modifier = Modifier
                .padding(horizontal = 18.dp, vertical = 10.dp)
                .heightIn(min = textRoom),
            verticalArrangement = Arrangement.Center,
            horizontalAlignment = Alignment.CenterHorizontally
        ) {
            Text(
                text = stringResource(R.string.controls_editor_title),
                style = MaterialTheme.typography.titleMedium.copy(fontWeight = FontWeight.SemiBold),
                color = editorOnAccent()
            )
            subtitle?.let {
                Text(
                    text = it,
                    style = MaterialTheme.typography.labelMedium,
                    color = editorOnAccent().copy(alpha = 0.84f),
                    maxLines = 1
                )
            }
            model.selectedId?.let {
                Text(
                    text = model.selectedCustomControl?.name ?: controlTitle(it),
                    style = MaterialTheme.typography.labelMedium,
                    color = editorOnAccent().copy(alpha = 0.84f),
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis
                )
            }
        }
    }
}

@Composable
private fun HistoryTools(model: ControlsEditorModel) {
    EditorToolButton(
        icon = Icons.AutoMirrored.Rounded.Undo,
        contentDescription = stringResource(R.string.controls_editor_undo),
        enabled = model.history.canUndo,
        onClick = model::undo,
        testTag = "controls_editor_undo"
    )
    EditorToolButton(
        icon = Icons.AutoMirrored.Rounded.Redo,
        contentDescription = stringResource(R.string.controls_editor_redo),
        enabled = model.history.canRedo,
        onClick = model::redo,
        testTag = "controls_editor_redo"
    )
}

@Composable
private fun SelectedControlTools(model: ControlsEditorModel) {
    val context = LocalContext.current
    val resources = LocalResources.current
    val selectedId = model.selectedId
    val custom = model.selectedCustomControl

    EditorToolButton(
        icon = Icons.Rounded.RestartAlt,
        contentDescription = stringResource(R.string.controls_editor_reset_selected),
        enabled = selectedId != null,
        onClick = {
            model.resetSelected()
            Toast.makeText(context, R.string.settings_reset_to_default_toast, Toast.LENGTH_SHORT).show()
        },
        testTag = "controls_editor_reset_selected"
    )
    val isVisible = custom?.enabled ?: (model.selectedLayout?.visible != false)
    EditorToolButton(
        icon = if (isVisible) Icons.Rounded.Visibility else Icons.Rounded.VisibilityOff,
        contentDescription = null,
        enabled = selectedId != null && !model.selectedIsGroup,
        onClick = model::toggleSelectedVisibility
    )
    EditorToolButton(
        icon = Icons.Rounded.Add,
        contentDescription = stringResource(R.string.touch_control_creator_create),
        enabled = model.canAddControl,
        onClick = { model.dialog = EditorDialog.CreateButton },
        testTag = "controls_editor_add_button"
    )
    val sourceName = custom?.name ?: selectedId?.let { controlTitle(it) }.orEmpty()
    EditorToolButton(
        icon = Icons.Rounded.ContentCopy,
        contentDescription = stringResource(R.string.touch_control_creator_duplicate),
        enabled = model.canDuplicateSelected,
        onClick = {
            model.duplicateSelected(resources.getString(R.string.touch_control_creator_copy_name, sourceName))
        },
        testTag = "controls_editor_duplicate"
    )
    EditorToolButton(
        icon = Icons.Rounded.Tune,
        contentDescription = stringResource(R.string.settings_edit_controls_action),
        enabled = selectedId != null,
        onClick = { model.showAdjustPanel = !model.showAdjustPanel },
        testTag = "controls_editor_adjust"
    )
    if (model.selectedIsStick) {
        EditorToolButton(
            icon = Icons.Rounded.TouchApp,
            contentDescription = null,
            active = model.selectedLayout?.surfaceOnly == true,
            dimmed = true,
            onClick = model::toggleStickSurfaceMode
        )
    }
}

@Composable
private fun GridTools(model: ControlsEditorModel) {
    EditorToolButton(
        icon = Icons.Rounded.GridOn,
        contentDescription = stringResource(R.string.controls_editor_show_grid),
        active = model.showGrid,
        onClick = { model.showGrid = !model.showGrid },
        testTag = "controls_editor_grid_toggle"
    )
    EditorToolButton(
        icon = Icons.Rounded.Grid4x4,
        contentDescription = stringResource(R.string.controls_editor_snap_grid),
        active = model.snapToGrid,
        onClick = { model.snapToGrid = !model.snapToGrid },
        testTag = "controls_editor_snap_toggle"
    )
}

@Composable
private fun MoreMenu(model: ControlsEditorModel) {
    var expanded by remember { mutableStateOf(false) }
    Box {
        EditorToolButton(
            icon = Icons.Rounded.MoreVert,
            contentDescription = stringResource(R.string.controls_editor_more),
            active = expanded,
            onClick = { expanded = true },
            testTag = "controls_editor_more"
        )
        AppThemed {
            DropdownMenu(
                expanded = expanded,
                onDismissRequest = { expanded = false }
            ) {
                if (model.canRestoreLayout) {
                    DropdownMenuItem(
                        text = { Text(stringResource(R.string.controls_editor_layouts)) },
                        leadingIcon = { Icon(Icons.Rounded.Bookmarks, contentDescription = null) },
                        onClick = {
                            expanded = false
                            model.dialog = EditorDialog.SavedLayouts
                        }
                    )
                }
                DropdownMenuItem(
                    text = { Text(stringResource(R.string.controls_editor_reset_all)) },
                    leadingIcon = { Icon(Icons.Rounded.Refresh, contentDescription = null) },
                    onClick = {
                        expanded = false
                        model.resetEverything()
                    }
                )
            }
        }
    }
}

/** [dimmed] is for a mode of the control: while it is off, its button is fainter than the other tools. */
@Composable
private fun EditorToolButton(
    icon: ImageVector,
    contentDescription: String?,
    onClick: () -> Unit,
    enabled: Boolean = true,
    active: Boolean = false,
    dimmed: Boolean = false,
    testTag: String? = null
) {
    OutlinedButton(
        onClick = onClick,
        enabled = enabled,
        shape = neonShape(16.dp),
        contentPadding = ToolPadding,
        colors = ButtonDefaults.outlinedButtonColors(
            containerColor = if (active) editorAccent() else Color.White.copy(alpha = if (dimmed) 0.06f else 0.08f),
            contentColor = if (active) editorOnAccent() else Color.White.copy(alpha = if (dimmed) 0.58f else 1f)
        ),
        modifier = if (testTag != null) Modifier.testTag(testTag) else Modifier
    ) {
        Icon(imageVector = icon, contentDescription = contentDescription)
    }
}
