// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.compose.material.icons.rounded.ViewCarousel
import com.sbro.emucorer.core.staysWhenScaled
import com.sbro.emucorer.ui.common.tvChosen
import androidx.compose.foundation.selection.toggleable
import com.sbro.emucorer.core.LocalTvUiEnvironment
import com.sbro.emucorer.ui.common.NameAndChoices
import androidx.compose.ui.semantics.Role
import com.sbro.emucorer.ui.common.focusFrame
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.VolumeUp
import androidx.compose.material.icons.rounded.DeleteOutline
import androidx.compose.material.icons.rounded.Description
import androidx.compose.material.icons.rounded.DeveloperBoard
import androidx.compose.material.icons.rounded.FolderOpen
import androidx.compose.material.icons.rounded.FolderZip
import androidx.compose.material.icons.rounded.FormatSize
import androidx.compose.material.icons.rounded.ZoomOutMap
import androidx.compose.material.icons.rounded.Forum
import androidx.compose.material.icons.rounded.Gamepad
import androidx.compose.material.icons.rounded.GraphicEq
import androidx.compose.material.icons.rounded.Home
import androidx.compose.material.icons.rounded.Lock
import androidx.compose.material.icons.rounded.Newspaper
import androidx.compose.material.icons.rounded.Person
import androidx.compose.material.icons.rounded.PlayArrow
import androidx.compose.material.icons.rounded.RateReview
import androidx.compose.material.icons.rounded.Restore
import androidx.compose.material.icons.rounded.Save
import androidx.compose.material.icons.rounded.Search
import androidx.compose.material.icons.rounded.Settings
import androidx.compose.material.icons.rounded.SportsEsports
import androidx.compose.material.icons.rounded.Star
import androidx.compose.material.icons.rounded.SwapVert
import androidx.compose.material.icons.rounded.Timer
import androidx.compose.material.icons.rounded.TouchApp
import androidx.compose.material.icons.rounded.Tune
import androidx.compose.material.icons.rounded.Visibility
import androidx.compose.material.icons.rounded.Wallpaper
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.getValue
import androidx.compose.runtime.produceState
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalWindowInfo
import androidx.compose.ui.res.pluralStringResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.lifecycle.viewmodel.compose.viewModel
import coil3.compose.AsyncImage
import com.sbro.emucorer.R
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import com.sbro.emucorer.ui.theme.style.IconButton
import androidx.compose.foundation.clickable
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.animation.fadeOut
import androidx.compose.animation.fadeIn
import androidx.compose.animation.shrinkVertically
import androidx.compose.animation.expandVertically
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.material.icons.rounded.KeyboardArrowDown
import androidx.compose.material.icons.rounded.KeyboardArrowUp
import androidx.compose.material.icons.rounded.Apps
import com.sbro.emucorer.data.DrawerGroupId
import com.sbro.emucorer.ui.memorycards.MemoryCardIcon
import com.sbro.emucorer.core.UiSoundManager
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.CustomTouchControlLibrary
import com.sbro.emucorer.data.DrawerItemId
import com.sbro.emucorer.data.DrawerVisualStyle
import com.sbro.emucorer.data.EmulationSideArtwork
import com.sbro.emucorer.data.EmulationSideArtworkRepository
import com.sbro.emucorer.data.HomeBackgroundPreset
import com.sbro.emucorer.data.HomeBackgroundRepository
import com.sbro.emucorer.data.HomeBackgroundType
import com.sbro.emucorer.data.TouchControlPressEffect
import com.sbro.emucorer.data.UiSoundKind
import com.sbro.emucorer.data.UiSoundPresets
import com.sbro.emucorer.data.UiSoundSettings
import com.sbro.emucorer.data.store.StoreKind
import com.sbro.emucorer.data.store.StoreSoundPacks
import com.sbro.emucorer.data.store.StoreWallpapers
import com.sbro.emucorer.ui.common.EmulationSideArtworkOverlay
import com.sbro.emucorer.ui.common.EmulationSideArtworkThumbnail
import com.sbro.emucorer.ui.common.FadingLazyRow
import com.sbro.emucorer.ui.common.GameCoverAspectRatio
import com.sbro.emucorer.ui.common.LocalControlSkin
import com.sbro.emucorer.ui.common.ProPromoCard
import com.sbro.emucorer.ui.common.ProPromoVariant
import com.sbro.emucorer.ui.common.TitleWithHelp
import com.sbro.emucorer.ui.common.VectorAnalogStick
import com.sbro.emucorer.ui.common.VectorOverlayButton
import com.sbro.emucorer.ui.common.calculateSideArtworkPreviewLayout
import com.sbro.emucorer.ui.common.premiumFilterChipColors
import com.sbro.emucorer.ui.common.rememberAppliedControlSkin
import com.sbro.emucorer.ui.common.tvFocusGroup
import com.sbro.emucorer.ui.customization.HomeBackgroundMedia
import com.sbro.emucorer.ui.home.calculateHomeGridColumnCount
import com.sbro.emucorer.ui.store.StoreEntryButton
import com.sbro.emucorer.ui.theme.ScreenHorizontalPadding
import com.sbro.emucorer.ui.theme.neon.neonChipShape
import com.sbro.emucorer.ui.theme.neon.neonShape
import com.sbro.emucorer.ui.theme.style.FilterChip
import com.sbro.emucorer.ui.theme.style.Surface
import com.sbro.emucorer.ui.theme.style.Switch
import kotlin.math.roundToInt
import androidx.annotation.StringRes
import androidx.compose.material.icons.automirrored.rounded.OpenInNew
import androidx.compose.material.icons.rounded.AutoAwesome
import androidx.compose.material.icons.rounded.Layers
import androidx.compose.material.icons.rounded.Speed
import androidx.compose.material.icons.rounded.Swipe
import com.sbro.emucorer.core.AnimationSpeeds
import com.sbro.emucorer.core.MotionKind
import com.sbro.emucorer.ui.theme.style.CircularProgressIndicator

internal fun LazyListScope.customizationTab(state: SettingsUiState, viewModel: SettingsViewModel, actions: SettingsActions) {
    settingsPart("customization-pro") {
        ProPromoCard(
            variant = ProPromoVariant.THEMES,
            modifier = Modifier.padding(horizontal = ScreenHorizontalPadding),
            onLearnMore = actions.openPro
        )
    }
    settingsPart("customization-preview") { CustomizationPreviewSection(state) }
    settingsPart("customization-library") { HomeLibraryLookSection(state, viewModel) }
    settingsPart("customization-background") { HomeBackgroundSection(state, viewModel, actions) }
    settingsPart("customization-side-artwork") { SideArtworkSection(state, viewModel, actions) }
    settingsPart("customization-drawer") { DrawerSection(state, viewModel) }
    settingsPart("customization-touch") { TouchControlLooksSection(state, viewModel, actions) }
    settingsPart("customization-text") { AppTextSection(state, viewModel, actions) }
    settingsPart("customization-animations") { AnimationSection(state, viewModel) }
    settingsPart("customization-music") { BackgroundMusicSection(state, viewModel, actions) }
    settingsPart("customization-click") { ClickSoundSection(state, viewModel, actions) }
    settingsPart("customization-menu-sound") { GameMenuSoundSection(state, viewModel, actions) }
    settingsPart("customization-reset") { CustomizationResetSection(viewModel) }
}

