// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.activity.compose.BackHandler
import androidx.compose.ui.focus.FocusRequester
import com.sbro.emucorer.tv.LocalPageFocused
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.focus.onFocusChanged
import androidx.compose.ui.focus.requestFocus
import android.widget.Toast
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.annotation.StringRes
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.asPaddingValues
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.navigationBars
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.DeleteOutline
import androidx.compose.material.icons.rounded.FolderOpen
import androidx.compose.material.icons.rounded.MoreVert
import androidx.compose.material.icons.rounded.Restore
import androidx.compose.material.icons.rounded.Save
import androidx.compose.material3.Icon
import com.sbro.emucorer.ui.theme.style.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.runtime.snapshotFlow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalResources
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.LifecycleResumeEffect
import com.sbro.emucorer.R
import com.sbro.emucorer.core.LocalTvUiEnvironment
import com.sbro.emucorer.ui.common.AppMenu
import com.sbro.emucorer.ui.common.AppMenuDivider
import com.sbro.emucorer.ui.common.AppMenuItem
import com.sbro.emucorer.ui.common.CollapsingHeaderLayout
import com.sbro.emucorer.ui.common.PagedTabStrip
import com.sbro.emucorer.ui.common.ProvideGamepadShoulderActions
import com.sbro.emucorer.ui.common.SwipedPageList
import com.sbro.emucorer.ui.common.SwipedPages
import com.sbro.emucorer.ui.common.TabbedScreenState
import com.sbro.emucorer.ui.common.rememberTabbedScreen
import com.sbro.emucorer.ui.common.turn
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.GameItem
import com.sbro.emucorer.data.PerGameSettings
import com.sbro.emucorer.data.foreignDedicatedCardNames
import com.sbro.emucorer.ui.common.AppAlertDialog as AlertDialog
import com.sbro.emucorer.ui.common.FadingLazyColumn
import com.sbro.emucorer.ui.common.FadingLazyRow
import com.sbro.emucorer.ui.common.ManagerGameSelector
import com.sbro.emucorer.ui.common.ScreenTopBar
import com.sbro.emucorer.ui.common.StickyTabHeader
import com.sbro.emucorer.ui.common.appScreenTopPadding
import com.sbro.emucorer.ui.common.navigationBarsHorizontalPaddingValues
import com.sbro.emucorer.ui.common.premiumFilterChipColors
import com.sbro.emucorer.ui.common.rememberStickyTabHeaderPinned
import com.sbro.emucorer.ui.common.safeLaunch
import com.sbro.emucorer.ui.common.showNoDocumentPickerMessage
import com.sbro.emucorer.ui.common.stickyTabTopInset
import com.sbro.emucorer.ui.common.tvFocusGroup
import com.sbro.emucorer.ui.common.tvGamepadFocusableCard
import com.sbro.emucorer.ui.emulation.globalInterfaceSettings
import com.sbro.emucorer.ui.theme.ScreenHorizontalPadding
import com.sbro.emucorer.ui.theme.neon.LocalNeonTheme
import com.sbro.emucorer.ui.theme.neon.NeonSystemBanner
import com.sbro.emucorer.ui.theme.neon.neonChipShape
import com.sbro.emucorer.ui.theme.neon.neonShape
import com.sbro.emucorer.ui.theme.style.FilterChip
import com.sbro.emucorer.ui.theme.style.Surface
import com.sbro.emucorer.ui.theme.style.TextButton
import kotlinx.coroutines.launch

internal enum class GameSettingsManagerTab(@StringRes val title: Int) {
    Core(R.string.settings_graphics_tab),
    Runtime(R.string.game_settings_manager_tab_system),
    Audio(R.string.settings_audio_tab),
    Controls(R.string.settings_controls_tab),
    MemoryCards(R.string.game_settings_manager_tab_memory_cards)
}

