// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.compose.material.icons.rounded.Swipe
import com.sbro.emucorer.data.DrawerItemId
import com.sbro.emucorer.data.HomeSwipes
import com.sbro.emucorer.core.LocalTvUiEnvironment
import android.app.Activity
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.ExitToApp
import androidx.compose.material.icons.rounded.Info
import androidx.compose.material.icons.rounded.Language
import androidx.compose.material.icons.rounded.Memory
import androidx.compose.material.icons.rounded.Palette
import androidx.compose.material.icons.rounded.PhoneAndroid
import androidx.compose.material.icons.rounded.Save
import androidx.compose.material.icons.rounded.ScreenRotation
import androidx.compose.material.icons.rounded.Search
import androidx.compose.material.icons.rounded.StayPrimaryPortrait
import androidx.compose.material.icons.rounded.Visibility
import androidx.compose.material3.MaterialTheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.lifecycle.viewmodel.compose.viewModel
import com.sbro.emucorer.R
import com.sbro.emucorer.core.TvInterfaceMode
import com.sbro.emucorer.core.TvUiPolicy
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.CustomThemeConfig
import com.sbro.emucorer.data.CustomThemeLibrary
import com.sbro.emucorer.data.theme.InstalledThemePackage
import com.sbro.emucorer.data.theme.ThemePackageRepository
import com.sbro.emucorer.ui.store.StoreEntryButton
import com.sbro.emucorer.ui.theme.ThemeMode

internal fun LazyListScope.generalTab(state: SettingsUiState, viewModel: SettingsViewModel, actions: SettingsActions) {
    settingsPart("general") { GeneralSection(state, viewModel, actions) }
}

/** What one swipe of the home screen opens, by the names the side menu gives the screens. */
@Composable
private fun HomeSwipeChoice(title: Int, chosen: DrawerItemId?, usual: DrawerItemId?, onChosen: (DrawerItemId?) -> Unit) {
    ChoiceSection(
        title = stringResource(title),
        options = HomeSwipes.TARGETS.mapIndexed { index, place -> index to drawerItemLabel(place) } +
            (-1 to stringResource(R.string.settings_gyro_off)),
        selectedValue = HomeSwipes.TARGETS.indexOf(chosen),
        onSelect = { onChosen(HomeSwipes.TARGETS.getOrNull(it)) },
        helpText = stringResource(R.string.settings_help_home_swipes),
        onResetToDefault = { onChosen(usual) }
    )
}