@Composable
private fun CustomizationPreviewSection(state: SettingsUiState) {
    val context = LocalContext.current
    val density = LocalDensity.current
    val windowSize = LocalWindowInfo.current.containerSize
    val windowWidthDp = with(density) { windowSize.width.toDp().value.roundToInt() }.coerceAtLeast(1)
    val windowHeightDp = with(density) { windowSize.height.toDp().value.roundToInt() }.coerceAtLeast(1)
    val previewColumns = calculateHomeGridColumnCount(
        screenWidthDp = windowWidthDp,
        screenHeightDp = windowHeightDp,
        smallestScreenWidthDp = minOf(windowWidthDp, windowHeightDp),
        gridScale = state.homeGridScale
    )
    val backgroundRepository = remember(context) { HomeBackgroundRepository(context) }
    val backgroundFile = backgroundRepository.existingFile(state.homeBackgroundType)
    SettingsSection(title = stringResource(R.string.settings_customization_preview)) {
        Surface(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 16.dp)
                .height(210.dp),
            shape = neonShape(22.dp),
            color = MaterialTheme.colorScheme.background,
            border = BorderStroke(1.dp, MaterialTheme.colorScheme.outlineVariant.copy(alpha = 0.7f))
        ) {
            Box(modifier = Modifier.fillMaxSize()) {
                HomeBackgroundMedia(
                    type = state.homeBackgroundType,
                    file = backgroundFile,
                    preset = state.homeBackgroundPreset,
                    revision = state.homeBackgroundRevision,
                    modifier = Modifier.fillMaxSize()
                )
                if (state.homeBackgroundType != HomeBackgroundType.NONE) {
                    Box(
                        modifier = Modifier
                            .fillMaxSize()
                            .background(
                                MaterialTheme.colorScheme.background.copy(
                                    alpha = state.homeBackgroundDim / 100f
                                )
                            )
                    )
                }
                Column(
                    modifier = Modifier
                        .fillMaxSize()
                        .padding(16.dp),
                    verticalArrangement = Arrangement.spacedBy(10.dp)
                ) {
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                        verticalAlignment = Alignment.CenterVertically
                    ) {
                        Text(
                            text = stringResource(R.string.app_name),
                            modifier = Modifier.weight(1f),
                            style = MaterialTheme.typography.titleLarge.copy(fontWeight = FontWeight.Bold),
                            color = MaterialTheme.colorScheme.onBackground,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis
                        )
                        Surface(
                            shape = neonShape(999.dp),
                            color = MaterialTheme.colorScheme.primaryContainer.copy(alpha = 0.9f),
                            border = BorderStroke(
                                1.dp,
                                MaterialTheme.colorScheme.primary.copy(alpha = 0.38f)
                            )
                        ) {
                            Text(
                                text = pluralStringResource(
                                    R.plurals.settings_customization_games_per_row,
                                    previewColumns,
                                    previewColumns
                                ),
                                modifier = Modifier.padding(horizontal = 10.dp, vertical = 5.dp),
                                style = MaterialTheme.typography.labelSmall.copy(fontWeight = FontWeight.Bold),
                                color = MaterialTheme.colorScheme.onPrimaryContainer
                            )
                        }
                    }
                    Text(
                        text = stringResource(R.string.settings_customization_preview_caption),
                        modifier = Modifier.fillMaxWidth(),
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onBackground.copy(alpha = 0.78f),
                        maxLines = 2,
                        overflow = TextOverflow.Ellipsis
                    )
                    Row(
                        modifier = Modifier
                            .weight(1f)
                            .fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(6.dp, Alignment.CenterHorizontally),
                        verticalAlignment = Alignment.Bottom
                    ) {
                        repeat(previewColumns) { index ->
                            Surface(
                                modifier = Modifier
                                    .width(52.dp * state.homeGridScale)
                                    .aspectRatio(GameCoverAspectRatio),
                                shape = neonShape(10.dp),
                                color = when (index % 3) {
                                    0 -> MaterialTheme.colorScheme.primaryContainer.copy(alpha = 0.92f)
                                    1 -> MaterialTheme.colorScheme.secondaryContainer.copy(alpha = 0.92f)
                                    else -> MaterialTheme.colorScheme.tertiaryContainer.copy(alpha = 0.92f)
                                },
                                border = BorderStroke(
                                    1.dp,
                                    MaterialTheme.colorScheme.outlineVariant.copy(alpha = 0.7f)
                                )
                            ) {
                                Column(
                                    modifier = Modifier.padding(6.dp),
                                    verticalArrangement = Arrangement.Bottom
                                ) {
                                    Spacer(modifier = Modifier.weight(1f))
                                    Box(
                                        modifier = Modifier
                                            .fillMaxWidth(0.78f)
                                            .height(3.dp)
                                            .clip(neonShape(999.dp))
                                            .background(MaterialTheme.colorScheme.onSurface.copy(alpha = 0.32f))
                                    )
                                    Spacer(modifier = Modifier.height(3.dp))
                                    Box(
                                        modifier = Modifier
                                            .fillMaxWidth(0.52f)
                                            .height(2.dp)
                                            .clip(neonShape(999.dp))
                                            .background(MaterialTheme.colorScheme.onSurface.copy(alpha = 0.2f))
                                    )
                                }
                            }
                        }
                    }
                }
                if (state.isBackgroundImporting) {
                    Box(
                        modifier = Modifier
                            .fillMaxSize()
                            .background(MaterialTheme.colorScheme.scrim.copy(alpha = 0.35f)),
                        contentAlignment = Alignment.Center
                    ) {
                        CircularProgressIndicator()
                    }
                }
            }
        }
    }
}

@Composable
private fun HomeLibraryLookSection(state: SettingsUiState, viewModel: SettingsViewModel) {
    SettingsSection(title = stringResource(R.string.settings_customization_library_section)) {
        SliderItem(
            icon = Icons.Rounded.Wallpaper,
            title = stringResource(R.string.settings_customization_grid_size),
            subtitle = "",
            value = state.homeGridScale,
            range = AppPreferences.MIN_HOME_GRID_SCALE..AppPreferences.MAX_HOME_GRID_SCALE,
            steps = 19,
            onValueChange = viewModel::setHomeGridScale,
            valueLabel = { "${(it * 100).roundToInt()}%" },
            helpText = stringResource(R.string.settings_customization_grid_size_help),
            onResetToDefault = {
                viewModel.setHomeGridScale(AppPreferences.DEFAULT_HOME_GRID_SCALE)
            }
        )
    }
}

