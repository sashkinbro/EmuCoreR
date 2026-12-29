// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import androidx.compose.animation.AnimatedVisibility
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.ExitToApp
import androidx.compose.material.icons.automirrored.rounded.KeyboardArrowLeft
import androidx.compose.material.icons.automirrored.rounded.KeyboardArrowRight
import androidx.compose.material.icons.automirrored.rounded.MenuBook
import androidx.compose.material.icons.rounded.Album
import androidx.compose.material.icons.rounded.Pause
import androidx.compose.material.icons.rounded.PlayArrow
import androidx.compose.material.icons.rounded.Restore
import androidx.compose.material.icons.rounded.Save
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import com.sbro.emucorer.ui.theme.style.IconButton
import androidx.compose.material3.IconButtonDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.sbro.emucorer.R
import com.sbro.emucorer.data.GameMenuSectionId
import com.sbro.emucorer.data.GameMenuTabId
import com.sbro.emucorer.data.gameMenuSectionsForTab
import com.sbro.emucorer.ui.common.GameCoverArt
import com.sbro.emucorer.ui.theme.neon.neonShape
import com.sbro.emucorer.ui.theme.style.Surface
import com.sbro.emucorer.ui.theme.style.Switch
import java.text.DateFormat
import java.util.Date
import kotlinx.coroutines.flow.StateFlow

/** Pause, exit, disc change and everything about saved states. */
@Composable
internal fun SessionTab(
    state: EmulationUiState,
    saveSlots: StateFlow<SaveSlots>,
    settings: EmulationSettings,
    onSelectSlot: (Int) -> Unit,
    actions: GameMenuActions
) {
    val slots by saveSlots.collectAsState()
    // What does not fit while a state is saved or loaded waits for it without going grey: only the pressed button
    // shows that something happens.
    val whenIdle: (() -> Unit) -> () -> Unit = { action -> { if (!state.isActionInProgress) action() } }

    Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(12.dp)) {
        MenuButton(
            modifier = Modifier.weight(1f),
            icon = if (state.isPaused) Icons.Rounded.PlayArrow else Icons.Rounded.Pause,
            text = stringResource(if (state.isPaused) R.string.emulation_resume else R.string.emulation_pause),
            onClick = whenIdle(actions.togglePause),
            containerColor = if (state.isPaused) {
                MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.55f)
            } else {
                MaterialTheme.colorScheme.primaryContainer.copy(alpha = 0.46f)
            }
        )
        MenuButton(
            modifier = Modifier.weight(1f),
            icon = Icons.AutoMirrored.Rounded.ExitToApp,
            text = stringResource(R.string.emulation_exit),
            onClick = whenIdle(actions.exit),
            isDestructive = true,
            showProgress = state.actionLabel == "exiting",
            containerColor = MaterialTheme.colorScheme.errorContainer.copy(alpha = 0.28f)
        )
    }

    MenuButton(
        icon = Icons.Rounded.Album,
        text = stringResource(R.string.emulation_swap_disc),
        onClick = whenIdle(actions.swapDisc),
        showProgress = state.actionLabel == "swapping_disc",
        containerColor = MaterialTheme.colorScheme.primaryContainer.copy(alpha = 0.34f)
    )

    MenuButton(
        icon = Icons.AutoMirrored.Rounded.MenuBook,
        text = stringResource(R.string.guide_open),
        onClick = actions.openGuide,
        containerColor = MaterialTheme.colorScheme.primaryContainer.copy(alpha = 0.34f)
    )

    val sections = remember(state.gameMenuSectionOrder, state.hiddenGameMenuSections) {
        gameMenuSectionsForTab(GameMenuTabId.SESSION, state.gameMenuSectionOrder)
            .filterNot(state.hiddenGameMenuSections::contains)
    }
    sections.forEachIndexed { index, section ->
        when (section) {
            // The automatic save right after the saved states shares their card.
            GameMenuSectionId.SAVE_STATES -> {
                val withAutomatic = sections.getOrNull(index + 1) == GameMenuSectionId.AUTO_SAVE
                SavesCard {
                    // While the chosen slot is looked up, the previous one must not be shown as it.
                    ChosenSlot(state, slots.current.takeIf { it.slot == state.currentSlot } ?: SaveSlotInfo(state.currentSlot), onSelectSlot)
                    if (withAutomatic) {
                        HorizontalDivider(color = MaterialTheme.colorScheme.onSurface.copy(alpha = 0.08f))
                        AutomaticSave(state, slots.automatic, settings)
                    }
                }
                if (withAutomatic) RestoreAutomaticSave(state, slots.automatic, actions.loadAutomatic)
            }

            GameMenuSectionId.AUTO_SAVE -> if (sections.getOrNull(index - 1) != GameMenuSectionId.SAVE_STATES) {
                SavesCard { AutomaticSave(state, slots.automatic, settings) }
                RestoreAutomaticSave(state, slots.automatic, actions.loadAutomatic)
            }

            GameMenuSectionId.QUICK_ACTIONS -> QuickActions(state, actions)
            GameMenuSectionId.AUTOMATION -> Automation(state, settings)
            else -> Unit
        }
    }
}

