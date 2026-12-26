// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.widthIn
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Add
import androidx.compose.material.icons.rounded.Close
import androidx.compose.material.icons.rounded.Delete
import androidx.compose.material.icons.rounded.Remove
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Icon
import com.sbro.emucorer.ui.theme.style.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import com.sbro.emucorer.R
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.CustomTouchControl
import com.sbro.emucorer.data.overlayControlActionId
import com.sbro.emucorer.ui.common.actionLabel
import com.sbro.emucorer.ui.theme.neon.neonShape
import com.sbro.emucorer.ui.theme.style.OutlinedButton
import com.sbro.emucorer.ui.theme.style.Surface

/** What the selected control offers under the tools: its size and opacity, or its second action. */
@Composable
internal fun SelectedControlPanel(model: ControlsEditorModel) {
    val controlId = model.selectedId ?: return
    val custom = model.selectedCustomControl
    val panelModifier = Modifier.padding(top = 8.dp, start = 16.dp, end = 16.dp)
    when {
        model.showAdjustPanel -> AdjustPanel(
            title = custom?.name ?: controlTitle(controlId),
            onDismiss = { model.showAdjustPanel = false },
            modifier = panelModifier
        ) {
            when {
                model.selectedIsGroup -> GroupSteppers(model)
                custom != null -> CustomControlSteppers(model, custom)
                else -> StandardControlSteppers(model, controlId)
            }
        }
        // A combo is a second action on top of a single one. A D-pad cluster, a stick or
        // any other control without its own action has nothing to combine, so the card
        // must stay hidden instead of opening a dialog that falls back to the default
        // face button.
        custom != null || overlayControlActionId(controlId) != null ->
            ComboCard(model, controlId, custom, panelModifier)
    }
}

@Composable
private fun GroupSteppers(model: ControlsEditorModel) {
    val percent = model.groupScalePercent
    AdjustStepper(
        valueText = stringResource(R.string.controls_editor_group_scale_value, percent),
        minusEnabled = percent > GroupScaleMinPercent,
        plusEnabled = percent < GroupScaleMaxPercent,
        onMinus = { model.scaleGroupTo(percent - GroupScaleStepPercent) },
        onPlus = { model.scaleGroupTo(percent + GroupScaleStepPercent) }
    )
}

@Composable
private fun CustomControlSteppers(model: ControlsEditorModel, control: CustomTouchControl) {
    fun resizeBy(step: Int) = model.updateCustomControl(
        control.copy(
            widthDp = (control.widthDp + step)
                .coerceIn(CustomTouchControl.MIN_SIZE_DP, CustomTouchControl.MAX_SIZE_DP),
            heightDp = (control.heightDp + step)
                .coerceIn(CustomTouchControl.MIN_SIZE_DP, CustomTouchControl.MAX_SIZE_DP)
        )
    )
    AdjustStepper(
        valueText = "${control.widthDp}×${control.heightDp} dp",
        minusEnabled = control.widthDp > CustomTouchControl.MIN_SIZE_DP ||
            control.heightDp > CustomTouchControl.MIN_SIZE_DP,
        plusEnabled = control.widthDp < CustomTouchControl.MAX_SIZE_DP ||
            control.heightDp < CustomTouchControl.MAX_SIZE_DP,
        onMinus = { resizeBy(-CustomControlSizeStepDp) },
        onPlus = { resizeBy(CustomControlSizeStepDp) }
    )
    OpacityStepper(control.opacity) { opacity ->
        model.updateCustomControl(
            control.copy(opacity = opacity.coerceIn(CustomTouchControl.MIN_OPACITY, CustomTouchControl.MAX_OPACITY))
        )
    }
}

@Composable
private fun StandardControlSteppers(model: ControlsEditorModel, controlId: String) {
    val layout = model.selectedLayout ?: return
    AdjustStepper(
        valueText = stringResource(R.string.controls_editor_size_value, layout.scale),
        minusEnabled = layout.scale > AppPreferences.OVERLAY_CONTROL_SCALE_MIN,
        plusEnabled = layout.scale < AppPreferences.OVERLAY_CONTROL_SCALE_MAX,
        onMinus = { model.setScale(controlId, layout.scale - 10) },
        onPlus = { model.setScale(controlId, layout.scale + 10) }
    )
    if (model.selectedIsStick && layout.surfaceOnly) {
        AdjustStepper(
            valueText = stringResource(R.string.controls_editor_width_value, layout.widthScale),
            minusEnabled = layout.widthScale > StickPanelWidthMin,
            plusEnabled = layout.widthScale < StickPanelWidthMax,
            onMinus = { model.setWidthScale(controlId, layout.widthScale - 10) },
            onPlus = { model.setWidthScale(controlId, layout.widthScale + 10) }
        )
    }
    OpacityStepper(layout.opacity) { model.setOpacity(controlId, it) }
}