@Composable
private fun HomeBackgroundSection(state: SettingsUiState, viewModel: SettingsViewModel, actions: SettingsActions) {
    val backgroundLabel = when (state.homeBackgroundType) {
        HomeBackgroundType.NONE -> stringResource(R.string.settings_customization_background_none)
        HomeBackgroundType.IMAGE -> stringResource(R.string.settings_customization_background_image)
        HomeBackgroundType.GIF -> stringResource(R.string.settings_customization_background_gif)
        HomeBackgroundType.VIDEO -> stringResource(R.string.settings_customization_background_video)
        HomeBackgroundType.BUILT_IN -> homeBackgroundPresetLabel(state.homeBackgroundPreset)
    }
    val context = LocalContext.current
    val chooseHubItem = rememberHubChooser()
    val wallpapers = rememberHubChoices(StoreKind.WALLPAPER) { app, id -> StoreWallpapers.image(app, id) }
    val appliedWallpaperId by produceState<String?>(null, wallpapers, state.homeBackgroundType, state.homeBackgroundRevision) {
        value = StoreWallpapers.appliedId(context, state.homeBackgroundType)
    }
    SettingsSection(title = stringResource(R.string.settings_customization_background_section)) {
        Text(
            text = stringResource(R.string.settings_customization_background_presets),
            modifier = Modifier.padding(horizontal = 16.dp, vertical = 4.dp),
            style = MaterialTheme.typography.titleSmall.copy(fontWeight = FontWeight.Bold),
            color = MaterialTheme.colorScheme.onSurface
        )
        FadingLazyRow(
            modifier = Modifier.fillMaxWidth().tvFocusGroup(),
            contentPadding = PaddingValues(horizontal = 16.dp, vertical = 8.dp),
            horizontalArrangement = Arrangement.spacedBy(10.dp)
        ) {
            // No keys: with them the row would keep the first built-in picture in place and hide the Hub ones before it.
            items(wallpapers.orEmpty()) { wallpaper ->
                HomeBackgroundCard(
                    label = wallpaper.name,
                    selected = wallpaper.id == appliedWallpaperId,
                    onClick = { chooseHubItem(wallpaper, null) }
                ) {
                    AsyncImage(
                        model = wallpaper.content,
                        contentDescription = null,
                        contentScale = ContentScale.Crop,
                        modifier = Modifier.fillMaxSize()
                    )
                }
            }
            items(HomeBackgroundPreset.entries) { preset ->
                HomeBackgroundCard(
                    label = homeBackgroundPresetLabel(preset),
                    selected = state.homeBackgroundType == HomeBackgroundType.BUILT_IN && state.homeBackgroundPreset == preset,
                    onClick = { viewModel.setHomeBackgroundPreset(preset) }
                ) {
                    HomeBackgroundMedia(
                        type = HomeBackgroundType.BUILT_IN,
                        file = null,
                        preset = preset,
                        modifier = Modifier.fillMaxSize()
                    )
                }
            }
        }
        StoreEntryButton(tab = "wallpapers")
        SettingsItem(
            icon = Icons.Rounded.Wallpaper,
            label = stringResource(R.string.settings_customization_background),
            value = backgroundLabel,
            onClick = actions.pickBackground,
            helpText = stringResource(R.string.settings_customization_background_help)
        )
        if (state.homeBackgroundType != HomeBackgroundType.NONE) {
            SliderItem(
                icon = Icons.Rounded.Visibility,
                title = stringResource(R.string.settings_customization_background_dim),
                subtitle = "",
                value = state.homeBackgroundDim.toFloat(),
                range = 0f..85f,
                steps = 16,
                onValueChange = { viewModel.setHomeBackgroundDim(it.roundToInt()) },
                helpText = stringResource(R.string.help_app_background_dim),
                valueLabel = { "${it.roundToInt()}%" },
                onResetToDefault = {
                    viewModel.setHomeBackgroundDim(AppPreferences.DEFAULT_HOME_BACKGROUND_DIM)
                }
            )
            SettingsItem(
                icon = Icons.Rounded.DeleteOutline,
                label = stringResource(R.string.settings_customization_remove_background),
                value = stringResource(R.string.settings_customization_remove_background_desc),
                onClick = viewModel::clearHomeBackground
            )
        }
    }
}

@Composable
private fun SideArtworkSection(state: SettingsUiState, viewModel: SettingsViewModel, actions: SettingsActions) {
    val context = LocalContext.current
    val density = LocalDensity.current
    val windowSize = LocalWindowInfo.current.containerSize
    val windowWidthDp = with(density) { windowSize.width.toDp().value.roundToInt() }.coerceAtLeast(1)
    val windowHeightDp = with(density) { windowSize.height.toDp().value.roundToInt() }.coerceAtLeast(1)
    val sideArtworkPreviewLayout = calculateSideArtworkPreviewLayout(windowWidthDp, windowHeightDp)
    val sideArtworkRepository = remember(context) { EmulationSideArtworkRepository(context) }
    val hasCustomSideArtwork = sideArtworkRepository.existingCustomFile() != null
    val sideArtworkOptions = listOf(
        EmulationSideArtwork.NONE.preferenceValue to stringResource(R.string.settings_customization_side_artwork_none),
        EmulationSideArtwork.OLYMPUS.preferenceValue to stringResource(R.string.settings_customization_side_artwork_olympus),
        EmulationSideArtwork.NIGHT_RACING.preferenceValue to stringResource(R.string.settings_customization_side_artwork_night_racing),
        EmulationSideArtwork.JUNGLE.preferenceValue to stringResource(R.string.settings_customization_side_artwork_jungle),
        EmulationSideArtwork.COLOSSUS.preferenceValue to stringResource(R.string.settings_customization_side_artwork_colossus),
        EmulationSideArtwork.GOTHIC.preferenceValue to stringResource(R.string.settings_customization_side_artwork_gothic),
        EmulationSideArtwork.STEALTH.preferenceValue to stringResource(R.string.settings_customization_side_artwork_stealth),
        EmulationSideArtwork.SAMURAI.preferenceValue to stringResource(R.string.settings_customization_side_artwork_samurai),
        EmulationSideArtwork.WEST_COAST.preferenceValue to stringResource(R.string.settings_customization_side_artwork_west_coast),
        EmulationSideArtwork.CRYSTAL.preferenceValue to stringResource(R.string.settings_customization_side_artwork_crystal)
    ) + if (hasCustomSideArtwork) {
        listOf(EmulationSideArtwork.CUSTOM.preferenceValue to stringResource(R.string.settings_customization_side_artwork_custom))
    } else {
        emptyList()
    }
    SettingsSection(title = stringResource(R.string.settings_customization_side_artwork_section)) {
        Surface(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 16.dp)
                .height(sideArtworkPreviewLayout.heightDp.dp),
            shape = neonShape(18.dp),
            color = Color.Black,
            border = BorderStroke(1.dp, MaterialTheme.colorScheme.outlineVariant.copy(alpha = 0.7f))
        ) {
            Box(modifier = Modifier.fillMaxSize()) {
                EmulationSideArtworkOverlay(
                    artwork = state.emulationSideArtwork,
                    revision = state.emulationSideArtworkRevision,
                    aspectRatioMode = 2,
                    modifier = Modifier.fillMaxSize(),
                    preview = true,
                    previewContentFraction = sideArtworkPreviewLayout.contentFraction,
                    dimPercent = state.emulationSideArtworkDim
                )
                Box(
                    modifier = Modifier
                        .fillMaxHeight()
                        .fillMaxWidth(sideArtworkPreviewLayout.contentFraction)
                        .align(Alignment.Center)
                        .background(
                            Brush.linearGradient(
                                listOf(Color(0xFF071A33), Color(0xFF142B46), Color(0xFF301B46), Color(0xFF081524))
                            )
                        )
                        .background(
                            Brush.radialGradient(
                                colors = listOf(Color(0xFF4A86E8).copy(alpha = 0.24f), Color.Transparent)
                            )
                        ),
                    contentAlignment = Alignment.Center
                ) {
                    Column(
                        modifier = Modifier.padding(horizontal = 12.dp),
                        horizontalAlignment = Alignment.CenterHorizontally,
                        verticalArrangement = Arrangement.spacedBy(6.dp)
                    ) {
                        Icon(
                            imageVector = Icons.Rounded.Gamepad,
                            contentDescription = null,
                            modifier = Modifier.size(30.dp),
                            tint = Color.White.copy(alpha = 0.72f)
                        )
                        Text(
                            text = stringResource(R.string.settings_customization_side_artwork_preview),
                            textAlign = TextAlign.Center,
                            color = Color.White.copy(alpha = 0.88f),
                            style = MaterialTheme.typography.labelMedium.copy(fontWeight = FontWeight.Bold)
                        )
                    }
                }
                if (state.isSideArtworkImporting) {
                    Box(
                        modifier = Modifier
                            .fillMaxSize()
                            .background(MaterialTheme.colorScheme.scrim.copy(alpha = 0.45f)),
                        contentAlignment = Alignment.Center
                    ) {
                        CircularProgressIndicator()
                    }
                }
            }
        }
        SideArtworkPicker(
            title = stringResource(R.string.settings_customization_side_artwork),
            options = sideArtworkOptions,
            selectedValue = state.emulationSideArtwork.preferenceValue,
            revision = state.emulationSideArtworkRevision,
            onSelect = { value ->
                viewModel.setEmulationSideArtwork(EmulationSideArtwork.fromPreference(value))
            },
            helpText = stringResource(R.string.settings_customization_side_artwork_help)
        )
        if (state.emulationSideArtwork != EmulationSideArtwork.NONE) {
            SliderItem(
                icon = Icons.Rounded.Visibility,
                title = stringResource(R.string.settings_customization_background_dim),
                subtitle = "",
                value = state.emulationSideArtworkDim.toFloat(),
                range = 0f..85f,
                steps = 16,
                onValueChange = { viewModel.setEmulationSideArtworkDim(it.roundToInt()) },
                helpText = stringResource(R.string.help_app_side_artwork_dim),
                valueLabel = { "${it.roundToInt()}%" },
                onResetToDefault = {
                    viewModel.setEmulationSideArtworkDim(AppPreferences.DEFAULT_EMULATION_SIDE_ARTWORK_DIM)
                }
            )
        }
        SettingsItem(
            icon = Icons.Rounded.Wallpaper,
            label = stringResource(R.string.settings_customization_side_artwork_import),
            value = stringResource(R.string.settings_customization_side_artwork_import_desc),
            onClick = actions.pickSideArtwork
        )
        if (hasCustomSideArtwork) {
            SettingsItem(
                icon = Icons.Rounded.DeleteOutline,
                label = stringResource(R.string.settings_customization_side_artwork_remove),
                value = stringResource(R.string.settings_customization_side_artwork_remove_desc),
                onClick = viewModel::clearCustomEmulationSideArtwork
            )
        }
    }
}