/** The settings of single games. Every tab is in a file of its own and its sections are built as they are scrolled to. */
@Composable
fun PerGameSettingsManagerScreen(
    initialGamePath: String? = null,
    onOpenControlsLayoutEditor: (GameItem) -> Unit,
    onBackClick: () -> Unit
) {
    val context = LocalContext.current
    val manager = remember(context) { GameSettingsManagerState(context.applicationContext) }
    val preferences = remember(context) { AppPreferences(context) }
    // Null until they are read, or a profile could be made of defaults that aren't the user's.
    val appSettings by preferences.settingsSnapshot.collectAsState(initial = null)
    val appInterface by preferences.globalInterfaceSettings.collectAsState(initial = null)
    val rootPaths by preferences.gamePaths.collectAsState(initial = emptyList())
    val preferEnglishTitles by preferences.preferEnglishGameTitles.collectAsState(initial = false)
    val scope = rememberCoroutineScope()

    var selectedGamePath by rememberSaveable { mutableStateOf(initialGamePath) }
    // The pager's position is the only record of the open tab, on a TV too, where nothing is swiped.
    val tabbed = rememberTabbedScreen(GameSettingsManagerTab.entries)
    val television = LocalTvUiEnvironment.current.enabled
    var openingLayoutEditor by remember { mutableStateOf(false) }
    var gameToDelete by remember { mutableStateOf<PerGameSettings?>(null) }
    var askResetAll by remember { mutableStateOf(false) }

    LaunchedEffect(manager) { manager.loadShaderPresets() }
    LaunchedEffect(manager, rootPaths, preferEnglishTitles) { manager.loadLibrary(rootPaths, preferEnglishTitles) }
    LifecycleResumeEffect(manager) {
        // The layout editor changes the profiles too.
        openingLayoutEditor = false
        val loading = scope.launch { manager.loadProfiles() }
        onPauseOrDispose { loading.cancel() }
    }

    val games = manager.games
    val selectedGame = games.firstOrNull { it.path == selectedGamePath }
    // The game the screen was opened for is shown once; after that the player chooses.
    var requestedGame by rememberSaveable { mutableStateOf(initialGamePath) }
    LaunchedEffect(games, manager.profiles) {
        val requested = requestedGame?.takeIf { path -> games.any { it.path == path } }
        when {
            requested != null -> {
                selectedGamePath = requested
                requestedGame = null
            }
            games.none { it.path == selectedGamePath } ->
                selectedGamePath = manager.profiles?.firstOrNull()?.gameKey ?: games.firstOrNull()?.path
        }
    }

    val stickyTabInset = stickyTabTopInset()
    val topInset = (appScreenTopPadding() - stickyTabInset).coerceAtLeast(0.dp)
    val bottomInset = WindowInsets.navigationBars.asPaddingValues().calculateBottomPadding()
    val neonThemeActive = LocalNeonTheme.current
    val profileBadge = stringResource(R.string.game_settings_manager_profile_active_short)

    val settings = appSettings
    val interfaceDefaults = appInterface
    val defaultProfile = remember(settings, interfaceDefaults, selectedGame) {
        if (settings == null || interfaceDefaults == null || selectedGame == null) null
        else settings.toPerGameSettings(selectedGame).copy(interfaceSettings = interfaceDefaults)
    }
    val storedProfile = selectedGame?.let { manager.profile(it.path) }
    val draft = remember(storedProfile, defaultProfile, manager.profiles != null) {
        if (defaultProfile == null || manager.profiles == null) null
        else (storedProfile ?: defaultProfile).resolveAgainst(defaultProfile)
    }
    val change: (PerGameSettings) -> Unit = remember(manager, interfaceDefaults) {
        { changed -> if (interfaceDefaults != null) manager.save(changed, interfaceDefaults) }
    }

    val touch = touchSettingsShown()
    val topBar = @Composable {
        ScreenTopBar(
            title = stringResource(R.string.game_settings_manager_title),
            onBackClick = onBackClick,
            modifier = Modifier.padding(top = topInset),
            actions = {
                ManagerMenu(
                    manager = manager,
                    onDelete = storedProfile?.let { profile -> { gameToDelete = profile } },
                    onResetAll = { askResetAll = true }
                )
            }
        )
    }
    val gameTitle = @Composable {
        SelectedGameTitle(selectedGame, onReset = { selectedGame?.let { manager.delete(it.path) } })
    }
    val gameSelector = @Composable {
        val withProfile = remember(manager.profiles) { manager.profiles.orEmpty().mapTo(HashSet()) { it.gameKey } }
        ManagerGameSelector(
            games = games,
            selectedPath = selectedGamePath,
            onSelected = { game -> selectedGamePath = game.path },
            horizontalContentPadding = ScreenHorizontalPadding,
            fullBleedPadding = ScreenHorizontalPadding,
            extraBadge = { game -> if (game.path in withProfile) profileBadge else null }
        )
    }
    // What a tab holds, as list items.
    val editor: LazyListScope.(GameSettingsManagerTab) -> Unit = editor@{ tab ->
        if (selectedGame == null || draft == null || defaultProfile == null) return@editor
        item(key = "tab-title") { TabTitle(tab) }
        when (tab) {
            GameSettingsManagerTab.Core -> gameGraphicsTab(
                draft = draft,
                defaultProfile = defaultProfile,
                shaderPresets = manager.shaderPresets,
                globalShaderPreset = settings?.shaderChainPreset.orEmpty(),
                onRemoveShaderPresets = manager::removeShaderPresets,
                onDraftChange = change
            )
            GameSettingsManagerTab.Runtime -> gameSystemTab(draft, defaultProfile, change)
            GameSettingsManagerTab.Audio -> gameAudioTab(draft, defaultProfile, change)
            GameSettingsManagerTab.Controls -> gameControlsTab(
                draft = draft,
                defaultProfile = defaultProfile,
                touch = touch,
                onOpenLayoutEditor = {
                    if (!openingLayoutEditor) {
                        openingLayoutEditor = true
                        // The editor needs a profile to put the layout in.
                        change(draft)
                        onOpenControlsLayoutEditor(selectedGame)
                    }
                },
                onDraftChange = change
            )
            GameSettingsManagerTab.MemoryCards -> item(key = "memory-cards") {
                val foreignCards = remember(manager.profiles, selectedGame.path) {
                    foreignDedicatedCardNames(manager.profiles.orEmpty(), selectedGame.path)
                }
                GameMemoryCardsSection(draft, foreignCards, change)
            }
        }
    }

    if (!television && games.isNotEmpty()) {
        GameSettingsPages(
            state = tabbed,
            modifier = Modifier
                .fillMaxSize()
                .background(MaterialTheme.colorScheme.background)
                .padding(navigationBarsHorizontalPaddingValues())
                .padding(top = stickyTabInset),
            bottomInset = bottomInset,
            header = {
                Column(
                    modifier = Modifier.fillMaxWidth().padding(horizontal = ScreenHorizontalPadding).padding(bottom = 12.dp),
                    verticalArrangement = Arrangement.spacedBy(16.dp)
                ) {
                    topBar()
                    if (neonThemeActive) NeonSystemBanner()
                    gameTitle()
                    gameSelector()
                }
            },
            editor = editor
        )
    } else {
        val selectedTab = tabbed.tabs.current
        val listState = rememberLazyListState()
        LaunchedEffect(selectedTab) { listState.scrollToItem(0) }
        val tabsPinned = rememberStickyTabHeaderPinned(listState, "game-settings-tabs")
        FadingLazyColumn(
            state = listState,
            modifier = Modifier
                .fillMaxSize()
                .background(MaterialTheme.colorScheme.background)
                .padding(navigationBarsHorizontalPaddingValues())
                .padding(top = stickyTabInset),
            contentPadding = PaddingValues(
                start = ScreenHorizontalPadding,
                end = ScreenHorizontalPadding,
                bottom = 24.dp + bottomInset
            ),
            verticalArrangement = Arrangement.spacedBy(16.dp)
        ) {
            item(key = "top-bar") { topBar() }
            if (neonThemeActive) item(key = "neon-banner") { NeonSystemBanner() }
            item(key = "game-title") { gameTitle() }
            if (games.isEmpty()) {
                item(key = "no-games") { NoGamesCard() }
                return@FadingLazyColumn
            }
            item(key = "games") { gameSelector() }
            stickyHeader(key = "game-settings-tabs") {
                StickyTabHeader(showDivider = tabsPinned, modifier = Modifier.bleed(ScreenHorizontalPadding)) {
                    GameSettingsManagerTabRow(pinned = tabsPinned, selectedTab = selectedTab, onSelected = tabbed.tabs::snapTo)
                }
            }
            editor(selectedTab)
        }
    }

    gameToDelete?.let { profile ->
        ConfirmDialog(
            title = stringResource(R.string.game_settings_manager_delete_title),
            text = stringResource(R.string.game_settings_manager_delete_desc, profile.gameTitle),
            confirm = stringResource(R.string.delete),
            onConfirm = { manager.delete(profile.gameKey) },
            onDismiss = { gameToDelete = null }
        )
    }
    if (askResetAll) {
        ConfirmDialog(
            title = stringResource(R.string.game_settings_manager_reset_all_title),
            text = stringResource(R.string.game_settings_manager_reset_all_desc),
            confirm = stringResource(R.string.game_settings_manager_reset_all_confirm),
            onConfirm = manager::deleteAll,
            onDismiss = { askResetAll = false }
        )
    }
}

