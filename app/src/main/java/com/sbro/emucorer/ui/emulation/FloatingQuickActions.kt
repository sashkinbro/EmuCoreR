// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.detectDragGestures
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.absoluteOffset
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.size
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Restore
import androidx.compose.material.icons.rounded.Save
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.dp
import androidx.compose.ui.zIndex
import com.sbro.emucorer.R
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.ui.theme.neon.neonShape
import com.sbro.emucorer.ui.theme.style.Surface
import kotlin.math.roundToInt
import kotlinx.coroutines.launch

private const val FLOATING_QUICK_ACTION_SIZE_DP = 54

/** Save and load buttons of their own over the game, at places the player dragged them to. */
@Composable
internal fun FloatingQuickActions(
    state: EmulationUiState,
    preferences: AppPreferences,
    onSave: () -> Unit,
    onLoad: () -> Unit
) {
    val enabled by preferences.floatingQuickActionsEnabled.collectAsState(initial = false)
    if (!enabled) return
    val scope = rememberCoroutineScope()
    val storedSave by preferences.floatingQuickSavePosition.collectAsState(initial = null)
    val storedLoad by preferences.floatingQuickLoadPosition.collectAsState(initial = null)
    var draggedSave by remember { mutableStateOf<Offset?>(null) }
    var draggedLoad by remember { mutableStateOf<Offset?>(null) }
    FloatingQuickActionsLayer(
        modifier = Modifier.fillMaxSize().zIndex(26f),
        savePosition = draggedSave ?: storedSave?.let { Offset(it.first, it.second) } ?: return,
        loadPosition = draggedLoad ?: storedLoad?.let { Offset(it.first, it.second) } ?: return,
        saveEnabled = true,
        loadEnabled = true,
        saveInProgress = state.actionLabel == "saving",
        loadInProgress = state.actionLabel == "loading",
        onSavePositionChange = { draggedSave = it },
        onLoadPositionChange = { draggedLoad = it },
        onSavePositionCommit = { draggedSave?.let { scope.launch { preferences.setFloatingQuickSavePosition(it.x, it.y) } } },
        onLoadPositionCommit = { draggedLoad?.let { scope.launch { preferences.setFloatingQuickLoadPosition(it.x, it.y) } } },
        onSave = onSave,
        onLoad = onLoad
    )
}

@Composable
private fun FloatingQuickActionsLayer(
    savePosition: Offset,
    loadPosition: Offset,
    saveEnabled: Boolean,
    loadEnabled: Boolean,
    saveInProgress: Boolean,
    loadInProgress: Boolean,
    onSavePositionChange: (Offset) -> Unit,
    onLoadPositionChange: (Offset) -> Unit,
    onSavePositionCommit: () -> Unit,
    onLoadPositionCommit: () -> Unit,
    onSave: () -> Unit,
    onLoad: () -> Unit,
    modifier: Modifier = Modifier
) {
    BoxWithConstraints(modifier = modifier) {
        val density = LocalDensity.current
        val widthPx = with(density) { maxWidth.toPx() }.coerceAtLeast(1f)
        val heightPx = with(density) { maxHeight.toPx() }.coerceAtLeast(1f)
        val sizePx = with(density) { FLOATING_QUICK_ACTION_SIZE_DP.dp.toPx() }

        FloatingQuickActionButton(
            icon = Icons.Rounded.Save,
            contentDescription = stringResource(R.string.emulation_quick_save_desc),
            position = savePosition,
            widthPx = widthPx,
            heightPx = heightPx,
            sizePx = sizePx,
            enabled = saveEnabled,
            showProgress = saveInProgress,
            onDrag = { dragAmount ->
                onSavePositionChange(
                    clampFloatingQuickActionPosition(
                        savePosition + Offset(dragAmount.x / widthPx, dragAmount.y / heightPx)
                    )
                )
            },
            onDragEnd = onSavePositionCommit,
            onClick = onSave
        )
        FloatingQuickActionButton(
            icon = Icons.Rounded.Restore,
            contentDescription = stringResource(R.string.emulation_quick_load_desc),
            position = loadPosition,
            widthPx = widthPx,
            heightPx = heightPx,
            sizePx = sizePx,
            enabled = loadEnabled,
            showProgress = loadInProgress,
            onDrag = { dragAmount ->
                onLoadPositionChange(
                    clampFloatingQuickActionPosition(
                        loadPosition + Offset(dragAmount.x / widthPx, dragAmount.y / heightPx)
                    )
                )
            },
            onDragEnd = onLoadPositionCommit,
            onClick = onLoad
        )
    }
}

@Composable
private fun FloatingQuickActionButton(
    icon: ImageVector,
    contentDescription: String,
    position: Offset,
    widthPx: Float,
    heightPx: Float,
    sizePx: Float,
    enabled: Boolean,
    showProgress: Boolean,
    onDrag: (Offset) -> Unit,
    onDragEnd: () -> Unit,
    onClick: () -> Unit
) {
    val currentPosition by rememberUpdatedState(position)
    val currentOnDrag by rememberUpdatedState(onDrag)
    val currentOnDragEnd by rememberUpdatedState(onDragEnd)
    val currentOnClick by rememberUpdatedState(onClick)
    val shape = neonShape(18.dp)
    val interactionSource = remember { MutableInteractionSource() }
    Surface(
        modifier = Modifier
            .absoluteOffset {
                IntOffset(
                    x = (currentPosition.x * widthPx - sizePx / 2f).roundToInt(),
                    y = (currentPosition.y * heightPx - sizePx / 2f).roundToInt()
                )
            }
            .size(FLOATING_QUICK_ACTION_SIZE_DP.dp)
            .clickable(
                enabled = enabled,
                interactionSource = interactionSource,
                indication = null
            ) {
                currentOnClick()
            }
            .pointerInput(Unit) {
                detectDragGestures(
                    onDragEnd = { currentOnDragEnd() },
                    onDragCancel = { currentOnDragEnd() },
                    onDrag = { change, dragAmount ->
                        change.consume()
                        currentOnDrag(dragAmount)
                    }
                )
            },
        shape = shape,
        color = MaterialTheme.colorScheme.primaryContainer.copy(alpha = 0.55f),
        border = BorderStroke(1.dp, MaterialTheme.colorScheme.onSurface.copy(alpha = 0.08f)),
        shadowElevation = 6.dp
    ) {
        Box(modifier = Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
            if (showProgress) {
                com.sbro.emucorer.ui.theme.style.CircularProgressIndicator(
                    modifier = Modifier.size(24.dp),
                    strokeWidth = 2.dp,
                    color = MaterialTheme.colorScheme.primary
                )
            } else {
                Icon(
                    imageVector = icon,
                    contentDescription = contentDescription,
                    tint = MaterialTheme.colorScheme.primary,
                    modifier = Modifier.size(24.dp)
                )
            }
        }
    }
}

private fun clampFloatingQuickActionPosition(position: Offset): Offset {
    return Offset(
        position.x.coerceIn(
            AppPreferences.FLOATING_QUICK_ACTION_MIN,
            AppPreferences.FLOATING_QUICK_ACTION_MAX
        ),
        position.y.coerceIn(
            AppPreferences.FLOATING_QUICK_ACTION_MIN,
            AppPreferences.FLOATING_QUICK_ACTION_MAX
        )
    )
}