@Composable
private fun DrawerSection(state: SettingsUiState, viewModel: SettingsViewModel) {
    SettingsSection(title = stringResource(R.string.settings_customization_drawer_section)) {
        SettingsInlineNote(stringResource(R.string.settings_customization_drawer_summary))
        DrawerVisualStylePicker(
            selected = state.drawerVisualStyle,
            onSelect = viewModel::setDrawerVisualStyle
        )
        DrawerGroupId.entries.forEach { group ->
            val items = group.ordered(state.drawerItemOrder)
            FoldingListCard(
                key = group.name,
                icon = group.icon,
                title = stringResource(group.title),
                summary = stringResource(R.string.game_dock_actions_count, items.count { it !in state.hiddenDrawerItems }, items.size)
            ) {
                items.forEachIndexed { index, item ->
                    DrawerItemEditorRow(
                        icon = drawerItemIcon(item),
                        title = drawerItemLabel(item),
                        visible = item !in state.hiddenDrawerItems,
                        required = item.required,
                        canMoveUp = index > 0,
                        canMoveDown = index < items.lastIndex,
                        onVisibleChange = { viewModel.setDrawerItemVisible(item, it) },
                        onMove = { viewModel.moveDrawerItem(item, it) }
                    )
                }
            }
        }
        SettingsInlineNote(stringResource(R.string.settings_customization_drawer_required_note))
    }
}

@Composable
private fun TouchControlLooksSection(state: SettingsUiState, viewModel: SettingsViewModel, actions: SettingsActions) {
    if (touchSettingsShown()) SettingsSection(title = stringResource(R.string.settings_customization_touch_controls_section)) {
        Surface(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 16.dp)
                .height(124.dp),
            shape = neonShape(22.dp),
            color = MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.34f),
            border = BorderStroke(1.dp, MaterialTheme.colorScheme.outlineVariant.copy(alpha = 0.55f))
        ) {
            Row(
                modifier = Modifier
                    .fillMaxSize()
                    .padding(horizontal = 22.dp, vertical = 18.dp),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically
            ) {
                val controlSkin = rememberAppliedControlSkin()
                if (controlSkin.loaded) CompositionLocalProvider(LocalControlSkin provides controlSkin.bitmaps) {
                    VectorAnalogStick(
                        analogSize = 76.dp,
                        visualStyle = state.touchControlVisualStyle,
                        pressEffect = state.touchControlPressEffect,
                        pressed = true,
                        interactive = false
                    )
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        VectorOverlayButton(
                            drawableRes = R.drawable.ic_controller_square_button,
                            width = 44.dp,
                            height = 44.dp,
                            visualStyle = state.touchControlVisualStyle,
                            pressEffect = state.touchControlPressEffect
                        )
                        VectorOverlayButton(
                            drawableRes = R.drawable.ic_controller_cross_button,
                            width = 44.dp,
                            height = 44.dp,
                            visualStyle = state.touchControlVisualStyle,
                            pressEffect = state.touchControlPressEffect,
                            pressed = true
                        )
                    }
                }
            }
        }
        TouchControlStyleChoice(
            style = state.touchControlVisualStyle,
            onSelectStyle = { viewModel.setTouchControlVisualStyle(it) }
        )
        StoreEntryButton(tab = "controls")
        ChoiceSection(
            title = stringResource(R.string.settings_customization_touch_press_effect),
            options = listOf(
                TouchControlPressEffect.GROW.preferenceValue to stringResource(R.string.settings_customization_touch_press_effect_grow),
                TouchControlPressEffect.SHRINK.preferenceValue to stringResource(R.string.settings_customization_touch_press_effect_shrink),
                TouchControlPressEffect.SPRING.preferenceValue to stringResource(R.string.settings_customization_touch_press_effect_spring),
                TouchControlPressEffect.GLOW.preferenceValue to stringResource(R.string.settings_customization_touch_press_effect_glow)
            ),
            selectedValue = state.touchControlPressEffect.preferenceValue,
            onSelect = { value ->
                viewModel.setTouchControlPressEffect(TouchControlPressEffect.fromPreference(value))
            },
            helpText = stringResource(R.string.settings_customization_touch_press_effect_help),
            onResetToDefault = { viewModel.setTouchControlPressEffect(TouchControlPressEffect.GROW) }
        )
        if (state.customTouchControls.controls.isNotEmpty()) {
            CustomControlsQuickSelector(
                library = state.customTouchControls,
                onEnabledChange = { controlId, enabled ->
                    viewModel.saveCustomTouchControls(
                        state.customTouchControls.copy(
                            controls = state.customTouchControls.controls.map { control ->
                                if (control.id == controlId) {
                                    control.copy(enabled = enabled)
                                } else {
                                    control
                                }
                            }
                        )
                    )
                }
            )
        }
        ActionItem(
            icon = Icons.Rounded.Gamepad,
            title = stringResource(R.string.touch_control_creator_settings_entry),
            subtitle = stringResource(R.string.touch_control_creator_settings_desc),
            actionIcon = Icons.Rounded.Tune,
            actionLabel = stringResource(R.string.touch_control_creator_open),
            onClick = { actions.createTouchControl?.invoke() },
            enabled = actions.createTouchControl != null
        )
    }
}