@Composable
private fun SavesCard(content: @Composable ColumnScope.() -> Unit) {
    Surface(
        modifier = Modifier.fillMaxWidth(),
        shape = neonShape(16.dp),
        color = MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.6f)
    ) {
        Column(
            modifier = Modifier.padding(horizontal = 16.dp, vertical = 12.dp),
            verticalArrangement = Arrangement.spacedBy(10.dp),
            content = content
        )
    }
}

@Composable
private fun ChosenSlot(state: EmulationUiState, slot: SaveSlotInfo, onSelectSlot: (Int) -> Unit) {
    Row(verticalAlignment = Alignment.CenterVertically) {
        Text(
            text = stringResource(R.string.detail_save_states),
            style = MaterialTheme.typography.labelLarge.copy(fontWeight = FontWeight.Bold),
            color = MaterialTheme.colorScheme.onSurface,
            modifier = Modifier.weight(1f)
        )
        val arrowColors = IconButtonDefaults.iconButtonColors(contentColor = MaterialTheme.colorScheme.primary)
        IconButton(onClick = { onSelectSlot(slot.slot - 1) }, enabled = slot.slot > 1, colors = arrowColors) {
            Icon(Icons.AutoMirrored.Rounded.KeyboardArrowLeft, stringResource(R.string.detail_slot, slot.slot - 1))
        }
        Text(
            text = "${slot.slot}",
            style = MaterialTheme.typography.titleMedium.copy(fontWeight = FontWeight.ExtraBold),
            color = MaterialTheme.colorScheme.primary,
            modifier = Modifier.padding(horizontal = 4.dp)
        )
        IconButton(onClick = { onSelectSlot(slot.slot + 1) }, enabled = slot.slot < LAST_SAVE_SLOT, colors = arrowColors) {
            Icon(Icons.AutoMirrored.Rounded.KeyboardArrowRight, stringResource(R.string.detail_slot, slot.slot + 1))
        }
    }
    SaveSlotPreview(
        slot = slot.slot,
        previewPath = slot.previewPath,
        lastModified = slot.modified,
        isSaving = state.actionLabel == "saving",
        gameTitle = state.currentGameTitle
    )
}

@Composable
private fun AutomaticSave(state: EmulationUiState, save: SaveSlotInfo, settings: EmulationSettings) {
    Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
        SaveSlotThumbnail(
            previewPath = save.previewPath,
            lastModified = save.modified,
            contentDescription = stringResource(R.string.emulation_auto_save_title),
            modifier = Modifier.width(74.dp).aspectRatio(16f / 9f)
        )
        AutomaticSaveText(stringResource(R.string.emulation_auto_save_title), save, Modifier.weight(1f))
        Switch(
            checked = state.autoSaveEnabled,
            onCheckedChange = settings::setAutoSaveEnabled
        )
    }
    AnimatedVisibility(visible = state.autoSaveEnabled) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(10.dp)
        ) {
            var typed by remember(state.autoSaveIntervalMinutes) { mutableStateOf(state.autoSaveIntervalMinutes.toString()) }
            Text(
                text = stringResource(R.string.emulation_auto_save_interval_label),
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant
            )
            OutlinedTextField(
                value = typed,
                onValueChange = { raw ->
                    typed = raw.filter(Char::isDigit).take(3)
                    typed.toIntOrNull()?.takeIf { it >= 1 }?.let(settings::setAutoSaveIntervalMinutes)
                },
                singleLine = true,
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                shape = neonShape(16.dp),
                textStyle = MaterialTheme.typography.titleSmall.copy(fontWeight = FontWeight.SemiBold),
                modifier = Modifier.width(108.dp).height(48.dp),
                suffix = { Text(stringResource(R.string.emulation_auto_save_interval_suffix)) }
            )
        }
    }
}

