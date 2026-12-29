// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import android.widget.Toast
import androidx.activity.compose.BackHandler
import androidx.activity.compose.LocalActivity
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.asPaddingValues
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.navigationBars
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.material3.MaterialTheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.snapshotFlow
import androidx.compose.runtime.withFrameNanos
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalResources
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.lifecycle.viewmodel.compose.viewModel
import com.sbro.emucorer.R
import com.sbro.emucorer.core.GamepadManager
import com.sbro.emucorer.core.LocalTvUiEnvironment
import com.sbro.emucorer.ui.common.FadingLazyColumn
import com.sbro.emucorer.ui.common.ProvideGamepadShoulderActions
import com.sbro.emucorer.ui.common.RequestFocusOnResume
import com.sbro.emucorer.ui.common.StickyTabHeader
import com.sbro.emucorer.ui.common.appScreenTopPadding
import com.sbro.emucorer.ui.common.navigationBarsHorizontalPaddingValues
import com.sbro.emucorer.ui.common.rememberDebouncedClick
import com.sbro.emucorer.ui.common.rememberStickyTabHeaderPinned
import com.sbro.emucorer.ui.common.stickyTabTopInset
import com.sbro.emucorer.ui.emulation.SecondaryDisplaySettingsRows
import com.sbro.emucorer.ui.emulation.rememberSecondaryDisplay
import com.sbro.emucorer.ui.theme.ThemeMode
import com.sbro.emucorer.ui.theme.style.CircularProgressIndicator