@Composable
private fun AppTextSection(state: SettingsUiState, viewModel: SettingsViewModel, actions: SettingsActions) {
    SettingsSection(title = stringResource(R.string.settings_customization_text_section)) {
        AppFontChoiceRow(
            font = state.appFontChoice,
            customFontName = state.customFontName,
            onSelectFont = { viewModel.setAppFontChoice(it) }
        )
        SettingsItem(
            icon = Icons.Rounded.FolderOpen,
            label = stringResource(R.string.settings_customization_import_font),
            value = state.customFontName
                ?: stringResource(R.string.settings_customization_import_font_desc),
            onClick = actions.pickFont,
            helpText = stringResource(R.string.settings_customization_import_font_help)
        )
        StoreEntryButton(tab = "fonts")
        if (state.customFontName != null) {
            SettingsItem(
                icon = Icons.Rounded.DeleteOutline,
                label = stringResource(R.string.settings_customization_remove_font),
                value = stringResource(R.string.settings_customization_remove_font_desc),
                onClick = viewModel::clearCustomFont
            )
        }
        SliderItem(
            icon = Icons.Rounded.FormatSize,
            title = stringResource(R.string.settings_customization_font_size),
            subtitle = "",
            value = state.appFontScale,
            range = AppPreferences.MIN_APP_FONT_SCALE..AppPreferences.MAX_APP_FONT_SCALE,
            steps = 14,
            onValueChange = viewModel::setAppFontScale,
            valueLabel = { "${(it * 100).roundToInt()}%" },
            helpText = stringResource(R.string.settings_customization_font_size_help),
            onResetToDefault = {
                viewModel.setAppFontScale(AppPreferences.DEFAULT_APP_FONT_SCALE)
            }
        )
        Box(Modifier.staysWhenScaled()) {
            SliderItem(
                icon = Icons.Rounded.ZoomOutMap,
                title = stringResource(R.string.settings_customization_interface_scale),
                subtitle = "",
                value = state.interfaceScale,
                range = AppPreferences.MIN_INTERFACE_SCALE..AppPreferences.MAX_INTERFACE_SCALE,
                steps = 19,
                onValueChange = viewModel::setInterfaceScale,
                valueLabel = { "${(it * 100).roundToInt()}%" },
                helpText = stringResource(R.string.settings_customization_interface_scale_help),
                onResetToDefault = {
                    viewModel.setInterfaceScale(AppPreferences.DEFAULT_INTERFACE_SCALE)
                }
            )
        }
    }
}

@Composable
private fun AnimationSection(state: SettingsUiState, viewModel: SettingsViewModel) {
    SettingsSection(title = stringResource(R.string.settings_animations_section)) {
        val names = listOf(
            R.string.settings_animation_off, R.string.settings_animation_very_fast, R.string.settings_animation_fast,
            R.string.settings_animation_normal, R.string.settings_animation_slow, R.string.settings_animation_very_slow
        )
        ChoiceSection(
            title = stringResource(R.string.settings_animation_speed),
            options = AnimationSpeeds.PRESETS.indices.map { it to stringResource(names[it]) },
            selectedValue = AnimationSpeeds.PRESETS.indexOf(state.animationSpeeds.all),
            onSelect = { viewModel.setAnimationSpeed(AnimationSpeeds.PRESETS[it]) },
            helpText = stringResource(R.string.settings_animation_speed_help),
            onResetToDefault = { viewModel.setAnimationSpeed(AnimationSpeeds.NORMAL) }
        )
        val speeds = state.animationSpeeds
        val changed = MotionKind.entries.count { speeds.of(it) != AnimationSpeeds.NORMAL }
        FoldingListCard(
            key = "animation-separate",
            icon = Icons.Rounded.Speed,
            title = stringResource(R.string.settings_animation_separate),
            summary = if (changed == 0) stringResource(R.string.settings_animation_separate_none)
            else stringResource(R.string.settings_animation_separate_changed, changed)
        ) {
            val off = stringResource(R.string.settings_animation_off)
            MotionKind.entries.forEach { kind ->
                SliderItem(
                    icon = kind.icon,
                    title = stringResource(kind.title),
                    subtitle = "",
                    value = speeds.of(kind),
                    range = 0f..AnimationSpeeds.MAX,
                    steps = 11,
                    onValueChange = { viewModel.setAnimationSpeed(kind, it) },
                    valueLabel = { if (it == 0f) off else "${formatTimes(it)}x" },
                    helpText = stringResource(kind.help),
                    onResetToDefault = { viewModel.setAnimationSpeed(kind, AnimationSpeeds.NORMAL) }
                )
            }
        }
    }
}

private val MotionKind.icon: ImageVector
    get() = when (this) {
        MotionKind.SCREENS -> Icons.Rounded.Layers
        MotionKind.PAGES -> Icons.Rounded.Swipe
        MotionKind.WINDOWS -> Icons.AutoMirrored.Rounded.OpenInNew
        MotionKind.GAME_MENU -> Icons.Rounded.Gamepad
        MotionKind.DECORATIONS -> Icons.Rounded.AutoAwesome
    }

@get:StringRes
private val MotionKind.title: Int
    get() = when (this) {
        MotionKind.SCREENS -> R.string.settings_animation_screens
        MotionKind.PAGES -> R.string.settings_animation_pages
        MotionKind.WINDOWS -> R.string.settings_animation_windows
        MotionKind.GAME_MENU -> R.string.settings_animation_game_menu
        MotionKind.DECORATIONS -> R.string.settings_animation_decorations
    }

@get:StringRes
private val MotionKind.help: Int
    get() = when (this) {
        MotionKind.SCREENS -> R.string.settings_animation_screens_help
        MotionKind.PAGES -> R.string.settings_animation_pages_help
        MotionKind.WINDOWS -> R.string.settings_animation_windows_help
        MotionKind.GAME_MENU -> R.string.settings_animation_game_menu_help
        MotionKind.DECORATIONS -> R.string.settings_animation_decorations_help
    }

/** 1, 1.5, 0.25: no zeros that say nothing. */
private fun formatTimes(value: Float): String =
    ((value * 100).roundToInt() / 100.0).toBigDecimal().stripTrailingZeros().toPlainString()

@Composable
private fun BackgroundMusicSection(state: SettingsUiState, viewModel: SettingsViewModel, actions: SettingsActions) {
    UiSoundSettingsSection(
        kind = UiSoundKind.BACKGROUND_MUSIC,
        icon = Icons.Rounded.GraphicEq,
        sectionTitle = stringResource(R.string.settings_customization_music_section),
        enableSubtitle = stringResource(R.string.settings_customization_music_desc),
        helpText = stringResource(R.string.settings_customization_music_help),
        state = state,
        viewModel = viewModel,
        onPickSound = actions.pickSound
    )
}

@Composable
private fun ClickSoundSection(state: SettingsUiState, viewModel: SettingsViewModel, actions: SettingsActions) {
    UiSoundSettingsSection(
        kind = UiSoundKind.BUTTON_CLICK,
        icon = Icons.Rounded.TouchApp,
        sectionTitle = stringResource(R.string.settings_customization_click_sound_section),
        enableSubtitle = stringResource(R.string.settings_customization_click_sound_desc),
        helpText = stringResource(R.string.settings_customization_click_sound_help),
        state = state,
        viewModel = viewModel,
        onPickSound = actions.pickSound
    )
}