@Composable
private fun AutomaticSaveText(title: String, save: SaveSlotInfo, modifier: Modifier) {
    Column(modifier = modifier) {
        Text(
            text = title,
            style = MaterialTheme.typography.labelLarge.copy(fontWeight = FontWeight.Bold),
            color = MaterialTheme.colorScheme.onSurface
        )
        Text(
            text = if (save.exists) formatSaveTimestamp(save.modified) else stringResource(R.string.emulation_auto_save_empty),
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis
        )
    }
}

@Composable
private fun RestoreAutomaticSave(state: EmulationUiState, save: SaveSlotInfo, onLoad: () -> Unit) {
    Surface(
        modifier = Modifier.fillMaxWidth(),
        shape = neonShape(16.dp),
        color = MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.35f),
        border = BorderStroke(1.dp, MaterialTheme.colorScheme.onSurface.copy(alpha = 0.05f))
    ) {
        Row(
            modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 12.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(12.dp)
        ) {
            val title = stringResource(R.string.emulation_auto_save_restore_title)
            SaveSlotThumbnail(
                previewPath = save.previewPath,
                lastModified = save.modified,
                contentDescription = title,
                modifier = Modifier.width(64.dp).aspectRatio(16f / 9f)
            )
            AutomaticSaveText(title, save, Modifier.weight(1f))
            CompactIconActionButton(
                icon = Icons.Rounded.Restore,
                contentDescription = stringResource(R.string.emulation_quick_load_desc),
                onClick = onLoad,
                enabled = save.exists,
                showProgress = state.actionLabel == "loading_auto"
            )
        }
    }
}

@Composable
private fun QuickActions(state: EmulationUiState, actions: GameMenuActions) {
    Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(12.dp)) {
        val color = MaterialTheme.colorScheme.primaryContainer.copy(alpha = 0.42f)
        Box(modifier = Modifier.weight(1f)) {
            QuickIconActionButton(
                icon = Icons.Rounded.Save,
                contentDescription = stringResource(R.string.emulation_quick_save_desc),
                onClick = actions.save,
                enabled = true,
                showProgress = state.actionLabel == "saving",
                containerColor = color,
                label = stringResource(R.string.emulation_quick_save)
            )
        }
        Box(modifier = Modifier.weight(1f)) {
            QuickIconActionButton(
                icon = Icons.Rounded.Restore,
                contentDescription = stringResource(R.string.emulation_quick_load_desc),
                onClick = actions.load,
                enabled = true,
                showProgress = state.actionLabel == "loading",
                containerColor = color,
                label = stringResource(R.string.emulation_quick_load)
            )
        }
    }
}

@Composable
private fun Automation(state: EmulationUiState, settings: EmulationSettings) {
    SettingsToggle(
        title = stringResource(R.string.emulation_auto_save_on_exit),
        checked = state.autoSaveOnExit,
        onCheckedChange = settings::setAutoSaveOnExit,
        helpText = stringResource(R.string.emulation_auto_save_on_exit_desc)
    )
    SettingsToggle(
        title = stringResource(R.string.emulation_auto_load_on_start),
        checked = state.autoLoadOnStart,
        onCheckedChange = settings::setAutoLoadOnStart,
        helpText = stringResource(R.string.emulation_auto_load_on_start_desc)
    )
}