/** On a phone or a tablet: the bar with the choice of a game scrolls away, the tabs stay and their pages are swiped. */
@Composable
private fun GameSettingsPages(
    state: TabbedScreenState<GameSettingsManagerTab>,
    modifier: Modifier,
    bottomInset: Dp,
    header: @Composable () -> Unit,
    editor: LazyListScope.(GameSettingsManagerTab) -> Unit
) {
    val scope = rememberCoroutineScope()
    val selectedFocus = remember { FocusRequester() }
    LaunchedEffect(state) { snapshotFlow { state.tabs.settled }.collect(state.tabs::rewindOthers) }
    ProvideGamepadShoulderActions(
        onPrevious = { state.tabs.turn(-1, scope, selectedFocus) },
        onNext = { state.tabs.turn(1, scope, selectedFocus) }
    )
    CollapsingHeaderLayout(
        state = state.bar,
        list = { state.tabs.list(state.tabs.current) },
        modifier = modifier,
        bar = header,
        strip = {
            StickyTabHeader(showDivider = state.bar.pinned) {
                PagedTabStrip(
                    state = state.tabs,
                    onSelected = { state.tabs.goTo(it, scope) },
                    label = { stringResource(it.title) },
                    icon = null,
                    selectedTabFocusRequester = selectedFocus,
                    shape = neonChipShape()
                )
            }
        },
        pages = {
            SwipedPages(state.tabs) { tab, pageModifier ->
                SwipedPageList(
                    list = state.tabs.list(tab),
                    modifier = pageModifier,
                    contentPadding = PaddingValues(
                        start = ScreenHorizontalPadding,
                        end = ScreenHorizontalPadding,
                        top = 16.dp,
                        bottom = 24.dp + bottomInset
                    ),
                    verticalArrangement = Arrangement.spacedBy(16.dp)
                ) {
                    editor(tab)
                }
            }
        }
    )
}