@Composable
private fun GameMenuSoundSection(state: SettingsUiState, viewModel: SettingsViewModel, actions: SettingsActions) {
    UiSoundSettingsSection(
        kind = UiSoundKind.GAME_MENU,
        icon = Icons.Rounded.Gamepad,
        sectionTitle = stringResource(R.string.settings_customization_menu_sound_section),
        enableSubtitle = stringResource(R.string.settings_customization_menu_sound_desc),
        helpText = stringResource(R.string.settings_customization_menu_sound_help),
        state = state,
        viewModel = viewModel,
        onPickSound = actions.pickSound
    )
}

@Composable
private fun CustomizationResetSection(viewModel: SettingsViewModel) {
    SettingsSection(title = stringResource(R.string.settings_customization_reset_section)) {
        SettingsItem(
            icon = Icons.Rounded.Restore,
            label = stringResource(R.string.settings_customization_reset),
            value = stringResource(R.string.settings_customization_reset_desc),
            onClick = viewModel::resetCustomization
        )
    }
}

@Composable
private fun homeBackgroundPresetLabel(preset: HomeBackgroundPreset): String = stringResource(
    when (preset) {
        HomeBackgroundPreset.OLYMPUS -> R.string.settings_customization_background_preset_olympus
        HomeBackgroundPreset.NEON_RACING -> R.string.settings_customization_background_preset_neon_racing
        HomeBackgroundPreset.TROPICAL_RUINS -> R.string.settings_customization_background_preset_tropical_ruins
        HomeBackgroundPreset.COLOSSUS_VALLEY -> R.string.settings_customization_background_preset_colossus_valley
        HomeBackgroundPreset.STEALTH_JUNGLE -> R.string.settings_customization_background_preset_stealth_jungle
        HomeBackgroundPreset.GOTHIC_CITY -> R.string.settings_customization_background_preset_gothic_city
        HomeBackgroundPreset.WEST_COAST -> R.string.settings_customization_background_preset_west_coast
        HomeBackgroundPreset.SAMURAI_NIGHT -> R.string.settings_customization_background_preset_samurai_night
        HomeBackgroundPreset.CRYSTAL_PILGRIMAGE -> R.string.settings_customization_background_preset_crystal_pilgrimage
    }
)

@Composable
private fun UiSoundSettingsSection(
    kind: UiSoundKind,
    icon: ImageVector,
    sectionTitle: String,
    enableSubtitle: String,
    helpText: String,
    state: SettingsUiState,
    viewModel: SettingsViewModel,
    onPickSound: (UiSoundKind) -> Unit
) {
    val setting = state.uiSounds[kind]
    SettingsSection(title = sectionTitle) {
        ToggleItem(
            icon = icon,
            title = sectionTitle,
            subtitle = enableSubtitle,
            checked = setting.enabled,
            onCheckedChange = { viewModel.setUiSoundEnabled(kind, it) },
            helpText = helpText,
            onResetToDefault = { viewModel.setUiSoundEnabled(kind, false) }
        )
        val presets = UiSoundPresets.forKind(kind)
        val customIndex = presets.size
        val packs = rememberHubChoices(StoreKind.SOUNDS, part = kind) { app, id ->
            val part = when (kind) {
                UiSoundKind.BACKGROUND_MUSIC -> "music"
                UiSoundKind.BUTTON_CLICK -> "click"
                UiSoundKind.GAME_MENU -> "menu"
            }
            id.takeIf { part in StoreSoundPacks.contents(app, id) }
        }
        val chooseHubItem = rememberHubChooser()
        fun selectPreset(presetId: String) {
            viewModel.selectUiSoundPreset(kind, presetId)
            UiSoundManager.previewPreset(kind, presetId, setting.volume)
        }
        ChoiceSection(
            title = stringResource(R.string.settings_customization_sound_file),
            options = packs.asOptions() +
                presets.mapIndexed { index, preset -> index to stringResource(preset.labelRes) } +
                (customIndex to stringResource(R.string.ui_sound_preset_custom)),
            selectedValue = if (setting.usesCustom) {
                customIndex
            } else {
                packs.selectedValue(
                    id = UiSoundPresets.packIdOf(setting.preset),
                    builtIn = presets.indexOfFirst { it.id == setting.preset }.coerceAtLeast(0)
                )
            },
            onSelect = { index ->
                val pack = packs?.getOrNull(index - HUB_CHOICE_BASE)
                when {
                    pack != null -> chooseHubItem(pack) { selectPreset(UiSoundPresets.packPresetId(pack.id)) }
                    index >= customIndex -> onPickSound(kind)
                    else -> selectPreset(presets[index].id)
                }
            },
            helpText = stringResource(R.string.settings_customization_sound_file_help),
            onResetToDefault = { viewModel.selectUiSoundPreset(kind, UiSoundPresets.DEFAULT_ID) }
        )
        StoreEntryButton(tab = "sounds")
        if (setting.usesCustom) {
            SettingsItem(
                icon = Icons.Rounded.FolderOpen,
                label = stringResource(R.string.ui_sound_preset_custom),
                value = setting.customName ?: stringResource(R.string.settings_customization_sound_custom_unnamed),
                onClick = { onPickSound(kind) }
            )
        }
        SliderItem(
            icon = Icons.AutoMirrored.Rounded.VolumeUp,
            title = stringResource(R.string.settings_customization_sound_volume),
            helpText = stringResource(R.string.help_app_ui_sound_volume),
            subtitle = "",
            value = setting.volume.toFloat(),
            range = UiSoundSettings.MIN_VOLUME.toFloat()..UiSoundSettings.MAX_VOLUME.toFloat(),
            steps = 19,
            onValueChange = { viewModel.setUiSoundVolume(kind, it.roundToInt()) },
            onValueChangeFinished = { UiSoundManager.preview(kind, it.roundToInt()) },
            valueLabel = { "${it.roundToInt()}%" },
            onResetToDefault = {
                viewModel.setUiSoundVolume(kind, UiSoundSettings.DEFAULT_VOLUME)
            }
        )
    }
}

@Composable
private fun SideArtworkPicker(
    title: String,
    options: List<Pair<Int, String>>,
    selectedValue: Int,
    revision: Int,
    onSelect: (Int) -> Unit,
    helpText: String
) {
    NameAndChoices(8.dp) {
        Row(
            modifier = Modifier.padding(horizontal = 16.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp)
        ) {
            TitleWithHelp(
                text = title,
                helpText = helpText,
                modifier = Modifier.weight(1f),
                style = MaterialTheme.typography.titleMedium.copy(fontWeight = FontWeight.Medium),
                color = MaterialTheme.colorScheme.onSurface
            )
        }
        FadingLazyRow(
            modifier = Modifier
                .fillMaxWidth()
                .tvFocusGroup(),
            contentPadding = PaddingValues(horizontal = 16.dp, vertical = 4.dp),
            horizontalArrangement = Arrangement.spacedBy(10.dp)
        ) {
            items(options, key = { it.first }) { (value, label) ->
                val artwork = EmulationSideArtwork.fromPreference(value)
                val selected = selectedValue == value
                val interactionSource = remember { MutableInteractionSource() }
                Surface(
                    onClick = { onSelect(value) },
                    modifier = Modifier
                        .tvChosen(selected)
                        .width(156.dp)
                        .aspectRatio(16f / 9f),
                    shape = neonShape(14.dp),
                    color = Color.Black,
                    interactionSource = interactionSource,
                    border = BorderStroke(
                        if (selected) 2.dp else 1.dp,
                        if (selected) MaterialTheme.colorScheme.primary
                        else MaterialTheme.colorScheme.outlineVariant
                    )
                ) {
                    Box(modifier = Modifier.fillMaxSize()) {
                        EmulationSideArtworkThumbnail(
                            artwork = artwork,
                            revision = revision,
                            modifier = Modifier.fillMaxSize()
                        )
                        Box(
                            modifier = Modifier
                                .fillMaxSize()
                                .background(
                                    Brush.verticalGradient(
                                        0.42f to Color.Transparent,
                                        1f to Color.Black.copy(alpha = 0.86f)
                                    )
                                )
                        )
                        Text(
                            text = label,
                            modifier = Modifier
                                .align(Alignment.BottomStart)
                                .padding(horizontal = 10.dp, vertical = 8.dp),
                            style = MaterialTheme.typography.labelMedium.copy(fontWeight = FontWeight.Bold),
                            color = Color.White,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis
                        )
                    }
                }
            }
        }
    }
}

