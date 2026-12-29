// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import com.sbro.emucorer.ui.common.steadyBarsPadding
import androidx.compose.animation.core.animateDpAsState
import androidx.compose.animation.core.tween
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.asPaddingValues
import androidx.compose.foundation.layout.calculateEndPadding
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.navigationBars
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.Stable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.input.InputMode
import androidx.compose.ui.platform.LocalInputModeManager
import com.sbro.emucorer.ui.common.ProvideGamepadFirstFocus
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.RectangleShape
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalLayoutDirection
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.LayoutDirection
import androidx.compose.ui.unit.dp
import com.sbro.emucorer.R
import com.sbro.emucorer.data.GameMenuSectionId
import com.sbro.emucorer.data.GameMenuTabId
import com.sbro.emucorer.data.OverlayLayoutSnapshot
import com.sbro.emucorer.data.SettingsSnapshot
import com.sbro.emucorer.data.gameMenuSectionsForTab
import com.sbro.emucorer.ui.common.GameCoverArt
import com.sbro.emucorer.ui.common.ProvideGamepadShoulderActions
import com.sbro.emucorer.ui.theme.neon.neonShape
import com.sbro.emucorer.ui.theme.style.Surface
import kotlinx.coroutines.flow.StateFlow

/** What the menu asks the screen around it for: leaving, dialogs, the file picker. */
@Stable
internal class GameMenuActions(
    /** Closes the menu, or opens it. */
    val toggleMenu: () -> Unit,
    val togglePause: () -> Unit,
    val exit: () -> Unit,
    val swapDisc: () -> Unit,
    val openGuide: () -> Unit,
    val save: () -> Unit,
    val load: () -> Unit,
    val loadAutomatic: () -> Unit,
    val toggleControls: () -> Unit,
    val editControls: () -> Unit,
    val mapGamepad: () -> Unit,
    val setUpKeyboardMouse: () -> Unit
)

/** The menu over the game. Only the chosen tab exists; each tab is in a file of its own. */
@Composable
internal fun GameMenu(
    viewModel: EmulationViewModel,
    state: EmulationUiState,
    actions: GameMenuActions,
    defaults: SettingsSnapshot,
    layoutDefaults: OverlayLayoutSnapshot,
    gamepadConnected: Boolean,
    secondDisplaySession: SecondaryDisplaySession,
    modifier: Modifier = Modifier
) {
    val tabs = remember(state.gameMenuTabOrder, state.hiddenGameMenuTabs) {
        state.gameMenuTabOrder
            .filterNot(state.hiddenGameMenuTabs::contains)
            .map(GameMenuTabId::toEmulationMenuTab)
            .ifEmpty { listOf(EmulationMenuTab.Session) }
    }
    var chosenName by rememberSaveable { mutableStateOf(EmulationMenuTab.Session.name) }
    val chosen = EmulationMenuTab.valueOf(chosenName)
    LaunchedEffect(tabs, chosen) {
        if (chosen !in tabs) chosenName = tabs.first().name
    }
    val focusRequesters = remember { EmulationMenuTab.entries.associateWith { FocusRequester() } }
    val inputModeManager = LocalInputModeManager.current
    LaunchedEffect(Unit) {
        // The press that opened the menu went to the game, so Android may still be in touch mode.
        if (gamepadConnected) inputModeManager.requestInputMode(InputMode.Keyboard)
    }
    LaunchedEffect(chosen) { focusRequesters[chosen]?.requestFocus() }
    ProvideGamepadFirstFocus(focusRequesters.getValue(chosen))
    fun step(by: Int) {
        val index = tabs.indexOf(chosen).coerceAtLeast(0)
        chosenName = tabs[(index + by + tabs.size) % tabs.size].name
    }
    ProvideGamepadShoulderActions(onPrevious = { step(-1) }, onNext = { step(1) })

    // Every tab remembers where it was scrolled to, also while the menu is closed.
    val scrollStates = EmulationMenuTab.entries.associateWith { rememberScrollState() }
    val navigationBars = steadyBarsPadding(WindowInsets.navigationBars)
    val rightInset by animateDpAsState(
        targetValue = navigationBars.calculateEndPadding(LocalLayoutDirection.current),
        animationSpec = tween(durationMillis = 220),
        label = "game_menu_right_inset"
    )
    val bottomInset by animateDpAsState(
        targetValue = navigationBars.calculateBottomPadding(),
        animationSpec = tween(durationMillis = 220),
        label = "game_menu_bottom_inset"
    )

    GameMenuLayoutHost(
        style = state.gameMenuLayoutStyle,
        modifier = modifier,
        menuTabs = tabs,
        selectedMenuTab = chosen,
        selectedTabScrollState = scrollStates.getValue(chosen),
        railFocusRequesters = focusRequesters,
        contentBottomPadding = (if (state.controlsVisible) 28.dp else 0.dp) + bottomInset,
        rightInset = rightInset,
        sectionSpacing = 16.dp,
        onSelectTab = { chosenName = it.name },
        onClose = actions.toggleMenu
    ) {
        GameMenuHeader(state.currentGameTitle, state.currentGameSubtitle, state.currentGameCoverPath, viewModel.activePlayTimeMs)
        val settings = viewModel.settings
        when (chosen) {
            EmulationMenuTab.Session -> SessionTab(state, viewModel.saveSlots, settings, viewModel::setSlot, actions)
            EmulationMenuTab.Controls -> ControlsTab(state, settings, defaults, layoutDefaults, gamepadConnected, actions)
            EmulationMenuTab.Emulation -> EmulationTab(state, settings, defaults)
            EmulationMenuTab.Cheats -> CheatsTab(state, viewModel.cheats, settings, defaults)
            EmulationMenuTab.Shaders -> ShadersTab(state, viewModel.shaders)
            EmulationMenuTab.Graphics -> GraphicsTab(state, settings, defaults, secondDisplaySession)
            EmulationMenuTab.Achievements -> AchievementsTab()
        }
    }
}