/** The menu of the top bar: the file with all profiles, and what deletes them. */
@Composable
private fun ManagerMenu(manager: GameSettingsManagerState, onDelete: (() -> Unit)?, onResetAll: () -> Unit) {
    val context = LocalContext.current
    val resources = LocalResources.current
    val scope = rememberCoroutineScope()
    fun run(success: Int, failure: Int, work: suspend () -> Boolean) {
        scope.launch {
            Toast.makeText(context, resources.getString(if (work()) success else failure), Toast.LENGTH_SHORT).show()
        }
    }
    val exporter = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/json")) { uri ->
        if (uri != null) {
            run(R.string.game_settings_manager_export_success, R.string.game_settings_manager_export_failure) {
                manager.exportTo(uri)
            }
        }
    }
    val importer = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) {
            run(R.string.game_settings_manager_import_success, R.string.game_settings_manager_import_failure) {
                manager.importFrom(uri)
            }
        }
    }
    var open by remember { mutableStateOf(false) }

    @Composable
    fun Entry(@StringRes title: Int, icon: ImageVector, deletes: Boolean = false, onClick: () -> Unit) {
        AppMenuItem(
            text = stringResource(title),
            icon = icon,
            danger = deletes,
            onClick = {
                open = false
                onClick()
            }
        )
    }
    Box {
        IconButton(onClick = { open = true }) {
            Icon(
                imageVector = Icons.Rounded.MoreVert,
                contentDescription = stringResource(R.string.settings_more_options),
                tint = MaterialTheme.colorScheme.onSurface
            )
        }
        AppMenu(expanded = open, onDismissRequest = { open = false }) {
            Entry(R.string.game_settings_manager_export_title, Icons.Rounded.Save) {
                exporter.safeLaunch("emucorer-game-settings.json") { context.showNoDocumentPickerMessage() }
            }
            Entry(R.string.game_settings_manager_import_title, Icons.Rounded.FolderOpen) {
                importer.safeLaunch(arrayOf("application/json", "*/*")) { context.showNoDocumentPickerMessage() }
            }
            AppMenuDivider()
            if (onDelete != null) Entry(R.string.delete, Icons.Rounded.DeleteOutline, deletes = true, onClick = onDelete)
            Entry(R.string.game_settings_manager_reset_all_title, Icons.Rounded.Restore, deletes = true, onClick = onResetAll)
        }
    }
}