@Composable
private fun CustomControlsQuickSelector(
    library: CustomTouchControlLibrary,
    onEnabledChange: (controlId: String, enabled: Boolean) -> Unit
) {
    val controls = library.sanitized().controls
    NameAndChoices(8.dp) {
        Text(
            text = stringResource(R.string.touch_control_creator_library),
            style = MaterialTheme.typography.titleMedium.copy(fontWeight = FontWeight.Medium),
            color = MaterialTheme.colorScheme.onSurface,
            modifier = Modifier.padding(horizontal = 16.dp)
        )
        FadingLazyRow(
            modifier = Modifier
                .fillMaxWidth()
                .tvFocusGroup(),
            contentPadding = PaddingValues(horizontal = 16.dp),
            horizontalArrangement = Arrangement.spacedBy(8.dp)
        ) {
            items(
                items = controls,
                key = { it.id }
            ) { control ->
                val interactionSource = remember { MutableInteractionSource() }
                FilterChip(
                    shape = neonChipShape(),
                    selected = control.enabled,
                    onClick = { onEnabledChange(control.id, !control.enabled) },
                    interactionSource = interactionSource,
                    colors = premiumFilterChipColors(),
                    label = {
                        Text(
                            text = control.name,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis
                        )
                    }
                )
            }
        }
    }
}

@Composable
private fun DrawerVisualStylePicker(
    selected: DrawerVisualStyle,
    onSelect: (DrawerVisualStyle) -> Unit
) {
    Text(
        text = stringResource(R.string.settings_customization_drawer_style),
        modifier = Modifier.padding(horizontal = 20.dp, vertical = 4.dp),
        style = MaterialTheme.typography.labelLarge.copy(fontWeight = FontWeight.Bold),
        color = MaterialTheme.colorScheme.primary
    )
    FadingLazyRow(
        modifier = Modifier
            .fillMaxWidth()
            .tvFocusGroup(),
        contentPadding = PaddingValues(horizontal = 16.dp, vertical = 6.dp),
        horizontalArrangement = Arrangement.spacedBy(12.dp)
    ) {
        items(DrawerVisualStyle.entries, key = { it.name }) { style ->
            VisualStylePreviewCard(
                title = drawerVisualStyleLabel(style),
                selected = selected == style,
                onClick = { onSelect(style) }
            ) {
                DrawerStyleMiniature(style)
            }
        }
    }
}

@Composable
private fun DrawerStyleMiniature(style: DrawerVisualStyle) {
    val shape = when (style) {
        DrawerVisualStyle.CLASSIC -> neonShape(9.dp)
        DrawerVisualStyle.COMPACT -> neonShape(3.dp)
        DrawerVisualStyle.GLASS -> neonShape(13.dp)
        DrawerVisualStyle.CONSOLE -> neonShape(2.dp)
    }
    val panelWidth = when (style) {
        DrawerVisualStyle.COMPACT -> 0.66f
        DrawerVisualStyle.CONSOLE -> 0.90f
        else -> 0.78f
    }
    val rowHeight = when (style) {
        DrawerVisualStyle.COMPACT -> 11.dp
        DrawerVisualStyle.CONSOLE -> 18.dp
        else -> 15.dp
    }
    val rowColor = when (style) {
        DrawerVisualStyle.GLASS -> MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.42f)
        DrawerVisualStyle.CONSOLE -> MaterialTheme.colorScheme.primaryContainer.copy(alpha = 0.76f)
        else -> MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.82f)
    }
    Box(modifier = Modifier.fillMaxSize(), contentAlignment = Alignment.CenterStart) {
        Column(
            modifier = Modifier
                .fillMaxHeight()
                .fillMaxWidth(panelWidth)
                .clip(shape)
                .background(
                    if (style == DrawerVisualStyle.GLASS) {
                        MaterialTheme.colorScheme.surface.copy(alpha = 0.62f)
                    } else {
                        MaterialTheme.colorScheme.surface.copy(alpha = 0.92f)
                    }
                )
                .padding(if (style == DrawerVisualStyle.COMPACT) 5.dp else 7.dp),
            verticalArrangement = Arrangement.spacedBy(if (style == DrawerVisualStyle.COMPACT) 4.dp else 6.dp)
        ) {
            repeat(if (style == DrawerVisualStyle.COMPACT) 5 else 4) { index ->
                Box(
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(rowHeight)
                        .clip(shape)
                        .background(if (index == 0) MaterialTheme.colorScheme.primary.copy(alpha = 0.30f) else rowColor)
                )
            }
        }
    }
}

@Composable
private fun drawerVisualStyleLabel(style: DrawerVisualStyle): String = stringResource(
    when (style) {
        DrawerVisualStyle.CLASSIC -> R.string.settings_drawer_style_classic
        DrawerVisualStyle.COMPACT -> R.string.settings_drawer_style_compact
        DrawerVisualStyle.GLASS -> R.string.settings_drawer_style_glass
        DrawerVisualStyle.CONSOLE -> R.string.settings_drawer_style_console
    }
)

@Composable
private fun DrawerItemEditorRow(
    icon: ImageVector,
    title: String,
    visible: Boolean,
    required: Boolean,
    canMoveUp: Boolean,
    canMoveDown: Boolean,
    onVisibleChange: (Boolean) -> Unit,
    onMove: (Int) -> Unit
) {
    // With a remote the whole row is the switch.
    val rowSwitch = LocalTvUiEnvironment.current.enabled && !required
    val shape = neonShape(18.dp)
    Surface(
        modifier = Modifier
            .fillMaxWidth()
            .padding(horizontal = 16.dp)
            .then(
                if (rowSwitch) {
                    Modifier.focusFrame(shape).toggleable(
                        value = visible,
                        interactionSource = null,
                        indication = null,
                        role = Role.Switch,
                        onValueChange = onVisibleChange
                    )
                } else {
                    Modifier
                }
            ),
        shape = shape,
        color = MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.32f)
    ) {
        Row(
            modifier = Modifier.padding(horizontal = 14.dp, vertical = if (rowSwitch) 13.dp else 9.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            Icon(
                imageVector = icon,
                contentDescription = null,
                tint = MaterialTheme.colorScheme.primary,
                modifier = Modifier.size(22.dp)
            )
            Text(
                text = title,
                modifier = Modifier
                    .weight(1f)
                    .padding(start = 12.dp),
                style = MaterialTheme.typography.bodyLarge
            )
            if (!LocalTvUiEnvironment.current.enabled) {
                IconButton(onClick = { onMove(-1) }, enabled = canMoveUp) {
                    Icon(Icons.Rounded.KeyboardArrowUp, stringResource(R.string.settings_move_up))
                }
                IconButton(onClick = { onMove(1) }, enabled = canMoveDown) {
                    Icon(Icons.Rounded.KeyboardArrowDown, stringResource(R.string.settings_move_down))
                }
            }
            if (required) {
                Icon(
                    imageVector = Icons.Rounded.Lock,
                    contentDescription = stringResource(R.string.settings_game_menu_required),
                    tint = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier
                        .padding(12.dp)
                        .size(20.dp)
                )
            } else {
                Switch(checked = visible, onCheckedChange = onVisibleChange.takeUnless { rowSwitch })
            }
        }
    }
}