/** The settings of the app. Every tab is in a file of its own; the pages beside the open one are made ahead. */
@Composable
fun SettingsScreen(
    initialTab: String = "general",
    onBackClick: (() -> Unit)? = null,
    onOpenLanguageScreen: (() -> Unit)? = null,
    onOpenMemoryCardManager: (() -> Unit)? = null,
    onOpenControlsLayoutEditor: (() -> Unit)? = null,
    onOpenFileManager: (() -> Unit)? = null,
    onOpenThemeManager: (() -> Unit)? = null,
    onOpenTouchControlCreator: (() -> Unit)? = null,
    viewModel: SettingsViewModel = viewModel()
) {
    val state by viewModel.uiState.collectAsState()
    SettingsMessages(state, viewModel)
    LaunchedEffect(state.isLoaded) {
        // The first snapshot can be lost to something else that wrote the state at the same moment.
        if (!state.isLoaded) viewModel.ensureSettingsLoaded()
    }
    val savedLook by viewModel.settingsLook.collectAsState()
    if (!state.isLoaded || savedLook == null) {
        Box(
            modifier = Modifier.fillMaxSize().background(MaterialTheme.colorScheme.background),
            contentAlignment = Alignment.Center
        ) { CircularProgressIndicator() }
        return
    }
    LaunchedEffect(Unit) { viewModel.checkMediatekCompatibilityNotice() }

    val secondaryDisplay = rememberSecondaryDisplay()
    val television = LocalTvUiEnvironment.current.enabled
    // The pager's position is the only record of the open tab, on a TV too, where nothing is swiped.
    val pages = rememberSettingsPagesState(initialTab.toSettingsTab(), direct = initialTab != "general")
    val tabsState = pages.tabs
    val look = if (television) SettingsLook.TABS else savedLook ?: SettingsLook.TABS
    val tabs = remember(secondaryDisplay != null, tabsState) {
        // The pages get them before they are laid out, so that a tab this device does not have never shows.
        SettingsTab.entries.filter { it != SettingsTab.DualScreen || secondaryDisplay != null }.also(tabsState::update)
    }
    // Null while nothing is searched for.
    var search by remember { mutableStateOf<String?>(null) }
    // The option a search result has just led to.
    var searchJump by remember { mutableStateOf<SettingsJump?>(null) }
    val scope = rememberCoroutineScope()
    fun openTab(tab: SettingsTab) {
        if (television) tabsState.snapTo(tab) else tabsState.goTo(tab, scope)
    }
    /** From outside the tabs: in the list of sections it opens the section too. */
    fun openSection(tab: SettingsTab) {
        if (look == SettingsLook.SECTIONS && !pages.sectionOpen) {
            tabsState.snapTo(tab)
            pages.openedDirectly = false
            pages.sectionOpen = true
        } else {
            openTab(tab)
        }
    }

    val tabFocus = remember { FocusRequester() }
    val focusTab = television || remember { GamepadManager.isGamepadConnected() }
    LaunchedEffect(tabsState, look, pages.sectionOpen, focusTab) {
        if (!focusTab || television || look == SettingsLook.SECTIONS && pages.sectionOpen) return@LaunchedEffect
        snapshotFlow { tabsState.current }.collect {
            withFrameNanos { }
            val _ = runCatching { tabFocus.requestFocus() }
        }
    }
    RequestFocusOnResume(
        focusRequester = tabFocus,
        enabled = focusTab && (look == SettingsLook.TABS || !pages.sectionOpen)
    )
    fun step(by: Int) {
        val index = tabs.indexOf(tabsState.aimedAt).coerceAtLeast(0)
        // From inside a page the focus goes up first, to the tabs.
        if (!television && look == SettingsLook.TABS) {
            val _ = runCatching { tabFocus.requestFocus() }
        }
        openTab(tabs[(index + by + tabs.size) % tabs.size])
        search = null
    }
    ProvideGamepadShoulderActions(
        enabled = search == null && (look == SettingsLook.TABS || pages.sectionOpen),
        onPrevious = { step(-1) },
        onNext = { step(1) }
    )

    val dialogs = rememberSaveable(saver = SettingsDialogs.Saver) { SettingsDialogs() }
    val pickers = rememberSettingsPickers(viewModel, dialogs)
    val openLanguages = rememberDebouncedClick(onClick = { onOpenLanguageScreen?.invoke() })
    val actions = remember(
        viewModel, dialogs, pickers, onOpenMemoryCardManager, onOpenControlsLayoutEditor, onOpenFileManager, onOpenThemeManager,
        onOpenTouchControlCreator
    ) {
        fun show(dialog: SettingsDialog): () -> Unit = { dialogs.open = dialog }
        SettingsActions(
            chooseBios = show(SettingsDialog.Bios),
            addGameFolder = pickers.gameFolder,
            chooseDataLocation = {
                viewModel.refreshEmulatorDataLocations()
                dialogs.open = SettingsDialog.DataLocation
            },
            pickBackground = pickers.background,
            pickSideArtwork = pickers.sideArtwork,
            pickFont = pickers.font,
            pickSound = pickers.sound,
            pickShaderPack = pickers.shaderPack,
            editCoverUrl = show(SettingsDialog.CoverUrl),
            editPatchUrl = show(SettingsDialog.PatchUrl),
            clearCovers = show(SettingsDialog.ClearCovers),
            resetCovers = show(SettingsDialog.ResetCovers),
            exportBackup = {
                dialogs.includeSaveStates = false
                dialogs.open = SettingsDialog.ExportBackup
            },
            importBackup = pickers.backupSource,
            openCloudBackup = show(SettingsDialog.CloudBackup),
            bindGamepad = { padIndex, actionId -> dialogs.binding = PendingBinding(padIndex, actionId) },
            assignGamepads = show(SettingsDialog.GamepadAssignment),
            openLanguages = openLanguages,
            openMemoryCards = onOpenMemoryCardManager,
            editControls = onOpenControlsLayoutEditor,
            openFiles = onOpenFileManager,
            openThemes = onOpenThemeManager,
            createTouchControl = onOpenTouchControlCreator,
            openPro = { openTab(SettingsTab.Pro) }
        )
    }

    // A shader pack can also be downloaded from the menu of a game.
    LaunchedEffect(tabsState) {
        snapshotFlow { tabsState.settled }.collect { tab ->
            if (tab == SettingsTab.Graphics) viewModel.refreshShaderPresets()
        }
    }
    val stickyTabInset = stickyTabTopInset()
    val topInset = (appScreenTopPadding() - stickyTabInset).coerceAtLeast(0.dp)
    val bottomInset = WindowInsets.navigationBars.asPaddingValues().calculateBottomPadding()
    val absentTitles = absentSettingTitles()
    val searchEntries = if (search != null) {
        rememberSettingsSearchEntries(secondaryDisplay != null).filterNot { it.titleRes in absentTitles }
    } else emptyList()
    var menuOpen by remember { mutableStateOf(false) }

    // What the open tab holds, as list items.
    val content: LazyListScope.(SettingsTab) -> Unit = { tab ->
        when (tab) {
            SettingsTab.General -> generalTab(state, viewModel, actions)
            SettingsTab.Graphics -> graphicsTab(state, viewModel, actions)
            SettingsTab.DualScreen -> if (secondaryDisplay != null) settingsPart("dual-screen") {
                SettingsSection(title = stringResource(R.string.settings_dual_screen_tab)) {
                    SecondaryDisplaySettingsRows(secondaryDisplay, Modifier.padding(horizontal = 16.dp))
                }
            }
            SettingsTab.Patches -> patchesTab(state, viewModel, actions)
            SettingsTab.Controls -> controlsTab(state, viewModel, actions)
            SettingsTab.Emulation -> emulationTab(state, viewModel)
            SettingsTab.Audio -> audioTab(state, viewModel)
            SettingsTab.Library -> libraryTab(state, viewModel, actions)
            SettingsTab.Customization -> customizationTab(state, viewModel, actions)
            SettingsTab.GameMenu -> gameMenuTab(state, viewModel)
            SettingsTab.Updates -> settingsPart("updates") {
                AppUpdateTab(state = state.appUpdate, onLoadReleaseHistory = { viewModel.loadAppReleaseHistory(force = it) })
            }
            SettingsTab.Pro -> settingsPart("pro") { ProTab(state, viewModel) }
            SettingsTab.About -> aboutTab(state)
        }
    }

    // A section another screen led to goes back to that screen; one opened here goes back to the list.
    val toSections = look == SettingsLook.SECTIONS && pages.sectionOpen && !pages.openedDirectly
    val closeSection = { pages.sectionOpen = false }
    BackHandler(enabled = toSections) { closeSection() }

    val sectionList = look == SettingsLook.SECTIONS && !pages.sectionOpen
    val topBar = @Composable {
        SettingsCompactTopBar(
            title = if (look == SettingsLook.SECTIONS && !sectionList) tabsState.current.label() else stringResource(R.string.settings_title),
            subtitle = when {
                television && search != null -> stringResource(R.string.settings_search_subtitle)
                sectionList -> stringResource(R.string.settings_sections_hint)
                look == SettingsLook.SECTIONS -> stringResource(R.string.settings_title)
                else -> tabsState.current.label()
            },
            topInset = topInset,
            onBackClick = if (toSections) closeSection else onBackClick,
            menuExpanded = menuOpen,
            onMenuExpandedChange = { menuOpen = it },
            onResetAllSettingsClick = {
                menuOpen = false
                dialogs.open = SettingsDialog.ResetAll
            },
            // On a phone the search comes up in a sheet of its own.
            searchEnabled = television && search != null,
            searchQuery = search.orEmpty(),
            onSearchEnabledChange = { search = if (it) "" else null },
            onSearchQueryChange = { search = it },
            menu = if (television) null else SettingsMenuActions(
                themes = onOpenThemeManager,
                language = openLanguages.takeIf { onOpenLanguageScreen != null },
                backup = actions.exportBackup,
                restore = actions.importBackup,
                drive = actions.openCloudBackup,
                updates = { openSection(SettingsTab.Updates) },
                about = { openSection(SettingsTab.About) },
                resetAll = { dialogs.open = SettingsDialog.ResetAll }
            ),
            look = if (television) null else look,
            onLookChange = { chosen ->
                // From the tabs to the list of sections, and back to the tab that was open in it.
                pages.sectionOpen = false
                pages.bar.show()
                viewModel.setSettingsLook(chosen)
            }
        )
    }

    Box(
        modifier = Modifier
            .fillMaxSize()
            .background(MaterialTheme.colorScheme.background)
            .padding(navigationBarsHorizontalPaddingValues())
    ) {
        if (television) {
            val selectedTab = tabsState.current
            val listState = rememberLazyListState()
            // Back from another page a TV shows the tab where it was left, the remote stands there.
            var shownTab by rememberSaveable { mutableStateOf("") }
            LaunchedEffect(selectedTab, search != null) {
                val returned = search == null && shownTab == selectedTab.name
                shownTab = selectedTab.name
                if (!returned) listState.scrollToItem(0)
            }
            val tabsPinned = rememberStickyTabHeaderPinned(listState, "settings-tabs")
            FadingLazyColumn(state = listState, modifier = Modifier.fillMaxSize().padding(top = stickyTabInset)) {
                item(key = "settings-top-bar") { topBar() }
                stickyHeader(key = "settings-tabs") {
                    StickyTabHeader(showDivider = tabsPinned) {
                        SettingsTabRow(
                            tabs = tabs,
                            selectedTab = selectedTab,
                            onSelected = ::openTab,
                            selectedTabFocusRequester = tabFocus
                        )
                    }
                }
                item(key = "settings-top-space") { Spacer(Modifier.height(12.dp)) }
                val query = search
                if (!query.isNullOrBlank()) {
                    settingsPart("search-results") {
                        SettingsSearchResults(query, searchEntries) { tab ->
                            openTab(tab)
                            search = null
                        }
                    }
                } else content(selectedTab)
                item(key = "settings-bottom-space") { Spacer(Modifier.height(10.dp + bottomInset).imePadding()) }
            }
        } else {
            SettingsPages(
                state = pages,
                look = look,
                onTab = ::openTab,
                onOpenSection = { tab ->
                    if (tab != tabsState.current) tabsState.snapTo(tab)
                    pages.openedDirectly = false
                    pages.sectionOpen = true
                },
                jump = searchJump,
                focusRequester = tabFocus,
                bottomInset = bottomInset,
                modifier = Modifier.fillMaxSize().padding(top = stickyTabInset),
                topBar = topBar,
                content = content
            )
        }
    }

    val query = search
    if (query != null && !television) {
        val found by viewModel.settingsFound.collectAsState()
        SettingsSearchSheet(
            query = query,
            onQueryChange = { search = it },
            hits = remember(searchEntries, query) { if (query.isBlank()) emptyList() else findSettings(searchEntries, query) },
            recent = found.mapNotNull { ref -> searchEntries.find { it.ref == ref } },
            names = remember(searchEntries) { searchEntries.map { it.title } },
            onForgetRecent = { viewModel.forgetFoundSettings() },
            onOpen = { entry ->
                tabsState.snapTo(entry.tab)
                pages.sectionOpen = true
                pages.openedDirectly = false
                searchJump = SettingsJump(entry.tab, entry.title)
                viewModel.rememberFoundSetting(entry.ref)
            },
            onDismiss = { search = null }
        )
    }

    SettingsDialogsHost(
        dialogs = dialogs,
        state = state,
        viewModel = viewModel,
        onChooseBios = pickers.bios,
        onExportBackup = pickers.backupTarget
    )
}

