package com.sbro.emucorer.ui.emulation

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.focusable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Gamepad
import androidx.compose.material.icons.rounded.SettingsSuggest
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.input.key.onPreviewKeyEvent
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import com.sbro.emucorer.R
import com.sbro.emucorer.core.GamepadManager
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.GamepadBindingRules
import com.sbro.emucorer.ui.common.AppAlertDialog as AlertDialog
import com.sbro.emucorer.ui.common.SettingsStyledDialog
import com.sbro.emucorer.ui.common.gamepadActionLabel
import com.sbro.emucorer.ui.common.gamepadPlayerLabel
import com.sbro.emucorer.ui.common.premiumFilterChipColors
import com.sbro.emucorer.ui.common.rememberDebouncedClick
import com.sbro.emucorer.ui.theme.neon.neonChipShape
import com.sbro.emucorer.ui.theme.neon.neonShape
import com.sbro.emucorer.ui.theme.style.Button
import com.sbro.emucorer.ui.theme.style.FilterChip
import com.sbro.emucorer.ui.theme.style.Surface
import com.sbro.emucorer.ui.theme.style.TextButton
import kotlinx.coroutines.launch

/** The buttons of each gamepad, for the running game or for the app. */
@Composable
internal fun GamepadMappingDialog(
    dialogs: EmulationDialogs,
    settings: EmulationSettings,
    state: EmulationUiState,
    preferences: AppPreferences
) {
    val chosenPad = dialogs.mappedPad
    val controllerName = GamepadManager.connectedControllerName(chosenPad)
    val ofApp by preferences.gamepadBindingsByPad.collectAsState(initial = emptyMap())
    val selectedBindings = remember(ofApp, state.gamepadBindingsByPad, state.gameSettingsProfileActive, chosenPad) {
        val all = if (state.gameSettingsProfileActive) GamepadBindingRules.merge(ofApp, state.gamepadBindingsByPad) else ofApp
        all[chosenPad].orEmpty()
    }
    val scope = rememberCoroutineScope()
    // The game's own buttons when it has settings of its own, the app's otherwise.
    fun changeBindings(pad: Int, ofGame: (Map<String, Int>) -> Map<String, Int>, ofApp: suspend AppPreferences.() -> Unit) {
        if (state.gameSettingsProfileActive) settings.changeGamepadBindings(pad, ofGame)
        else scope.launch { preferences.ofApp() }
    }
    val actions = remember { GamepadManager.mappableButtonActions() }
    SettingsStyledDialog(
        title = stringResource(R.string.settings_gamepad_mapping_title),
        eyebrow = stringResource(R.string.app_name),
        icon = Icons.Rounded.Gamepad,
        onDismissRequest = dialogs::close,
        edgeToEdgeContent = true
    ) {
        Row(
            modifier = Modifier.padding(horizontal = 16.dp),
            horizontalArrangement = Arrangement.spacedBy(8.dp)
        ) {
            listOf(0, 1).forEach { padIndex ->
                FilterChip(
                    shape = neonChipShape(),
                    selected = chosenPad == padIndex,
                    onClick = { dialogs.mappedPad = padIndex },
                    colors = premiumFilterChipColors(),
                    label = { Text(gamepadPlayerLabel(padIndex)) }
                )
            }
        }
        Text(
            text = controllerName?.let {
                stringResource(
                    R.string.settings_gamepad_mapping_player_connected,
                    gamepadPlayerLabel(chosenPad),
                    it
                )
            } ?: stringResource(
                R.string.settings_gamepad_mapping_player_disconnected,
                gamepadPlayerLabel(chosenPad)
            ),
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            modifier = Modifier.padding(horizontal = 16.dp)
        )
        Column(
            modifier = Modifier.fillMaxWidth(),
            verticalArrangement = Arrangement.spacedBy(10.dp)
        ) {
            actions.forEach { action ->
                val assignedKeyCode = GamepadManager.resolveBindingForAction(
                    actionId = action.id,
                    customBindings = selectedBindings
                )
                val isMappedBinding = selectedBindings.containsKey(action.id)
                val isCustomBinding = if (state.gameSettingsProfileActive) {
                    state.gamepadBindingsByPad[chosenPad]
                        .orEmpty().containsKey(action.id)
                } else {
                    isMappedBinding
                }
                EmulationGamepadBindingRow(
                    title = gamepadActionLabel(action.id),
                    value = assignedKeyCode?.let(GamepadManager::keyCodeLabel)
                        ?: stringResource(R.string.settings_not_set),
                    autoLabel = if (isMappedBinding || action.defaultKeyCodes.isEmpty()) {
                        null
                    } else {
                        stringResource(R.string.settings_gamepad_mapping_auto_format)
                    },
                    highlight = dialogs.listening == ListeningFor(chosenPad, action.id),
                    onBindClick = { dialogs.listening = ListeningFor(chosenPad, action.id) },
                    onClearClick = if (isCustomBinding) {
                        {
                            changeBindings(chosenPad, { it - action.id }) { clearGamepadBinding(chosenPad, action.id) }
                        }
                    } else {
                        null
                    }
                )
            }
        }
        EmulationGamepadBindingRow(
            title = stringResource(R.string.settings_gamepad_mapping_reset_title),
            value = stringResource(R.string.settings_gamepad_mapping_reset_desc),
            autoLabel = null,
            icon = Icons.Rounded.SettingsSuggest,
            valueColor = MaterialTheme.colorScheme.onSurfaceVariant,
            onBindClick = { changeBindings(chosenPad, { emptyMap() }) { resetGamepadBindingsForPad(chosenPad) } },
            onClearClick = null
        )
        Button(
            onClick = rememberDebouncedClick(onClick = dialogs::close),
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

/** Waits for the button that [target] will be. */
@Composable
internal fun ListeningDialog(
    target: ListeningFor,
    dialogs: EmulationDialogs,
    settings: EmulationSettings,
    state: EmulationUiState,
    preferences: AppPreferences
) {
    val scope = rememberCoroutineScope()
    val focus = remember { FocusRequester() }
    val profileActive by rememberUpdatedState(state.gameSettingsProfileActive)
    DisposableEffect(target) {
        val (pad, actionId) = target
        GamepadManager.startBindingCapture(pad) { keyCode ->
            if (profileActive) {
                settings.changeGamepadBindings(pad) { GamepadBindingRules.assign(it, actionId, keyCode) }
                dialogs.listening = null
            } else {
                // The dialog, and this scope with it, goes away only when the button is stored.
                scope.launch {
                    preferences.setGamepadBinding(pad, actionId, keyCode)
                    dialogs.listening = null
                }
            }
        }
        onDispose { GamepadManager.cancelBindingCapture() }
    }
    LaunchedEffect(Unit) { focus.requestFocus() }
    AlertDialog(
        onDismissRequest = { dialogs.listening = null },
        modifier = Modifier
            .focusRequester(focus)
            .focusable()
            .onPreviewKeyEvent { GamepadManager.handleBindingCapture(it.nativeKeyEvent) },
        title = { Text(stringResource(R.string.settings_gamepad_mapping_listening_title)) },
        text = {
            Text(
                stringResource(
                    R.string.settings_gamepad_mapping_listening_player_desc,
                    gamepadPlayerLabel(target.padIndex),
                    gamepadActionLabel(target.actionId)
                )
            )
        },
        confirmButton = {},
        dismissButton = { TextButton(onClick = { dialogs.listening = null }) { Text(stringResource(R.string.cancel)) } }
    )
}

@Composable
private fun EmulationGamepadBindingRow(
    title: String,
    value: String,
    autoLabel: String?,
    highlight: Boolean = false,
    icon: androidx.compose.ui.graphics.vector.ImageVector = Icons.Rounded.Gamepad,
    valueColor: Color? = null,
    onBindClick: () -> Unit,
    onClearClick: (() -> Unit)?
) {
    Surface(
        modifier = Modifier
            .fillMaxWidth()
            .padding(horizontal = 16.dp),
        shape = neonShape(18.dp),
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
                .padding(horizontal = 12.dp, vertical = 12.dp),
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
                    style = MaterialTheme.typography.bodyLarge,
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
            onClearClick?.let {
                TextButton(onClick = it) {
                    Text(stringResource(R.string.settings_gamepad_mapping_clear))
                }
            }
        }
    }
}
