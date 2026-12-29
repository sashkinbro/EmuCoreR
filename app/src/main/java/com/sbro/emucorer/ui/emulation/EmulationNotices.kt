// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.scaleIn
import androidx.compose.animation.scaleOut
import androidx.compose.animation.slideInVertically
import androidx.compose.animation.slideOutVertically
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxScope
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.absolutePadding
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.EmojiEvents
import androidx.compose.material.icons.rounded.Gamepad
import androidx.compose.material.icons.rounded.Keyboard
import androidx.compose.material.icons.rounded.Menu
import androidx.compose.material.icons.rounded.Mouse
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.Immutable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.AbsoluteAlignment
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
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.unit.toSize
import androidx.compose.ui.zIndex
import coil3.compose.AsyncImage
import com.sbro.emucorer.R
import com.sbro.emucorer.core.GamepadManager
import com.sbro.emucorer.core.KeyboardMouseManager
import com.sbro.emucorer.data.AchievementIndicator
import com.sbro.emucorer.data.AchievementIndicatorKind
import com.sbro.emucorer.data.ActivePatchNotice
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.RetroAchievementsRepository
import com.sbro.emucorer.data.achievementPollMillis
import com.sbro.emucorer.data.achievementPopupMillis
import com.sbro.emucorer.ui.theme.neon.neonShape
import com.sbro.emucorer.ui.theme.style.Surface
import kotlin.time.Duration.Companion.milliseconds
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.withContext

/** How far the game's own controls and messages stay from the cutout and the system bars. */
@Immutable
internal data class ScreenInsets(val left: Dp, val top: Dp, val right: Dp, val bottom: Dp) {
    val horizontal: Dp get() = maxOf(left, right)
}

/** Says for a few seconds which input devices are connected. */
@Composable
internal fun BoxScope.ConnectedInputs(state: EmulationUiState, insets: ScreenInsets) {
    val gamepads by GamepadManager.connectedGamepadCountState.collectAsState()
    val others by KeyboardMouseManager.connection.collectAsState()
    val gamepadConnected = gamepads > 0
    val keyboardConnected = others.keyboardConnected
    val mouseConnected = others.mouseConnected
    val anyConnected = gamepadConnected || keyboardConnected || mouseConnected
    var recent by remember { mutableStateOf(gamepadConnected) }
    LaunchedEffect(gamepadConnected, keyboardConnected, mouseConnected, state.showMenu) {
        recent = anyConnected && !state.showMenu
        if (recent) {
            delay(5_000.milliseconds)
            recent = false
        }
    }
    AnimatedVisibility(
        visible = recent,
        enter = fadeIn(tween(300)),
        exit = fadeOut(tween(300)),
        modifier = Modifier
            .align(Alignment.TopCenter)
            .padding(top = 16.dp, start = insets.horizontal, end = insets.horizontal)
    ) {
        Row(
            horizontalArrangement = Arrangement.spacedBy(8.dp),
            verticalAlignment = Alignment.CenterVertically
        ) {
            if (gamepadConnected) {
                ConnectedInputBadge(
                    icon = Icons.Rounded.Gamepad,
                    contentDescription = stringResource(R.string.gamepad_connected)
                )
            }
            if (keyboardConnected) {
                ConnectedInputBadge(
                    icon = Icons.Rounded.Keyboard,
                    contentDescription = stringResource(R.string.settings_keyboard_connected)
                )
            }
            if (mouseConnected) {
                ConnectedInputBadge(
                    icon = Icons.Rounded.Mouse,
                    contentDescription = stringResource(R.string.settings_mouse_connected)
                )
            }
        }
    }
}