@Composable
private fun ProTab(state: SettingsUiState, viewModel: SettingsViewModel) {
    val activity = LocalActivity.current
    ProSettingsTab(
        state = state,
        onPurchase = { activity?.let { viewModel.purchasePro(it, source = "settings") } },
        onPurchaseTier = { tier -> activity?.let { viewModel.purchasePro(it, tier, "settings") } },
        onRestore = viewModel::restoreProPurchases,
        onApplyCrimson = { viewModel.setThemeMode(ThemeMode.PRO) }
    )
}

/** Short messages about what has just been done. */
@Composable
private fun SettingsMessages(state: SettingsUiState, viewModel: SettingsViewModel) {
    val patchCount = state.patchDatabaseMessageCount
    ShortMessage(state.proPurchaseMessageResId, onShown = viewModel::clearProPurchaseMessage)
    ShortMessage(state.customizationMessageResId, onShown = viewModel::clearCustomizationMessage)
    ShortMessage(state.shaderPackMessageResId, onShown = viewModel::clearShaderPackMessage)
    ShortMessage(state.patchDatabaseMessageResId, patchCount, viewModel::clearPatchDatabaseMessage)
}

@Composable
private fun ShortMessage(textRes: Int?, count: Int? = null, onShown: () -> Unit) {
    val context = LocalContext.current
    val resources = LocalResources.current
    LaunchedEffect(textRes, count) {
        if (textRes == null) return@LaunchedEffect
        val text = if (count != null) resources.getString(textRes, count) else resources.getString(textRes)
        Toast.makeText(context, text, Toast.LENGTH_SHORT).show()
        onShown()
    }
}
