// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import android.widget.Toast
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
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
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

/** The settings of the app. Every tab is in a file of its own and exists only while it is chosen. */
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
    if (!state.isLoaded) {
        Box(
            modifier = Modifier.fillMaxSize().background(MaterialTheme.colorScheme.background),
            contentAlignment = Alignment.Center
        ) { CircularProgressIndicator() }
        return
    }
    LaunchedEffect(Unit) { viewModel.checkMediatekCompatibilityNotice() }

    val secondaryDisplay = rememberSecondaryDisplay()
    val tabs = remember(secondaryDisplay != null) {
        SettingsTab.entries.filter { it != SettingsTab.DualScreen || secondaryDisplay != null }
    }
    var selectedTab by rememberSaveable(initialTab) { mutableStateOf(initialTab.toSettingsTab()) }
    LaunchedEffect(tabs) { if (selectedTab !in tabs) selectedTab = SettingsTab.General }
    // Null while nothing is searched for.
    var search by remember { mutableStateOf<String?>(null) }
    fun open(tab: SettingsTab) {
        selectedTab = tab
        search = null
    }

    val tabFocus = remember { FocusRequester() }
    val television = LocalTvUiEnvironment.current.enabled
    val focusTab = television || remember { GamepadManager.isGamepadConnected() }
    LaunchedEffect(selectedTab, focusTab) { if (focusTab && !television) tabFocus.requestFocus() }
    RequestFocusOnResume(focusRequester = tabFocus, enabled = focusTab)
    fun step(by: Int) = open(tabs[(tabs.indexOf(selectedTab).coerceAtLeast(0) + by + tabs.size) % tabs.size])
    ProvideGamepadShoulderActions(enabled = search == null, onPrevious = { step(-1) }, onNext = { step(1) })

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
            openPro = { selectedTab = SettingsTab.Pro }
        )
    }

    val listState = rememberLazyListState()
    // Back from another page a TV shows the tab where it was left, the remote stands there.
    var shownTab by rememberSaveable { mutableStateOf("") }
    LaunchedEffect(selectedTab, search != null) {
        val returned = television && search == null && shownTab == selectedTab.name
        shownTab = selectedTab.name
        if (!returned) listState.scrollToItem(0)
        // A shader pack can also be downloaded from the menu of a game.
        if (selectedTab == SettingsTab.Graphics) viewModel.refreshShaderPresets()
    }
    val stickyTabInset = stickyTabTopInset()
    val topInset = (appScreenTopPadding() - stickyTabInset).coerceAtLeast(0.dp)
    val bottomInset = WindowInsets.navigationBars.asPaddingValues().calculateBottomPadding()
    val tabsPinned = rememberStickyTabHeaderPinned(listState, "settings-tabs")
    val absentTitles = absentSettingTitles()
    val searchEntries = if (search != null) {
        rememberSettingsSearchEntries(secondaryDisplay != null).filterNot { it.titleRes in absentTitles }
    } else emptyList()
    var menuOpen by remember { mutableStateOf(false) }

    Box(
        modifier = Modifier
            .fillMaxSize()
            .background(MaterialTheme.colorScheme.background)
            .padding(navigationBarsHorizontalPaddingValues())
    ) {
        FadingLazyColumn(state = listState, modifier = Modifier.fillMaxSize().padding(top = stickyTabInset)) {
            item(key = "settings-top-bar") {
                SettingsCompactTopBar(
                    title = stringResource(R.string.settings_title),
                    subtitle = if (search != null) stringResource(R.string.settings_search_subtitle) else selectedTab.label(),
                    topInset = topInset,
                    onBackClick = onBackClick,
                    menuExpanded = menuOpen,
                    onMenuExpandedChange = { menuOpen = it },
                    onResetAllSettingsClick = {
                        menuOpen = false
                        dialogs.open = SettingsDialog.ResetAll
                    },
                    searchEnabled = search != null,
                    searchQuery = search.orEmpty(),
                    onSearchEnabledChange = { search = if (it) "" else null },
                    onSearchQueryChange = { search = it }
                )
            }
            stickyHeader(key = "settings-tabs") {
                StickyTabHeader(showDivider = tabsPinned) {
                    SettingsTabRow(
                        tabs = tabs,
                        selectedTab = selectedTab,
                        onSelected = { selectedTab = it },
                        selectedTabFocusRequester = tabFocus
                    )
                }
            }
            item(key = "settings-top-space") { Spacer(Modifier.height(12.dp)) }
            val query = search
            if (!query.isNullOrBlank()) {
                settingsPart("search-results") { SettingsSearchResults(query, searchEntries, ::open) }
            } else when (selectedTab) {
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
            item(key = "settings-bottom-space") { Spacer(Modifier.height(10.dp + bottomInset).imePadding()) }
        }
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