/** The sections of a tab that aren't hidden, in the player's order. */
@Composable
internal inline fun GameMenuSections(
    tab: GameMenuTabId,
    state: EmulationUiState,
    section: @Composable (GameMenuSectionId) -> Unit
) {
    val visible = remember(tab, state.gameMenuSectionOrder, state.hiddenGameMenuSections) {
        gameMenuSectionsForTab(tab, state.gameMenuSectionOrder).filterNot(state.hiddenGameMenuSections::contains)
    }
    visible.forEach { section(it) }
}

@Composable
private fun GameMenuHeader(gameTitle: String, subtitle: String, coverPath: String?, playTime: StateFlow<Long>) {
    val title = gameTitle.ifBlank { stringResource(R.string.emulation_sidebar_title) }
    Surface(
        shape = neonShape(22.dp),
        color = MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.30f),
        border = BorderStroke(1.dp, MaterialTheme.colorScheme.onSurface.copy(alpha = 0.05f))
    ) {
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .background(
                    Brush.horizontalGradient(
                        listOf(
                            MaterialTheme.colorScheme.primary.copy(alpha = 0.14f),
                            MaterialTheme.colorScheme.primary.copy(alpha = 0.05f)
                        )
                    )
                )
                .padding(18.dp),
            verticalArrangement = Arrangement.spacedBy(12.dp)
        ) {
            Row(
                horizontalArrangement = Arrangement.spacedBy(14.dp),
                verticalAlignment = Alignment.CenterVertically
            ) {
                Box(Modifier.size(82.dp).clip(RectangleShape)) {
                    GameCoverArt(
                        coverPath = coverPath,
                        fallbackTitle = title,
                        contentScale = ContentScale.Fit,
                        modifier = Modifier.fillMaxSize()
                    )
                }
                Column(modifier = Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                    Text(
                        text = title,
                        style = MaterialTheme.typography.headlineSmall.copy(fontWeight = FontWeight.Bold),
                        color = MaterialTheme.colorScheme.onSurface
                    )
                    Text(
                        text = subtitle.ifBlank { stringResource(R.string.emulation_menu_subtitle) },
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                        maxLines = 2,
                        overflow = TextOverflow.Ellipsis,
                        modifier = Modifier.fillMaxWidth()
                    )
                }
            }
            Row(
                horizontalArrangement = Arrangement.spacedBy(8.dp),
                verticalAlignment = Alignment.Bottom
            ) {
                DeviceHealthBadges(Modifier.weight(1f))
                PlayTimeBadge(playTime, Modifier)
            }
        }
    }
}

@Composable
private fun PlayTimeBadge(playTime: StateFlow<Long>, modifier: Modifier) {
    val played by playTime.collectAsState()
    Surface(
        modifier = modifier,
        shape = neonShape(999.dp),
        color = MaterialTheme.colorScheme.primaryContainer.copy(alpha = 0.42f),
        border = BorderStroke(1.dp, MaterialTheme.colorScheme.primary.copy(alpha = 0.18f))
    ) {
        Text(
            text = stringResource(R.string.emulation_play_time_badge, formatPlayTime(played)),
            style = MaterialTheme.typography.labelSmall.copy(fontWeight = FontWeight.SemiBold),
            color = MaterialTheme.colorScheme.primary,
            modifier = Modifier.padding(horizontal = 10.dp, vertical = 4.dp)
        )
    }
}

internal fun formatPlayTime(milliseconds: Long): String {
    val totalSeconds = (milliseconds / 1000L).coerceAtLeast(0L)
    val hours = totalSeconds / 3600L
    val minutes = (totalSeconds % 3600L) / 60L
    val seconds = totalSeconds % 60L
    return if (hours > 0L) "%d:%02d:%02d".format(hours, minutes, seconds) else "%02d:%02d".format(minutes, seconds)
}