@Composable
private fun OpacityStepper(opacity: Int, onChange: (Int) -> Unit) {
    AdjustStepper(
        valueText = stringResource(R.string.controls_editor_opacity_value, opacity),
        minusEnabled = opacity > AppPreferences.OVERLAY_CONTROL_OPACITY_MIN,
        plusEnabled = opacity < AppPreferences.OVERLAY_CONTROL_OPACITY_MAX,
        onMinus = { onChange(opacity - 10) },
        onPlus = { onChange(opacity + 10) }
    )
}

@Composable
private fun ComboCard(
    model: ControlsEditorModel,
    controlId: String,
    custom: CustomTouchControl?,
    modifier: Modifier
) {
    Surface(
        modifier = modifier,
        color = Color(0xFF111827).copy(alpha = 0.82f),
        shape = neonShape(16.dp)
    ) {
        Row(
            modifier = Modifier.padding(horizontal = 8.dp, vertical = 6.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp)
        ) {
            PanelButton(
                onClick = {
                    model.dialog = custom?.let { EditorDialog.CustomCombo(it.id) }
                        ?: EditorDialog.StandardCombo(controlId)
                },
                modifier = Modifier.testTag("controls_editor_combo")
            ) {
                Text(stringResource(R.string.touch_control_creator_combo_action))
            }
            val secondary = if (custom != null) custom.secondaryActionId else model.selectedLayout?.secondaryActionId
            secondary?.let {
                Text(
                    text = actionLabel(it),
                    style = MaterialTheme.typography.labelMedium.copy(fontWeight = FontWeight.SemiBold),
                    color = Color.White.copy(alpha = 0.72f)
                )
            }
            if (custom != null) {
                PanelButton(
                    onClick = { model.dialog = EditorDialog.DeleteCustom(custom) },
                    modifier = Modifier.testTag("controls_editor_delete_custom")
                ) {
                    Icon(Icons.Rounded.Delete, contentDescription = null)
                }
            }
        }
    }
}

@Composable
private fun PanelButton(
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
    content: @Composable () -> Unit
) {
    OutlinedButton(
        onClick = onClick,
        enabled = enabled,
        shape = neonShape(14.dp),
        contentPadding = PaddingValues(horizontal = 12.dp, vertical = 8.dp),
        colors = ButtonDefaults.outlinedButtonColors(
            containerColor = Color.White.copy(alpha = 0.08f),
            contentColor = Color.White
        ),
        modifier = modifier
    ) {
        content()
    }
}

@Composable
private fun AdjustStepper(
    valueText: String,
    minusEnabled: Boolean,
    plusEnabled: Boolean,
    onMinus: () -> Unit,
    onPlus: () -> Unit
) {
    Row(
        modifier = Modifier.fillMaxWidth(),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.SpaceBetween
    ) {
        PanelButton(onClick = onMinus, enabled = minusEnabled) {
            Icon(Icons.Rounded.Remove, contentDescription = null)
        }
        Text(
            text = valueText,
            style = MaterialTheme.typography.labelLarge.copy(fontWeight = FontWeight.SemiBold),
            color = Color.White
        )
        PanelButton(onClick = onPlus, enabled = plusEnabled) {
            Icon(Icons.Rounded.Add, contentDescription = null)
        }
    }
}

@Composable
private fun AdjustPanel(
    title: String,
    onDismiss: () -> Unit,
    modifier: Modifier = Modifier,
    content: @Composable ColumnScope.() -> Unit
) {
    Surface(
        modifier = modifier.testTag("controls_editor_adjust_panel"),
        color = Color(0xFF111827).copy(alpha = 0.92f),
        shape = neonShape(16.dp)
    ) {
        Column(
            modifier = Modifier
                .widthIn(min = 280.dp, max = 420.dp)
                .padding(horizontal = 14.dp, vertical = 10.dp),
            verticalArrangement = Arrangement.spacedBy(10.dp)
        ) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically
            ) {
                Text(
                    text = title,
                    modifier = Modifier.weight(1f),
                    style = MaterialTheme.typography.labelLarge.copy(fontWeight = FontWeight.SemiBold),
                    color = Color.White,
                    maxLines = 1
                )
                IconButton(
                    onClick = onDismiss,
                    modifier = Modifier.size(28.dp)
                ) {
                    Icon(
                        imageVector = Icons.Rounded.Close,
                        contentDescription = stringResource(R.string.controls_editor_done),
                        tint = Color.White.copy(alpha = 0.86f)
                    )
                }
            }
            content()
        }
    }
}
