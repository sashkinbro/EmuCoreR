package com.sbro.emucorer.ui.settings

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Gamepad
import androidx.compose.material.icons.rounded.Restore
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import com.sbro.emucorer.R
import com.sbro.emucorer.core.GamepadManager
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.GamepadBindingRules
import com.sbro.emucorer.ui.common.SettingsStyledDialog
import com.sbro.emucorer.ui.common.gamepadActionLabel
import com.sbro.emucorer.ui.common.gamepadPlayerLabel
import com.sbro.emucorer.ui.common.premiumFilterChipColors
import com.sbro.emucorer.ui.theme.neon.neonChipShape
import com.sbro.emucorer.ui.theme.neon.neonShape
import com.sbro.emucorer.ui.theme.style.Button
import com.sbro.emucorer.ui.theme.style.FilterChip
import com.sbro.emucorer.ui.theme.style.Surface
import com.sbro.emucorer.ui.theme.style.TextButton

@Composable
internal fun PerGameGamepadMappingSection(
    bindingsByPad: Map<Int, Map<String, Int>>,
    onBindingsChange: (Map<Int, Map<String, Int>>) -> Unit
) {
    val context = LocalContext.current
    val preferences = remember(context) { AppPreferences(context) }
    val globalBindingsByPad by preferences.gamepadBindingsByPad.collectAsState(initial = emptyMap())
    var showMappingDialog by remember { mutableStateOf(false) }

    EditorSection(title = stringResource(R.string.settings_gamepad_mapping_title)) {
        Text(
            text = stringResource(R.string.settings_gamepad_mapping_game_desc),
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant
        )
        ManagerActionButton(
            icon = Icons.Rounded.Gamepad,
            title = stringResource(R.string.settings_gamepad_mapping_configure),
            onClick = { showMappingDialog = true }
        )
        if (bindingsByPad.isNotEmpty()) {
            ManagerActionButton(
                icon = Icons.Rounded.Restore,
                title = stringResource(R.string.settings_gamepad_mapping_use_global),
                onClick = { onBindingsChange(emptyMap()) }
            )
        }
    }

    if (showMappingDialog) {
        PerGameGamepadMappingDialog(
            globalBindingsByPad = globalBindingsByPad,
            bindingsByPad = bindingsByPad,
            onBindingsChange = onBindingsChange,
            onDismiss = { showMappingDialog = false }
        )
    }
}