/** The menu button a double tap on the game brings up for a moment. */
@Composable
internal fun BoxScope.MenuShortcut(visible: Boolean, insets: ScreenInsets, onHide: () -> Unit, onOpenMenu: () -> Unit) {
    val hide by rememberUpdatedState(onHide)
    LaunchedEffect(visible) {
        if (visible) {
            delay(2_200.milliseconds)
            hide()
        }
    }
    AnimatedVisibility(
        visible = visible,
        enter = fadeIn(tween(160)) + scaleIn(initialScale = 0.88f, animationSpec = tween(180)),
        exit = fadeOut(tween(160)) + scaleOut(targetScale = 0.88f, animationSpec = tween(160)),
        modifier = Modifier
            .align(Alignment.TopCenter)
            .padding(top = insets.top + 12.dp)
    ) {
        Surface(
            onClick = {
                onHide()
                onOpenMenu()
            },
            shape = neonShape(18.dp),
            color = MaterialTheme.colorScheme.surface.copy(alpha = 0.92f),
            tonalElevation = 6.dp,
            shadowElevation = 10.dp,
            border = BorderStroke(1.dp, MaterialTheme.colorScheme.primary.copy(alpha = 0.22f))
        ) {
            Box(
                modifier = Modifier.padding(horizontal = 16.dp, vertical = 12.dp),
                contentAlignment = Alignment.Center
            ) {
                Icon(
                    imageVector = Icons.Rounded.Menu,
                    contentDescription = stringResource(R.string.emulation_settings),
                    tint = MaterialTheme.colorScheme.primary,
                    modifier = Modifier.size(20.dp)
                )
            }
        }
    }
}

@Composable
internal fun BoxScope.ToastNotice(toastMessage: String?, insets: ScreenInsets) {
    // The text stays while the notice fades out.
    var last by remember { mutableStateOf(toastMessage) }
    if (toastMessage != null) last = toastMessage
    AnimatedVisibility(
        visible = toastMessage != null,
        enter = fadeIn(tween(150)) + scaleIn(initialScale = 0.85f, animationSpec = tween(150)),
        exit = fadeOut(tween(150)) + scaleOut(targetScale = 0.85f, animationSpec = tween(150)),
        modifier = Modifier
            .align(Alignment.TopCenter)
            .padding(top = 48.dp, start = insets.horizontal, end = insets.horizontal)
            .zIndex(40f)
    ) {
        val message = when (last) {
            "saved" -> stringResource(R.string.emulation_saved)
            "save_failed" -> stringResource(R.string.emulation_save_failed)
            "loaded" -> stringResource(R.string.emulation_loaded)
            "load_failed" -> stringResource(R.string.emulation_load_failed)
            "hardcore_no_load" -> stringResource(R.string.emulation_hardcore_no_load)
            "rewind_off" -> stringResource(R.string.emulation_rewind_off)
            "hardcore_limits" -> stringResource(R.string.emulation_hardcore_limits)
            "bios_missing" -> stringResource(R.string.emulation_bios_missing)
            "storage_missing" -> stringResource(R.string.emulator_data_location_error)
            "launch_failed" -> stringResource(R.string.emulation_launch_failed)
            "launch_path_error" -> stringResource(R.string.emulation_launch_path_error)
            "disc_swap_success" -> stringResource(R.string.emulation_swap_disc_success)
            "disc_swap_failed" -> stringResource(R.string.emulation_swap_disc_failed)
            "disc_swap_invalid" -> stringResource(R.string.emulation_swap_disc_invalid)
            else -> ""
        }
        Box(
            modifier = Modifier
                .clip(neonShape(14.dp))
                .background(
                    Brush.horizontalGradient(
                        colors = listOf(
                            MaterialTheme.colorScheme.primary.copy(alpha = 0.92f),
                            MaterialTheme.colorScheme.primary.copy(alpha = 0.78f)
                        )
                    )
                )
                .padding(horizontal = 24.dp, vertical = 12.dp)
        ) {
            Text(
                text = message,
                style = MaterialTheme.typography.bodyMedium.copy(fontWeight = FontWeight.SemiBold),
                color = MaterialTheme.colorScheme.onPrimary
            )
        }
    }
}