internal fun drawerItemIcon(item: DrawerItemId): ImageVector = when (item) {
    // The same icons as the drawer itself, so the list to customise it matches what it shows.
    DrawerItemId.LIBRARY -> Icons.Rounded.Home
    DrawerItemId.CATALOG_SEARCH -> Icons.Rounded.Search
    DrawerItemId.HUB -> Icons.Rounded.Newspaper
    DrawerItemId.PS1_MODE -> Icons.Rounded.ViewCarousel
    DrawerItemId.LAUNCH_GAME -> Icons.Rounded.PlayArrow
    DrawerItemId.LAUNCH_BIOS -> Icons.Rounded.DeveloperBoard
    DrawerItemId.GAME_SETTINGS -> Icons.Rounded.Tune
    DrawerItemId.DATA_TRANSFER -> Icons.Rounded.SwapVert
    DrawerItemId.RESET_SETTINGS -> Icons.Rounded.Restore
    DrawerItemId.MEMORY_CARDS -> MemoryCardIcon
    DrawerItemId.SUPPORTED_FORMATS -> Icons.Rounded.Description
    DrawerItemId.TEXTURE_MANAGER -> Icons.Rounded.FolderZip
    DrawerItemId.CHEAT_MANAGER -> Icons.Rounded.SportsEsports
    DrawerItemId.ACHIEVEMENTS -> Icons.Rounded.Star
    DrawerItemId.PROFILE -> Icons.Rounded.Person
    DrawerItemId.PLAY_TIME -> Icons.Rounded.Timer
    DrawerItemId.SAVE_STATES -> Icons.Rounded.Save
    DrawerItemId.APP_SETTINGS -> Icons.Rounded.Settings
    DrawerItemId.FEEDBACK -> Icons.Rounded.RateReview
    DrawerItemId.DISCORD -> Icons.Rounded.Forum
    DrawerItemId.PROJECTS -> Icons.Rounded.Apps
}

internal val DrawerGroupId.title: Int
    get() = when (this) {
        DrawerGroupId.QUICK -> R.string.shell_quick_actions
        DrawerGroupId.LAUNCH -> R.string.shell_executables_section
        DrawerGroupId.TOOLS -> R.string.shell_tools_section
        DrawerGroupId.APP -> R.string.shell_app_section
    }

internal val DrawerGroupId.icon: ImageVector
    get() = when (this) {
        DrawerGroupId.QUICK -> Icons.Rounded.Home
        DrawerGroupId.LAUNCH -> Icons.Rounded.PlayArrow
        DrawerGroupId.TOOLS -> Icons.Rounded.Tune
        DrawerGroupId.APP -> Icons.Rounded.Settings
    }

@Composable
internal fun drawerItemLabel(item: DrawerItemId): String = when (item) {
    DrawerItemId.LIBRARY -> stringResource(R.string.shell_library)
    DrawerItemId.CATALOG_SEARCH -> stringResource(R.string.shell_catalog_search)
    DrawerItemId.HUB -> stringResource(R.string.hub_title)
    DrawerItemId.PS1_MODE -> stringResource(R.string.shell_ps1_mode)
    DrawerItemId.LAUNCH_GAME -> stringResource(R.string.shell_launch_game)
    DrawerItemId.LAUNCH_BIOS -> stringResource(R.string.shell_launch_bios)
    DrawerItemId.GAME_SETTINGS -> stringResource(R.string.shell_game_settings_manager)
    DrawerItemId.DATA_TRANSFER -> stringResource(R.string.shell_data_transfer)
    DrawerItemId.RESET_SETTINGS -> stringResource(R.string.settings_reset_all_action)
    DrawerItemId.MEMORY_CARDS -> stringResource(R.string.shell_memory_cards)
    DrawerItemId.TEXTURE_MANAGER -> stringResource(R.string.shell_texture_manager)
    DrawerItemId.CHEAT_MANAGER -> stringResource(R.string.shell_cheat_manager)
    DrawerItemId.ACHIEVEMENTS -> stringResource(R.string.shell_achievements)
    DrawerItemId.PROFILE -> stringResource(R.string.profile_title)
    DrawerItemId.PLAY_TIME -> stringResource(R.string.nav_play_time)
    DrawerItemId.SAVE_STATES -> stringResource(R.string.shell_save_states)
    DrawerItemId.APP_SETTINGS -> stringResource(R.string.shell_app_settings)
    DrawerItemId.SUPPORTED_FORMATS -> stringResource(R.string.shell_supported_formats)
    DrawerItemId.FEEDBACK -> stringResource(R.string.feedback_title)
    DrawerItemId.DISCORD -> stringResource(R.string.discord_title)
    DrawerItemId.PROJECTS -> stringResource(R.string.projects_title)
}

/** A card with a list that would take a whole screen: a press unfolds it, and it stays as it was left. */
@Composable
internal fun FoldingListCard(
    key: String,
    icon: ImageVector,
    title: String,
    summary: String,
    modifier: Modifier = Modifier,
    content: @Composable ColumnScope.() -> Unit
) {
    var open by rememberSaveable(key) { mutableStateOf(false) }
    val turn by animateFloatAsState(if (open) 180f else 0f, label = "fold")
    val shape = neonShape(20.dp)
    Surface(
        modifier = modifier.fillMaxWidth().padding(horizontal = 16.dp),
        shape = shape,
        color = MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.32f),
        border = BorderStroke(1.dp, MaterialTheme.colorScheme.outlineVariant.copy(alpha = 0.5f))
    ) {
        Column {
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .focusFrame(shape)
                    .clip(shape)
                    .clickable { open = !open }
                    .semantics { stateDescription = summary }
                    .padding(horizontal = 16.dp, vertical = 14.dp),
                verticalAlignment = Alignment.CenterVertically
            ) {
                Icon(icon, null, tint = MaterialTheme.colorScheme.primary, modifier = Modifier.size(24.dp))
                Column(Modifier.weight(1f).padding(horizontal = 14.dp)) {
                    Text(title, style = MaterialTheme.typography.titleSmall.copy(fontWeight = FontWeight.SemiBold))
                    Text(summary, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                }
                Icon(
                    Icons.Rounded.KeyboardArrowDown, null, tint = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier.graphicsLayer { rotationZ = turn }
                )
            }
            AnimatedVisibility(open, enter = expandVertically() + fadeIn(), exit = shrinkVertically() + fadeOut()) {
                Column(
                    modifier = Modifier.fillMaxWidth().padding(bottom = 14.dp),
                    verticalArrangement = Arrangement.spacedBy(8.dp),
                    content = content
                )
            }
        }
    }
}