@Composable
private fun PerGameGamepadMappingDialog(
    globalBindingsByPad: Map<Int, Map<String, Int>>,
    bindingsByPad: Map<Int, Map<String, Int>>,
    onBindingsChange: (Map<Int, Map<String, Int>>) -> Unit,
    onDismiss: () -> Unit
) {
    val gamepadActions = remember { GamepadManager.mappableButtonActions() }
    var selectedPadIndex by remember { mutableIntStateOf(0) }
    var pendingActionId by remember { mutableStateOf<String?>(null) }

    DisposableEffect(pendingActionId) {
        val actionId = pendingActionId
        if (actionId != null) {
            GamepadManager.startBindingCapture(selectedPadIndex) { keyCode ->
                val padBindings = GamepadBindingRules.assign(
                    bindingsByPad[selectedPadIndex].orEmpty(),
                    actionId,
                    keyCode
                )
                onBindingsChange(bindingsByPad + (selectedPadIndex to padBindings))
                pendingActionId = null
            }
        } else {
            GamepadManager.cancelBindingCapture()
        }
        onDispose { GamepadManager.cancelBindingCapture() }
    }

    val effectiveBindings = remember(globalBindingsByPad, bindingsByPad) {
        GamepadBindingRules.merge(globalBindingsByPad, bindingsByPad)
    }
    val overrides = bindingsByPad[selectedPadIndex].orEmpty()
    val selectedBindings = effectiveBindings[selectedPadIndex].orEmpty()
    val connectedControllerName = GamepadManager.connectedControllerName(selectedPadIndex)

    SettingsStyledDialog(
        title = stringResource(R.string.settings_gamepad_mapping_title),
        eyebrow = stringResource(R.string.app_name),
        icon = Icons.Rounded.Gamepad,
        onDismissRequest = { if (pendingActionId == null) onDismiss() },
        edgeToEdgeContent = true
    ) {
        Row(
            modifier = Modifier.padding(horizontal = 16.dp),
            horizontalArrangement = Arrangement.spacedBy(8.dp)
        ) {
            listOf(0, 1).forEach { padIndex ->
                FilterChip(
                    shape = neonChipShape(),
                    selected = selectedPadIndex == padIndex,
                    onClick = {
                        if (pendingActionId == null) selectedPadIndex = padIndex
                    },
                    colors = premiumFilterChipColors(),
                    label = { Text(gamepadPlayerLabel(padIndex)) }
                )
            }
        }
        Text(
            text = connectedControllerName?.let {
                stringResource(
                    R.string.settings_gamepad_mapping_player_connected,
                    gamepadPlayerLabel(selectedPadIndex),
                    it
                )
            } ?: stringResource(
                R.string.settings_gamepad_mapping_player_disconnected,
                gamepadPlayerLabel(selectedPadIndex)
            ),
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            modifier = Modifier.padding(horizontal = 16.dp)
        )
        pendingActionId?.let { actionId ->
            Text(
                text = stringResource(
                    R.string.settings_gamepad_mapping_listening_desc,
                    gamepadActionLabel(actionId)
                ),
                style = MaterialTheme.typography.bodySmall.copy(fontWeight = FontWeight.SemiBold),
                color = MaterialTheme.colorScheme.primary
            )
        }
        Column(
            modifier = Modifier.fillMaxWidth(),
            verticalArrangement = Arrangement.spacedBy(10.dp)
        ) {
            gamepadActions.forEach { action ->
                val assignedKeyCode = GamepadManager.resolveBindingForAction(
                    actionId = action.id,
                    customBindings = selectedBindings
                )
                val isOverride = overrides.containsKey(action.id)
                ManagerGamepadBindingRow(
                    title = gamepadActionLabel(action.id),
                    value = assignedKeyCode?.let(GamepadManager::keyCodeLabel)
                        ?: stringResource(R.string.settings_not_set),
                    autoLabel = if (isOverride || action.defaultKeyCodes.isEmpty()) {
                        null
                    } else {
                        stringResource(R.string.settings_gamepad_mapping_auto_format)
                    },
                    highlight = pendingActionId == action.id,
                    onBindClick = { pendingActionId = action.id },
                    onClearClick = if (isOverride) {
                        {
                            val updatedPad = overrides - action.id
                            val updated = if (updatedPad.isEmpty()) {
                                bindingsByPad - selectedPadIndex
                            } else {
                                bindingsByPad + (selectedPadIndex to updatedPad)
                            }
                            onBindingsChange(updated)
                        }
                    } else {
                        null
                    }
                )
            }
        }
        ManagerGamepadBindingRow(
            title = stringResource(R.string.settings_gamepad_mapping_use_global),
            value = stringResource(R.string.settings_gamepad_mapping_use_global_desc),
            autoLabel = null,
            icon = Icons.Rounded.Restore,
            valueColor = MaterialTheme.colorScheme.onSurfaceVariant,
            onBindClick = { onBindingsChange(emptyMap()) },
            onClearClick = null
        )
        Button(
            onClick = onDismiss,
            enabled = pendingActionId == null,
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 16.dp),
            shape = neonShape(18.dp)
        ) {
            Text(
                text = stringResource(R.string.close),
                style = MaterialTheme.typography.titleMedium,
                fontWeight = FontWeight.SemiBold,
                modifier = Modifier.padding(vertical = 6.dp)
            )
        }
    }
}

@Composable
private fun ManagerGamepadBindingRow(
    title: String,
    value: String,
    autoLabel: String?,
    highlight: Boolean = false,
    icon: androidx.compose.ui.graphics.vector.ImageVector = Icons.Rounded.Gamepad,
    valueColor: androidx.compose.ui.graphics.Color? = null,
    onBindClick: () -> Unit,
    onClearClick: (() -> Unit)?
) {
    Surface(
        modifier = Modifier
            .fillMaxWidth()
            .padding(horizontal = com.sbro.emucorer.ui.common.LocalSettingItemInset.current),
        shape = neonShape(16.dp),
        color = if (highlight) {
            MaterialTheme.colorScheme.primary.copy(alpha = 0.18f)
        } else {
            MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.22f)
        },
        border = if (highlight) {
            BorderStroke(1.dp, MaterialTheme.colorScheme.primary.copy(alpha = 0.30f))
        } else {
            null
        },
        onClick = onBindClick
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 12.dp, vertical = 10.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(12.dp)
        ) {
            Box(
                modifier = Modifier
                    .size(38.dp)
                    .clip(neonShape(12.dp))
                    .background(MaterialTheme.colorScheme.primary.copy(alpha = 0.10f)),
                contentAlignment = Alignment.Center
            ) {
                Icon(
                    imageVector = icon,
                    contentDescription = null,
                    tint = MaterialTheme.colorScheme.primary,
                    modifier = Modifier.size(20.dp)
                )
            }
            Column(modifier = Modifier.weight(1f)) {
                Text(
                    text = title,
                    style = MaterialTheme.typography.bodyMedium,
                    color = MaterialTheme.colorScheme.onSurface
                )
                Row(
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(8.dp)
                ) {
                    Text(
                        text = value,
                        style = MaterialTheme.typography.bodySmall.copy(fontWeight = FontWeight.SemiBold),
                        color = valueColor ?: MaterialTheme.colorScheme.primary
                    )
                    autoLabel?.let {
                        Text(
                            text = it,
                            style = MaterialTheme.typography.labelSmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant
                        )
                    }
                }
            }
            onClearClick?.let { clear ->
                TextButton(onClick = clear) {
                    Text(stringResource(R.string.settings_gamepad_mapping_clear))
                }
            }
        }
    }
}