@Composable
private fun SelectedGameTitle(game: GameItem?, onReset: () -> Unit) {
    Row(
        modifier = Modifier.fillMaxWidth(),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(12.dp)
    ) {
        Column(modifier = Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            Text(
                text = stringResource(R.string.game_settings_manager_choose_game),
                style = MaterialTheme.typography.headlineSmall.copy(fontWeight = FontWeight.Bold),
                color = MaterialTheme.colorScheme.onBackground
            )
            Text(
                text = game?.let { listOfNotNull(it.title, it.serial?.takeIf(String::isNotBlank)).joinToString("  /  ") }
                    ?: stringResource(R.string.game_settings_manager_no_games),
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis
            )
        }
        if (game != null) {
            IconButton(onClick = onReset) {
                Icon(
                    imageVector = Icons.Rounded.Restore,
                    contentDescription = stringResource(R.string.game_settings_manager_reset_game_title),
                    tint = MaterialTheme.colorScheme.primary,
                    modifier = Modifier.size(30.dp)
                )
            }
        }
    }
}

@Composable
private fun TabTitle(tab: GameSettingsManagerTab) {
    Column(modifier = Modifier.fillMaxWidth(), verticalArrangement = Arrangement.spacedBy(4.dp)) {
        Text(
            text = stringResource(tab.title),
            style = MaterialTheme.typography.headlineSmall.copy(fontWeight = FontWeight.Bold),
            color = MaterialTheme.colorScheme.onBackground
        )
        Text(
            text = stringResource(R.string.game_settings_manager_editor_desc),
            style = MaterialTheme.typography.bodyMedium,
            color = MaterialTheme.colorScheme.onSurfaceVariant
        )
    }
}

@Composable
private fun NoGamesCard() {
    Surface(
        modifier = Modifier.fillMaxWidth(),
        shape = neonShape(20.dp),
        tonalElevation = 1.dp,
        shadowElevation = 3.dp,
        color = MaterialTheme.colorScheme.surface,
        border = BorderStroke(1.dp, MaterialTheme.colorScheme.outlineVariant.copy(alpha = 0.7f))
    ) {
        Column(
            modifier = Modifier.fillMaxWidth().padding(22.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
            verticalArrangement = Arrangement.spacedBy(10.dp)
        ) {
            Text(
                text = stringResource(R.string.game_settings_manager_empty_title),
                style = MaterialTheme.typography.titleMedium.copy(fontWeight = FontWeight.Bold),
                color = MaterialTheme.colorScheme.onSurface,
                textAlign = TextAlign.Center
            )
            Text(
                text = stringResource(R.string.game_settings_manager_empty_desc),
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                textAlign = TextAlign.Center
            )
        }
    }
}

@Composable
private fun ConfirmDialog(title: String, text: String, confirm: String, onConfirm: () -> Unit, onDismiss: () -> Unit) {
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(title) },
        text = { Text(text) },
        confirmButton = {
            TextButton(
                onClick = {
                    onConfirm()
                    onDismiss()
                }
            ) { Text(confirm) }
        },
        dismissButton = { TextButton(onClick = onDismiss) { Text(stringResource(R.string.cancel)) } }
    )
}

@Composable
private fun GameSettingsManagerTabRow(
    pinned: Boolean,
    selectedTab: GameSettingsManagerTab,
    onSelected: (GameSettingsManagerTab) -> Unit
) {
    // On a TV, Back climbs from deep in a tab to the tabs first.
    val selectedFocus = remember { FocusRequester() }
    var inTabs by remember { mutableStateOf(false) }
    BackHandler(enabled = LocalPageFocused.current && pinned && !inTabs) { selectedFocus.requestFocus() }
    FadingLazyRow(
        modifier = Modifier.onFocusChanged { inTabs = it.hasFocus }.fillMaxWidth().tvFocusGroup(),
        horizontalArrangement = Arrangement.spacedBy(10.dp),
        contentPadding = PaddingValues(horizontal = ScreenHorizontalPadding)
    ) {
        items(GameSettingsManagerTab.entries, key = { it.name }) { tab ->
            val interactionSource = remember { MutableInteractionSource() }
            FilterChip(
                modifier = if (selectedTab == tab) Modifier.focusRequester(selectedFocus) else Modifier,
                shape = neonChipShape(),
                selected = selectedTab == tab,
                onClick = { onSelected(tab) },
                interactionSource = interactionSource,
                colors = premiumFilterChipColors(),
                label = { Text(stringResource(tab.title)) }
            )
        }
    }
}