@Composable
private fun SaveSlotPreview(
    slot: Int,
    previewPath: String?,
    lastModified: Long,
    isSaving: Boolean,
    gameTitle: String,
    modifier: Modifier = Modifier
) {
    val shape = neonShape(14.dp)
    Box(
        modifier = modifier
            .fillMaxWidth()
            .aspectRatio(16f / 9f)
            .clip(shape)
            .background(
                Brush.linearGradient(
                    colors = listOf(
                        MaterialTheme.colorScheme.primaryContainer.copy(alpha = 0.38f),
                        MaterialTheme.colorScheme.surface.copy(alpha = 0.72f)
                    )
                )
            )
    ) {
        if (previewPath != null) {
            // Saving overwrites the same path; reload the composable's remembered bitmap.
            key(previewPath, lastModified) {
                GameCoverArt(
                    coverPath = previewPath,
                    fallbackTitle = gameTitle,
                    modifier = Modifier.fillMaxSize(),
                    contentScale = ContentScale.Crop,
                    showTitleWhileLoading = false,
                    shimmerWhileLoading = false,
                    decodeWidth = 720,
                    decodeHeight = 405
                )
            }
        } else {
            Box(
                modifier = Modifier.fillMaxSize(),
                contentAlignment = Alignment.Center
            ) {
                Icon(
                    imageVector = Icons.Rounded.Save,
                    contentDescription = null,
                    tint = MaterialTheme.colorScheme.onSurfaceVariant.copy(alpha = 0.26f),
                    modifier = Modifier.size(42.dp)
                )
            }
        }

        Surface(
            modifier = Modifier
                .align(Alignment.TopStart)
                .padding(10.dp),
            shape = neonShape(999.dp),
            color = Color.Black.copy(alpha = 0.58f)
        ) {
            Text(
                text = stringResource(R.string.detail_slot, slot),
                style = MaterialTheme.typography.labelSmall.copy(fontWeight = FontWeight.Bold),
                color = Color.White,
                modifier = Modifier.padding(horizontal = 10.dp, vertical = 4.dp)
            )
        }

        Box(
            modifier = Modifier
                .align(Alignment.BottomCenter)
                .fillMaxWidth()
                .background(
                    Brush.verticalGradient(
                        colors = listOf(Color.Transparent, Color.Black.copy(alpha = 0.78f))
                    )
                )
                .padding(horizontal = 12.dp, vertical = 10.dp)
        ) {
            Text(
                text = if (lastModified > 0L) {
                    stringResource(
                        R.string.emulation_save_slot_saved_at,
                        formatSaveTimestamp(lastModified)
                    )
                } else {
                    stringResource(R.string.emulation_save_slot_empty)
                },
                style = MaterialTheme.typography.labelMedium.copy(fontWeight = FontWeight.SemiBold),
                color = Color.White.copy(alpha = 0.94f),
                maxLines = 1,
                overflow = TextOverflow.Ellipsis
            )
        }

        if (isSaving) {
            Box(
                modifier = Modifier
                    .fillMaxSize()
                    .background(Color.Black.copy(alpha = 0.35f)),
                contentAlignment = Alignment.Center
            ) {
                com.sbro.emucorer.ui.theme.style.CircularProgressIndicator(
                    modifier = Modifier.size(26.dp),
                    strokeWidth = 2.dp,
                    color = MaterialTheme.colorScheme.primary
                )
            }
        }
    }
}

@Composable
private fun SaveSlotThumbnail(
    previewPath: String?,
    lastModified: Long,
    contentDescription: String,
    modifier: Modifier = Modifier
) {
    Box(
        modifier = modifier
            .clip(neonShape(10.dp))
            .background(MaterialTheme.colorScheme.primaryContainer.copy(alpha = 0.32f)),
        contentAlignment = Alignment.Center
    ) {
        if (previewPath != null) {
            key(previewPath, lastModified) {
                GameCoverArt(
                    coverPath = previewPath,
                    fallbackTitle = contentDescription,
                    modifier = Modifier.fillMaxSize(),
                    contentScale = ContentScale.Crop,
                    showTitleWhileLoading = false,
                    shimmerWhileLoading = false,
                    decodeWidth = 240,
                    decodeHeight = 135
                )
            }
        } else {
            Icon(
                imageVector = Icons.Rounded.Save,
                contentDescription = null,
                tint = MaterialTheme.colorScheme.primary.copy(
                    alpha = if (lastModified > 0L) 0.8f else 0.35f
                ),
                modifier = Modifier.size(20.dp)
            )
        }
    }
}

private fun formatSaveTimestamp(timestamp: Long): String {
    if (timestamp <= 0L) return ""
    return DateFormat.getDateTimeInstance(DateFormat.MEDIUM, DateFormat.SHORT).format(Date(timestamp))
}