@Composable
private fun GeneralSection(state: SettingsUiState, viewModel: SettingsViewModel, actions: SettingsActions) {
    val context = LocalContext.current
    val floatingQuickActionsEnabled by viewModel.floatingQuickActionsEnabled.collectAsState()
    val showPatchMessages by viewModel.showPatchMessages.collectAsState()
    val memoryCardNotificationsEnabled by viewModel.memoryCardNotificationsEnabled.collectAsState()
    val orientationLock by viewModel.orientationLock.collectAsState()
    val homeSwipes by viewModel.homeSwipes.collectAsState()
    val emulationAllowsBothOrientations by viewModel.emulationAllowsBothOrientations.collectAsState()
    val touch = touchSettingsShown()
    val screenTurns = !LocalTvUiEnvironment.current.launchedFromTv
    SettingsSection(title = stringResource(R.string.settings_general_tab)) {
        SettingsItem(
            icon = Icons.Rounded.Language,
            label = stringResource(R.string.settings_language),
            value = languageLabel(state.languageTag),
            onClick = actions.openLanguages,
            helpText = stringResource(R.string.help_app_language),
            border = BorderStroke(
                width = 1.dp,
                color = MaterialTheme.colorScheme.outlineVariant.copy(alpha = 0.5f)
            )
        )
        val systemTelevision = remember(context) {
            TvUiPolicy.isSystemTelevision(context)
        }
        ChoiceSection(
            title = stringResource(R.string.settings_tv_interface),
            options = listOf(
                TvInterfaceMode.AUTO.preferenceValue to stringResource(R.string.settings_tv_interface_auto),
                TvInterfaceMode.STANDARD.preferenceValue to stringResource(R.string.settings_tv_interface_standard),
                TvInterfaceMode.TV.preferenceValue to stringResource(R.string.settings_tv_interface_tv)
            ),
            selectedValue = state.tvInterfaceMode.preferenceValue,
            onSelect = { value ->
                viewModel.setTvInterfaceMode(TvInterfaceMode.fromPreference(value))
            },
            helpText = stringResource(R.string.settings_help_tv_interface),
            onResetToDefault = { viewModel.setTvInterfaceMode(TvInterfaceMode.AUTO) }
        )
        SettingsInlineNote(
            stringResource(
                if (systemTelevision) {
                    R.string.settings_tv_interface_detected_tv
                } else {
                    R.string.settings_tv_interface_detected_standard
                }
            )
        )
        if (screenTurns) ChoiceSection(
            title = stringResource(R.string.settings_orientation_lock),
            options = listOf(
                AppPreferences.ORIENTATION_LOCK_AUTO to
                    stringResource(R.string.settings_orientation_lock_auto),
                AppPreferences.ORIENTATION_LOCK_PORTRAIT to
                    stringResource(R.string.settings_orientation_lock_portrait),
                AppPreferences.ORIENTATION_LOCK_LANDSCAPE to
                    stringResource(R.string.settings_orientation_lock_landscape)
            ),
            selectedValue = orientationLock,
            onSelect = viewModel::setOrientationLock,
            helpText = stringResource(R.string.settings_help_orientation_lock),
            onResetToDefault = {
                viewModel.setOrientationLock(AppPreferences.ORIENTATION_LOCK_AUTO)
            }
        )
        if (touch) {
            ToggleItem(
                icon = Icons.Rounded.Swipe,
                title = stringResource(R.string.settings_home_swipes),
                subtitle = stringResource(R.string.settings_home_swipes_desc),
                checked = homeSwipes.on,
                onCheckedChange = { viewModel.setHomeSwipes(homeSwipes.copy(on = it)) },
                helpText = stringResource(R.string.settings_help_home_swipes),
                onResetToDefault = { viewModel.setHomeSwipes(HomeSwipes()) }
            )
            if (homeSwipes.on) {
                HomeSwipeChoice(R.string.settings_home_swipe_left, homeSwipes.left, HomeSwipes().left) {
                    viewModel.setHomeSwipes(homeSwipes.copy(left = it))
                }
                HomeSwipeChoice(R.string.settings_home_swipe_right, homeSwipes.right, HomeSwipes().right) {
                    viewModel.setHomeSwipes(homeSwipes.copy(right = it))
                }
            }
        }
        val installedThemePackages by remember {
            ThemePackageRepository.getInstance(context)
        }.installed.collectAsState()
        val themePackageId by viewModel.themePackageId.collectAsState(initial = null)
        ThemeSelector(
            selected = state.themeMode,
            isProUnlocked = state.isProUnlocked,
            customThemeLibrary = state.customThemeLibrary,
            themePackages = installedThemePackages,
            activeThemePackageId = themePackageId,
            onSelected = viewModel::setThemeMode,
            onThemePackageSelected = { pkg ->
                if (pkg.spec.requiresPro && !state.isProUnlocked) {
                    (context as? Activity)?.let { viewModel.purchasePro(it, source = "theme_package") }
                } else {
                    viewModel.applyThemePackage(pkg.id, pkg.spec.requiresPro)
                }
            },
            onCustomThemeSelected = { themeId ->
                viewModel.saveCustomThemeLibrary(
                    state.customThemeLibrary.copy(activeThemeId = themeId),
                    activate = true
                )
            },
            onProLockedSelected = {
                (context as? Activity)?.let { viewModel.purchasePro(it, source = "settings") }
            }
        )
        StoreEntryButton(tab = "themes")
        LiveThemeBackgroundsToggle()
        SettingsItem(
            icon = Icons.Rounded.Palette,
            label = stringResource(R.string.settings_theme_manager),
            value = if (state.isProUnlocked) {
                if (state.customTheme.name == CustomThemeConfig.DEFAULT_NAME) {
                    stringResource(R.string.theme_manager_default_name)
                } else {
                    state.customTheme.name
                }
            } else {
                stringResource(R.string.settings_theme_manager_locked)
            },
            onClick = { actions.openThemes?.invoke() },
            helpText = stringResource(R.string.settings_theme_manager_desc),
            border = BorderStroke(
                1.dp,
                MaterialTheme.colorScheme.outlineVariant.copy(alpha = 0.55f)
            )
        )
        ToggleItem(
            icon = Icons.Rounded.StayPrimaryPortrait,
            title = stringResource(R.string.settings_keep_screen_on),
            subtitle = stringResource(R.string.settings_keep_screen_on_desc),
            checked = state.keepScreenOn,
            onCheckedChange = viewModel::setKeepScreenOn,
            helpText = stringResource(R.string.settings_help_keep_screen_on),
            onResetToDefault = { viewModel.setKeepScreenOn(SettingsDefaults.keepScreenOn) }
        )
        if (screenTurns) ToggleItem(
            icon = Icons.Rounded.ScreenRotation,
            title = stringResource(R.string.settings_emulation_both_orientations),
            subtitle = stringResource(R.string.settings_emulation_both_orientations_desc),
            checked = emulationAllowsBothOrientations,
            onCheckedChange = viewModel::setEmulationAllowsBothOrientations,
            helpText = stringResource(R.string.settings_help_emulation_both_orientations),
            onResetToDefault = { viewModel.setEmulationAllowsBothOrientations(false) }
        )
        if (screenTurns) ToggleItem(
            icon = Icons.Rounded.PhoneAndroid,
            title = stringResource(R.string.settings_respect_display_cutout),
            subtitle = stringResource(R.string.settings_respect_display_cutout_desc),
            checked = state.respectDisplayCutout,
            onCheckedChange = viewModel::setRespectDisplayCutout,
            helpText = stringResource(R.string.settings_help_respect_display_cutout),
            onResetToDefault = { viewModel.setRespectDisplayCutout(SettingsDefaults.respectDisplayCutout) }
        )
        ToggleItem(
            icon = Icons.Rounded.Info,
            title = stringResource(R.string.settings_show_patch_messages),
            subtitle = stringResource(R.string.settings_show_patch_messages_desc),
            checked = showPatchMessages,
            onCheckedChange = viewModel::setShowPatchMessages,
            helpText = stringResource(R.string.settings_help_show_patch_messages),
            onResetToDefault = { viewModel.setShowPatchMessages(false) }
        )
        ToggleItem(
            icon = Icons.AutoMirrored.Rounded.ExitToApp,
            title = stringResource(R.string.settings_back_button_exits_game),
            subtitle = stringResource(R.string.settings_back_button_exits_game_desc),
            checked = state.backButtonExitsGame,
            onCheckedChange = viewModel::setBackButtonExitsGame,
            helpText = stringResource(R.string.settings_help_back_button_exits_game),
            onResetToDefault = { viewModel.setBackButtonExitsGame(SettingsDefaults.backButtonExitsGame) }
        )
        ToggleItem(
            icon = Icons.Rounded.Save,
            title = stringResource(R.string.settings_confirm_save_load_actions),
            subtitle = stringResource(R.string.settings_confirm_save_load_actions_desc),
            checked = state.confirmSaveLoadActions,
            onCheckedChange = viewModel::setConfirmSaveLoadActions,
            helpText = stringResource(R.string.settings_help_confirm_save_load_actions),
            onResetToDefault = { viewModel.setConfirmSaveLoadActions(SettingsDefaults.confirmSaveLoadActions) }
        )
        ToggleItem(
            icon = Icons.Rounded.Memory,
            title = stringResource(R.string.settings_memory_card_notifications),
            subtitle = stringResource(R.string.settings_memory_card_notifications_desc),
            checked = memoryCardNotificationsEnabled,
            onCheckedChange = viewModel::setMemoryCardNotifications,
            helpText = stringResource(R.string.settings_help_memory_card_notifications),
            onResetToDefault = { viewModel.setMemoryCardNotifications(false) }
        )
        if (touch) ToggleItem(
            icon = Icons.Rounded.Save,
            title = stringResource(R.string.settings_floating_quick_actions),
            subtitle = stringResource(R.string.settings_floating_quick_actions_desc),
            checked = floatingQuickActionsEnabled,
            onCheckedChange = viewModel::setFloatingQuickActionsEnabled,
            helpText = stringResource(R.string.settings_help_floating_quick_actions),
            onResetToDefault = { viewModel.setFloatingQuickActionsEnabled(false) }
        )
        ToggleItem(
            icon = Icons.Rounded.Visibility,
            title = stringResource(R.string.settings_show_recent_games),
            subtitle = stringResource(R.string.settings_show_recent_games_desc),
            checked = state.showRecentGames,
            onCheckedChange = viewModel::setShowRecentGames,
            helpText = stringResource(R.string.settings_help_recent_games),
            onResetToDefault = { viewModel.setShowRecentGames(SettingsDefaults.showRecentGames) }
        )
        ToggleItem(
            icon = Icons.Rounded.Search,
            title = stringResource(R.string.settings_show_home_search),
            subtitle = stringResource(R.string.settings_show_home_search_desc),
            checked = state.showHomeSearch,
            onCheckedChange = viewModel::setShowHomeSearch,
            helpText = stringResource(R.string.settings_help_home_search),
            onResetToDefault = { viewModel.setShowHomeSearch(SettingsDefaults.showHomeSearch) }
        )
        ToggleItem(
            icon = Icons.Rounded.Language,
            title = stringResource(R.string.settings_prefer_english_game_titles),
            subtitle = stringResource(R.string.settings_prefer_english_game_titles_desc),
            checked = state.preferEnglishGameTitles,
            onCheckedChange = viewModel::setPreferEnglishGameTitles,
            helpText = stringResource(R.string.settings_help_prefer_english_game_titles),
            onResetToDefault = { viewModel.setPreferEnglishGameTitles(SettingsDefaults.preferEnglishGameTitles) }
        )
    }
}