/** RetroAchievements: the popups of the game, one at a time. The events are asked for here while a game runs. */
@Composable
internal fun BoxScope.AchievementBanner(state: EmulationUiState, insets: ScreenInsets) {
    val context = LocalContext.current
    val repository = remember(context) { RetroAchievementsRepository.get(context) }
    val overlay by repository.overlay.collectAsState()
    val isPaused by rememberUpdatedState(state.isPaused)
    val menuOpen by rememberUpdatedState(state.showMenu)
    // Never cancelled halfway: reading the events takes them out of the queue.
    LaunchedEffect(repository) {
        repository.ensureInitialized()
        while (true) {
            withContext(Dispatchers.IO) { runCatching { repository.pollEvents() } }
            val live = !menuOpen && repository.overlay.value.indicators.isNotEmpty()
            delay(achievementPollMillis(live, isPaused))
        }
    }
    val popup = overlay.popups.firstOrNull()
    // Behind the menu a popup is not seen, so its time waits.
    LaunchedEffect(popup?.serial, state.showMenu) {
        if (popup == null || state.showMenu) return@LaunchedEffect
        delay(achievementPopupMillis(popup.event.type))
        repository.dismissPopup(popup.serial)
    }
    popup?.takeIf { !state.showMenu }?.let { shown ->
        val banner = shown.event
        val isGameLoaded = banner.type == "game_loaded"
        val leaderboard = banner.type.startsWith("leaderboard")
        val accent = when {
            isGameLoaded -> Color(0xFF7DDFA8)
            leaderboard -> Color(0xFF86D7FF)
            else -> Color(0xFFFFD35A)
        }
        val headline = when (banner.type) {
            "game_loaded" -> stringResource(R.string.achievements_game_loaded, banner.title)
            "game_completed" -> stringResource(
                if (banner.hardcore) R.string.ra_notif_game_mastered else R.string.ra_notif_game_completed
            )
            "leaderboard_started" -> stringResource(R.string.ra_notif_lb_started)
            "leaderboard_failed" -> stringResource(R.string.ra_notif_lb_failed)
            "leaderboard_submitted", "leaderboard_scoreboard" -> stringResource(R.string.ra_notif_lb_submitted)
            else -> banner.title
        }
        val detail = when {
            banner.type == "game_completed" -> banner.title
            !leaderboard -> banner.description
            banner.score.isBlank() -> banner.title
            else -> {
                val score = if (banner.rank > 0) "${banner.score} (#${banner.rank}/${banner.entries})" else banner.score
                banner.title + "\n" + stringResource(R.string.ra_notif_lb_result, score)
            }
        }
        // Out of the way of the performance numbers.
        val right = state.showFps && state.fpsOverlayCorner == AppPreferences.FPS_OVERLAY_CORNER_TOP_LEFT
        AnimatedVisibility(
            visible = true,
            enter = fadeIn(tween(180)) + slideInVertically(tween(180)) { height -> -height },
            exit = fadeOut(tween(180)) + slideOutVertically(tween(180)) { height -> -height },
            modifier = Modifier
                .align(if (right) AbsoluteAlignment.TopRight else AbsoluteAlignment.TopLeft)
                .absolutePadding(
                    left = if (right) 0.dp else insets.horizontal + 12.dp,
                    top = insets.top + 18.dp,
                    right = if (right) insets.horizontal + 12.dp else 0.dp
                )
                .zIndex(41f)
        ) {
            Surface(
                onClick = { repository.dismissPopup(shown.serial) },
                shape = neonShape(18.dp),
                color = Color(0xF214151A),
                border = BorderStroke(1.dp, accent.copy(alpha = 0.45f)),
                shadowElevation = 12.dp,
                modifier = Modifier.widthIn(min = 300.dp, max = 430.dp)
            ) {
                Row(
                    modifier = Modifier.padding(12.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(12.dp)
                ) {
                    Box(
                        modifier = Modifier
                            .size(56.dp)
                            .clip(neonShape(14.dp))
                            .background(accent.copy(alpha = 0.15f)),
                        contentAlignment = Alignment.Center
                    ) {
                        if (banner.badgeUrl.isNotBlank()) {
                            AsyncImage(
                                model = banner.badgeUrl,
                                contentDescription = null,
                                contentScale = ContentScale.Crop,
                                modifier = Modifier
                                    .fillMaxSize()
                                    .clip(neonShape(14.dp))
                            )
                        } else {
                            Icon(
                                imageVector = Icons.Rounded.EmojiEvents,
                                contentDescription = null,
                                tint = accent,
                                modifier = Modifier.size(28.dp)
                            )
                        }
                    }
                    Column(
                        modifier = Modifier.weight(1f),
                        verticalArrangement = Arrangement.spacedBy(3.dp)
                    ) {
                        Row(
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(6.dp)
                        ) {
                            Text(
                                text = if (isGameLoaded || leaderboard) {
                                    "RetroAchievements"
                                } else {
                                    stringResource(R.string.achievements_title)
                                },
                                style = MaterialTheme.typography.labelSmall.copy(fontWeight = FontWeight.Bold),
                                color = accent,
                                maxLines = 1
                            )
                            if (banner.points > 0) {
                                RaBadge(
                                    text = stringResource(R.string.achievements_points_badge, banner.points),
                                    containerColor = accent.copy(alpha = 0.18f),
                                    contentColor = accent
                                )
                            }
                        }
                        Text(
                            text = headline,
                            style = MaterialTheme.typography.bodyLarge.copy(fontWeight = FontWeight.Bold),
                            color = Color.White,
                            maxLines = 2,
                            overflow = TextOverflow.Ellipsis
                        )
                        if (detail.isNotBlank()) {
                            Text(
                                text = detail,
                                style = MaterialTheme.typography.bodySmall,
                                color = Color.White.copy(alpha = 0.78f),
                                maxLines = 3,
                                overflow = TextOverflow.Ellipsis
                            )
                        }
                    }
                }
            }
        }
    }
}

/** RetroAchievements during play: leaderboard trackers, measured progress and the challenges that are on. */
@OptIn(ExperimentalLayoutApi::class)
@Composable
internal fun BoxScope.AchievementIndicators(state: EmulationUiState, insets: ScreenInsets) {
    val context = LocalContext.current
    val repository = remember(context) { RetroAchievementsRepository.get(context) }
    val overlay by repository.overlay.collectAsState()
    if (state.showMenu || overlay.indicators.isEmpty()) return
    // Bottom right; the other side when the performance numbers sit there.
    val left = state.showFps && state.fpsOverlayCorner == AppPreferences.FPS_OVERLAY_CORNER_BOTTOM_RIGHT
    val window = with(LocalDensity.current) { LocalWindowInfo.current.containerSize.toSize().toDpSize() }
    val badge = (minOf(window.width, window.height) * 0.085f).coerceIn(30.dp, 48.dp)
    val side = if (left) AbsoluteAlignment.Left else AbsoluteAlignment.Right
    val pill = Color(0xD914151A)
    val gold = Color(0xFFFFD35A)
    val trackers = overlay.indicators.filter { it.kind == AchievementIndicatorKind.TRACKER }
    val progress = overlay.indicators.firstOrNull { it.kind == AchievementIndicatorKind.PROGRESS }
    val challenges = overlay.indicators.filter { it.kind == AchievementIndicatorKind.CHALLENGE }
    // Plain boxes, not surfaces: a finger goes through them to the controls below.
    Column(
        modifier = Modifier
            .align(if (left) AbsoluteAlignment.BottomLeft else AbsoluteAlignment.BottomRight)
            .absolutePadding(
                left = if (left) insets.horizontal + 12.dp else 0.dp,
                right = if (left) 0.dp else insets.horizontal + 12.dp,
                bottom = insets.bottom + 12.dp
            )
            .widthIn(max = window.width * 0.5f)
            .zIndex(34f),
        horizontalAlignment = side,
        verticalArrangement = Arrangement.spacedBy(6.dp)
    ) {
        trackers.forEach { tracker ->
            Box(
                modifier = Modifier
                    .background(pill, neonShape(16.dp))
                    .border(1.dp, Color(0xFF86D7FF).copy(alpha = 0.5f), neonShape(16.dp))
                    .padding(horizontal = 12.dp, vertical = 6.dp)
            ) {
                // Figures of one width, so that they stand still while the value runs.
                Text(
                    text = tracker.text,
                    color = Color.White,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                    style = MaterialTheme.typography.labelLarge.copy(
                        fontWeight = FontWeight.Bold,
                        fontFamily = FontFamily.Monospace
                    )
                )
            }
        }
        progress?.let { item ->
            Row(
                modifier = Modifier
                    .background(pill, neonShape(20.dp))
                    .border(1.dp, gold.copy(alpha = 0.5f), neonShape(20.dp))
                    .padding(start = 4.dp, end = 12.dp, top = 4.dp, bottom = 4.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                AchievementBadge(item, badge * 0.8f, gold)
                Text(
                    text = item.text.ifBlank { item.title },
                    color = Color.White,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                    style = MaterialTheme.typography.labelLarge.copy(fontWeight = FontWeight.Bold)
                )
            }
        }
        if (challenges.isNotEmpty()) {
            FlowRow(
                horizontalArrangement = Arrangement.spacedBy(6.dp, side),
                verticalArrangement = Arrangement.spacedBy(6.dp)
            ) {
                challenges.forEach { item ->
                    Box(modifier = Modifier.border(1.dp, gold.copy(alpha = 0.6f), neonShape(10.dp))) {
                        AchievementBadge(item, badge, gold)
                    }
                }
            }
        }
    }
}

@Composable
private fun AchievementBadge(item: AchievementIndicator, size: Dp, accent: Color) {
    Box(
        modifier = Modifier
            .size(size)
            .clip(neonShape(10.dp))
            .background(Color(0xD914151A)),
        contentAlignment = Alignment.Center
    ) {
        Icon(Icons.Rounded.EmojiEvents, contentDescription = null, tint = accent, modifier = Modifier.size(size * 0.55f))
        if (item.badgeUrl.isNotBlank()) {
            AsyncImage(
                model = item.badgeUrl,
                contentDescription = item.title,
                contentScale = ContentScale.Crop,
                modifier = Modifier.fillMaxSize()
            )
        }
    }
}

/** Covers the picture and takes the touches while the core restores a state. */
@Composable
internal fun LoadingCover(state: EmulationUiState, quiet: Boolean) {
    AnimatedVisibility(
        visible = (state.isActionInProgress && state.actionLabel?.startsWith("loading") == true) || state.statusMessage == "status_loading_state",
        enter = fadeIn(tween(200)),
        exit = fadeOut(tween(200)),
        modifier = Modifier.fillMaxSize()
    ) {
        Box(
            modifier = Modifier
                .fillMaxSize()
                .background(Color.Black.copy(alpha = 0.85f))
                .clickable(
                    interactionSource = remember { MutableInteractionSource() },
                    indication = null,
                    onClick = {}
                ),
            contentAlignment = Alignment.Center
        ) {
            if (!quiet) {
                Column(
                    modifier = Modifier
                        .clip(neonShape(24.dp))
                        .background(MaterialTheme.colorScheme.surface.copy(alpha = 0.95f))
                        .padding(horizontal = 32.dp, vertical = 24.dp),
                    horizontalAlignment = Alignment.CenterHorizontally,
                    verticalArrangement = Arrangement.spacedBy(16.dp)
                ) {
                    com.sbro.emucorer.ui.theme.style.CircularProgressIndicator(
                        modifier = Modifier.size(48.dp),
                        color = MaterialTheme.colorScheme.primary,
                        strokeWidth = 4.dp
                    )
                    Text(
                        text = stringResource(R.string.emulation_status_loading_state),
                        style = MaterialTheme.typography.titleMedium.copy(fontWeight = FontWeight.Bold),
                        color = MaterialTheme.colorScheme.onSurface
                    )
                }
            }
        }
    }
}

/** What the start of the game is doing. */
@Composable
internal fun BoxScope.StatusNotice(state: EmulationUiState) {
    AnimatedVisibility(
        visible = state.statusMessage != null &&
            !state.isActionInProgress &&
            state.statusMessage != "status_loading_state",
        enter = fadeIn(tween(250)) + scaleIn(initialScale = 0.9f, animationSpec = tween(250)),
        exit = fadeOut(tween(200)) + scaleOut(targetScale = 0.9f, animationSpec = tween(200)),
        modifier = Modifier
            .align(Alignment.Center)
    ) {
        val statusText = when (state.statusMessage) {
            "status_preparing" -> stringResource(R.string.emulation_status_preparing)
            "status_checking_bios" -> stringResource(R.string.emulation_status_checking_bios)
            "status_loading_game" -> stringResource(R.string.emulation_status_loading_game)
            "status_starting_core" -> stringResource(R.string.emulation_status_starting_core)
            "status_waiting_vm" -> stringResource(R.string.emulation_status_waiting_vm)
            "status_running" -> stringResource(R.string.emulation_status_running)
            "status_applying_config" -> stringResource(R.string.emulation_status_applying_config)
            "status_saving" -> stringResource(R.string.emulation_status_saving)
            "status_loading_state" -> stringResource(R.string.emulation_status_loading_state)
            else -> ""
        }
        val isRunningStatus = state.statusMessage == "status_running"
        Box(
            modifier = Modifier
                .clip(neonShape(18.dp))
                .background(
                    Brush.horizontalGradient(
                        colors = if (isRunningStatus) listOf(
                            Color(0xFF50D9A0).copy(alpha = 0.85f),
                            Color(0xFF3ABB88).copy(alpha = 0.85f)
                        ) else listOf(
                            Color.Black.copy(alpha = 0.7f),
                            Color.Black.copy(alpha = 0.55f)
                        )
                    )
                )
                .border(
                    width = 1.dp,
                    color = if (isRunningStatus) Color(0xFF50D9A0).copy(alpha = 0.4f)
                            else Color.White.copy(alpha = 0.12f),
                    shape = neonShape(18.dp)
                )
                .padding(horizontal = 28.dp, vertical = 14.dp),
            contentAlignment = Alignment.Center
        ) {
            Row(
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(10.dp)
            ) {
                if (!isRunningStatus) {
                    com.sbro.emucorer.ui.theme.style.CircularProgressIndicator(
                        modifier = Modifier.size(16.dp),
                        color = Color.White.copy(alpha = 0.85f),
                        strokeWidth = 2.dp
                    )
                }
                Text(
                    text = statusText,
                    style = MaterialTheme.typography.bodyMedium.copy(
                        fontWeight = FontWeight.SemiBold,
                        letterSpacing = 0.3.sp
                    ),
                    color = Color.White
                )
            }
        }
    }
}

/** The patches this start runs with; the core draws no messages on Android. */
@Composable
internal fun BoxScope.PatchNotice(patchNotice: ActivePatchNotice?, hidden: Boolean, insets: ScreenInsets) {
    AnimatedVisibility(
        visible = patchNotice != null && !hidden,
        enter = fadeIn(tween(180)),
        exit = fadeOut(tween(180)),
        modifier = Modifier
            .align(Alignment.BottomStart)
            .padding(
                start = insets.left + 12.dp,
                bottom = insets.bottom + 12.dp
            )
            .zIndex(39f)
    ) {
        patchNotice?.let { notice ->
            Surface(
                color = Color.Black.copy(alpha = 0.74f),
                shape = neonShape(14.dp),
                border = BorderStroke(1.dp, Color(0xFF6688FF).copy(alpha = 0.5f))
            ) {
                Column(
                    modifier = Modifier.padding(horizontal = 14.dp, vertical = 10.dp),
                    verticalArrangement = Arrangement.spacedBy(2.dp)
                ) {
                    Text(
                        text = stringResource(R.string.emulation_patches_title),
                        style = MaterialTheme.typography.labelMedium.copy(fontWeight = FontWeight.Bold),
                        color = Color(0xFF7CC8FF)
                    )
                    if (notice.widescreen) {
                        Text(
                            text = stringResource(R.string.emulation_patches_widescreen),
                            style = MaterialTheme.typography.bodySmall,
                            color = Color.White
                        )
                    }
                    if (notice.cheats) {
                        Text(
                            text = stringResource(R.string.emulation_patches_cheats),
                            style = MaterialTheme.typography.bodySmall,
                            color = Color.White
                        )
                    }
                    if (notice.userPatchCount > 0) {
                        Text(
                            text = stringResource(
                                R.string.emulation_patches_user_count,
                                notice.userPatchCount
                            ),
                            style = MaterialTheme.typography.bodySmall,
                            color = Color.White
                        )
                    }
                }
            }
        }
    }
}

@Composable
private fun ConnectedInputBadge(
    icon: androidx.compose.ui.graphics.vector.ImageVector,
    contentDescription: String
) {
    val accent = Color(0xFF50D9A0)
    Box(
        modifier = Modifier
            .clip(neonShape(12.dp))
            .background(accent.copy(alpha = 0.20f))
            .padding(horizontal = 9.dp, vertical = 9.dp),
        contentAlignment = Alignment.Center
    ) {
        Icon(
            imageVector = icon,
            contentDescription = contentDescription,
            tint = accent,
            modifier = Modifier.size(16.dp)
        )
    }
}