@Composable
private fun ThemeSelector(
    selected: ThemeMode,
    isProUnlocked: Boolean,
    customThemeLibrary: CustomThemeLibrary,
    themePackages: List<InstalledThemePackage>,
    activeThemePackageId: String?,
    onSelected: (ThemeMode) -> Unit,
    onThemePackageSelected: (InstalledThemePackage) -> Unit,
    onCustomThemeSelected: (String) -> Unit,
    onProLockedSelected: () -> Unit
) {
    val customThemes = customThemeLibrary.sanitized().themes
    val customThemeOptionStart = 100
    val neonThemeOptionValue = 50
    val packageOptionStart = 1000
    val supportedPackages = themePackages.filter { it.isSupported }
    val localeTag = LocalConfiguration.current.locales[0]?.language ?: "en"
    val defaultThemeName = stringResource(R.string.theme_manager_default_name)
    val options = buildList {
        add(0 to stringResource(R.string.settings_theme_system))
        add(1 to stringResource(R.string.settings_theme_light))
        add(2 to stringResource(R.string.settings_theme_dark))
        add(neonThemeOptionValue to stringResource(R.string.settings_theme_neon))
        add(
            3 to if (isProUnlocked) {
                stringResource(R.string.settings_theme_pro)
            } else {
                stringResource(R.string.settings_theme_pro_locked)
            }
        )
        customThemes.forEachIndexed { index, savedTheme ->
            val name = savedTheme.config.name
                .takeUnless { it == CustomThemeConfig.DEFAULT_NAME }
                ?: defaultThemeName
            add((customThemeOptionStart + index) to name)
        }
        supportedPackages.forEachIndexed { index, pkg ->
            val name = pkg.spec.displayName(localeTag)
            add((packageOptionStart + index) to if (pkg.spec.requiresPro && !isProUnlocked) "$name (Pro)" else name)
        }
    }
    val activeCustomThemeIndex = customThemes.indexOfFirst {
        it.id == customThemeLibrary.activeThemeId
    }

    ChoiceSection(
        title = stringResource(R.string.settings_theme),
        helpText = stringResource(R.string.help_app_theme),
        options = options,
        selectedValue = when (selected) {
            ThemeMode.SYSTEM -> 0
            ThemeMode.LIGHT -> 1
            ThemeMode.DARK -> 2
            ThemeMode.PRO -> 3
            ThemeMode.NEON -> neonThemeOptionValue
            ThemeMode.CUSTOM -> if (activeCustomThemeIndex >= 0) {
                customThemeOptionStart + activeCustomThemeIndex
            } else {
                -1
            }
            ThemeMode.PACKAGE -> supportedPackages.indexOfFirst { it.id == activeThemePackageId }
                .let { index -> if (index >= 0) packageOptionStart + index else -1 }
        },
        onResetToDefault = { onSelected(ThemeMode.SYSTEM) },
        onSelect = { value ->
            when (value) {
                1 -> onSelected(ThemeMode.LIGHT)
                2 -> onSelected(ThemeMode.DARK)
                neonThemeOptionValue -> onSelected(ThemeMode.NEON)
                3 -> if (isProUnlocked) onSelected(ThemeMode.PRO) else onProLockedSelected()
                in customThemeOptionStart until customThemeOptionStart + customThemes.size -> {
                    if (isProUnlocked) {
                        onCustomThemeSelected(customThemes[value - customThemeOptionStart].id)
                    } else {
                        onProLockedSelected()
                    }
                }
                in packageOptionStart until packageOptionStart + supportedPackages.size -> {
                    onThemePackageSelected(supportedPackages[value - packageOptionStart])
                }
                else -> onSelected(ThemeMode.SYSTEM)
            }
        }
    )
}
