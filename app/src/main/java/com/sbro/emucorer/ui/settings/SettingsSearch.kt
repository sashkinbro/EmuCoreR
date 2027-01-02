// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.annotation.StringRes
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalResources
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import com.sbro.emucorer.R
import com.sbro.emucorer.core.EcrCoreOptionStrings
import com.sbro.emucorer.core.EcrCoreOptions

internal data class SettingsSearchEntry(
    val tab: SettingsTab,
    val title: String,
    val summary: String,
    @param:StringRes val titleRes: Int,
    /** Names the option in the list of the ones found before, whatever the language. */
    val ref: String
)

@Composable
internal fun rememberSettingsSearchEntries(hasSecondaryDisplay: Boolean): List<SettingsSearchEntry> {
    val resources = LocalResources.current
    @Composable
    fun entry(tab: SettingsTab, @StringRes titleRes: Int): SettingsSearchEntry {
        return SettingsSearchEntry(
            tab = tab,
            title = stringResource(titleRes),
            summary = tab.label(),
            titleRes = titleRes,
            ref = "${tab.name}:${resources.getResourceEntryName(titleRes)}"
        )
    }
    // The options of the core, from the same lists the tabs are made of.
    @Composable
    fun coreEntries(tab: SettingsTab, options: List<EcrCoreOptions.Option>): List<SettingsSearchEntry> = options.map { option ->
        val titleRes = EcrCoreOptionStrings.optionLabelRes[option.key]
        if (titleRes != null) entry(tab, titleRes)
        else SettingsSearchEntry(tab, option.label, tab.label(), titleRes = 0, ref = "${tab.name}:${option.key}")
    }
    return (listOfNotNull(
        entry(SettingsTab.General, R.string.settings_language),
        entry(SettingsTab.General, R.string.settings_tv_interface),
        entry(SettingsTab.General, R.string.settings_theme),
        entry(SettingsTab.General, R.string.settings_theme_manager),
        entry(SettingsTab.General, R.string.settings_live_theme_background),
        entry(SettingsTab.Customization, R.string.settings_customization_background),
        entry(SettingsTab.Customization, R.string.settings_customization_side_artwork_section),
        entry(SettingsTab.Customization, R.string.settings_customization_grid_size),
        entry(SettingsTab.Customization, R.string.settings_customization_font),
        entry(SettingsTab.Customization, R.string.settings_customization_import_font),
        entry(SettingsTab.Customization, R.string.settings_customization_font_size),
        entry(SettingsTab.Customization, R.string.settings_customization_interface_scale),
        entry(SettingsTab.Customization, R.string.settings_animation_speed),
        entry(SettingsTab.Customization, R.string.settings_animation_separate),
        entry(SettingsTab.Customization, R.string.settings_customization_music_section),
        entry(SettingsTab.Customization, R.string.settings_customization_click_sound_section),
        entry(SettingsTab.Customization, R.string.settings_customization_menu_sound_section),
        entry(SettingsTab.Customization, R.string.settings_customization_touch_controls_style),
        entry(SettingsTab.Customization, R.string.settings_customization_drawer_style),
        entry(SettingsTab.Customization, R.string.settings_customization_touch_press_effect),
        entry(SettingsTab.Customization, R.string.touch_control_creator_settings_entry),
        entry(SettingsTab.Customization, R.string.settings_customization_reset),
        entry(SettingsTab.GameMenu, R.string.game_menu_edge_handle),
        entry(SettingsTab.GameMenu, R.string.game_menu_handle_gestures),
        entry(SettingsTab.GameMenu, R.string.game_menu_handle_side),
        entry(SettingsTab.GameMenu, R.string.game_menu_handle_size),
        entry(SettingsTab.GameMenu, R.string.game_menu_handle_opacity),
        entry(SettingsTab.GameMenu, R.string.settings_game_menu_tabs_section),
        entry(SettingsTab.GameMenu, R.string.settings_game_menu_layout_section),
        entry(SettingsTab.GameMenu, R.string.settings_game_menu_reset),
        entry(SettingsTab.General, R.string.settings_keep_screen_on),
        entry(SettingsTab.General, R.string.settings_emulation_both_orientations),
        entry(SettingsTab.General, R.string.settings_respect_display_cutout),
        entry(SettingsTab.General, R.string.settings_orientation_lock),
        entry(SettingsTab.General, R.string.settings_home_swipes),
        entry(SettingsTab.General, R.string.settings_back_button_exits_game),
        entry(SettingsTab.General, R.string.settings_confirm_save_load_actions),
        entry(SettingsTab.General, R.string.settings_memory_card_notifications),
        entry(SettingsTab.General, R.string.settings_show_patch_messages),
        entry(SettingsTab.General, R.string.settings_floating_quick_actions),
        entry(SettingsTab.General, R.string.settings_show_recent_games),
        entry(SettingsTab.General, R.string.settings_show_home_search),
        entry(SettingsTab.General, R.string.settings_prefer_english_game_titles),
        entry(SettingsTab.Audio, R.string.settings_audio_volume),
        entry(SettingsTab.Audio, R.string.settings_audio_mute),
        entry(SettingsTab.Audio, R.string.settings_audio_output_latency),
        entry(SettingsTab.Audio, R.string.settings_audio_minimal_latency),
        entry(SettingsTab.Audio, R.string.settings_enable_cdda_audio),
        entry(SettingsTab.Controls, R.string.settings_overlay_scale),
        entry(SettingsTab.Controls, R.string.settings_edit_global_controls),
        entry(SettingsTab.Controls, R.string.settings_overlay_opacity),
        entry(SettingsTab.Controls, R.string.settings_touchscreen_left_stick),
        entry(SettingsTab.Controls, R.string.settings_touchscreen_left_stick_sensitivity),
        entry(SettingsTab.Controls, R.string.settings_touchscreen_right_stick),
        entry(SettingsTab.Controls, R.string.settings_touchscreen_right_stick_sensitivity),
        entry(SettingsTab.Controls, R.string.settings_racing_mode),
        entry(SettingsTab.Controls, R.string.settings_left_stick_sensitivity),
        entry(SettingsTab.Controls, R.string.settings_right_stick_sensitivity),
        entry(SettingsTab.Controls, R.string.settings_invert_left_stick),
        entry(SettingsTab.Controls, R.string.settings_invert_left_stick_horizontal),
        entry(SettingsTab.Controls, R.string.settings_invert_right_stick),
        entry(SettingsTab.Controls, R.string.settings_invert_right_stick_horizontal),
        entry(SettingsTab.Controls, R.string.settings_gamepad_mode),
        entry(SettingsTab.Controls, R.string.settings_gamepad_external_player_one),
        entry(SettingsTab.Controls, R.string.settings_gamepad_assignment_title),
        entry(SettingsTab.Controls, R.string.settings_gamepad_hide_overlay),
        entry(SettingsTab.Controls, R.string.settings_touch_haptics),
        entry(SettingsTab.Controls, R.string.settings_touch_haptics_preset),
        entry(SettingsTab.Controls, R.string.settings_touch_haptics_strength),
        entry(SettingsTab.Controls, R.string.settings_touch_haptics_test),
        entry(SettingsTab.Controls, R.string.settings_gamepad_button_haptics),
        entry(SettingsTab.Controls, R.string.settings_gyro_mode),
        entry(SettingsTab.Controls, R.string.settings_gyro_sensitivity),
        entry(SettingsTab.Controls, R.string.settings_gyro_smoothing),
        entry(SettingsTab.Controls, R.string.settings_gyro_invert_x),
        entry(SettingsTab.Controls, R.string.settings_gyro_invert_y),
        entry(SettingsTab.Controls, R.string.settings_gamepad_stick_deadzone),
        entry(SettingsTab.Controls, R.string.settings_gamepad_left_stick_sensitivity),
        entry(SettingsTab.Controls, R.string.settings_gamepad_right_stick_sensitivity),
        entry(SettingsTab.Controls, R.string.settings_gamepad_left_stick_negative_deadzone),
        entry(SettingsTab.Controls, R.string.settings_gamepad_right_stick_negative_deadzone),
        entry(SettingsTab.Controls, R.string.settings_gamepad_left_stick_anti_deadzone),
        entry(SettingsTab.Controls, R.string.settings_gamepad_right_stick_anti_deadzone),
        entry(SettingsTab.Controls, R.string.settings_gamepad_left_stick_curve),
        entry(SettingsTab.Controls, R.string.settings_gamepad_right_stick_curve),
        entry(SettingsTab.Controls, R.string.controls_remap_title),
        entry(SettingsTab.Controls, R.string.controls_floating_left_stick),
        entry(SettingsTab.Controls, R.string.controls_floating_right_stick),
        entry(SettingsTab.Controls, R.string.controls_touch_stick_deadzone),
        entry(SettingsTab.Controls, R.string.controls_touch_stick_response),
        entry(SettingsTab.Controls, R.string.controls_touch_stick_snap8),
        entry(SettingsTab.Controls, R.string.controls_overlay_auto_dim),
        entry(SettingsTab.Controls, R.string.controls_hotkeys),
        entry(SettingsTab.Controls, R.string.settings_gamepad_right_stick_up_to_r2),
        entry(SettingsTab.Controls, R.string.settings_gamepad_right_stick_down_to_l2),
        entry(SettingsTab.Controls, R.string.settings_pad_vibration),
        entry(SettingsTab.Controls, R.string.settings_multitap_mode),
        entry(SettingsTab.Controls, R.string.settings_pad_vibration_strength),
        entry(SettingsTab.Controls, R.string.settings_pad_vibration_test),
        entry(SettingsTab.Controls, R.string.settings_pad_vibration_fallback),
        entry(SettingsTab.Controls, R.string.settings_keyboard_input),
        entry(SettingsTab.Controls, R.string.settings_mouse_input),
        entry(SettingsTab.Controls, R.string.settings_keyboard_mapping_title),
        entry(SettingsTab.Controls, R.string.settings_mouse_mapping_title),
        entry(SettingsTab.Controls, R.string.settings_mouse_aim_mode),
        entry(SettingsTab.Controls, R.string.settings_mouse_sensitivity),
        entry(SettingsTab.Controls, R.string.settings_mouse_capture),
        entry(SettingsTab.Library, R.string.settings_bios_path),
        entry(SettingsTab.Library, R.string.settings_game_path),
        entry(SettingsTab.Library, R.string.emulator_data_location_title),
        entry(SettingsTab.Library, R.string.files_title),
        entry(SettingsTab.Library, R.string.settings_memory_cards_tab),
        entry(SettingsTab.Library, R.string.settings_cover_art_style),
        entry(SettingsTab.Library, R.string.settings_cover_download_url),
        entry(SettingsTab.Library, R.string.settings_clear_cover_cache),
        entry(SettingsTab.Library, R.string.settings_reset_custom_covers),
        entry(SettingsTab.Library, R.string.settings_backup_export_title),
        entry(SettingsTab.Library, R.string.settings_backup_restore_title),
        entry(SettingsTab.Library, R.string.drive_title),
        entry(SettingsTab.Graphics, R.string.settings_renderer),
        entry(SettingsTab.Graphics, R.string.settings_upscale),
        entry(SettingsTab.Graphics, R.string.settings_aspect_ratio),
        entry(SettingsTab.Graphics, R.string.settings_display_crop),
        entry(SettingsTab.Graphics, R.string.settings_retroarch_shaders),
        entry(SettingsTab.Graphics, R.string.settings_shader_preset),
        entry(SettingsTab.Graphics, R.string.settings_shader_pack_download),
        entry(SettingsTab.Graphics, R.string.settings_shader_pack_import),
        entry(SettingsTab.Patches, R.string.settings_patches_download),
        entry(SettingsTab.Patches, R.string.settings_patches_source_official),
        entry(SettingsTab.Patches, R.string.settings_patches_custom_url),
        entry(SettingsTab.Patches, R.string.settings_widescreen_patches),
        entry(SettingsTab.Emulation, R.string.settings_show_fps),
        entry(SettingsTab.Emulation, R.string.settings_frame_limit),
        entry(SettingsTab.Emulation, R.string.settings_target_fps),
        entry(SettingsTab.Emulation, R.string.settings_frame_skip),
        entry(SettingsTab.Emulation, R.string.settings_enable_icache_emulation),
        entry(SettingsTab.Emulation, R.string.settings_fast_boot),
        entry(SettingsTab.Emulation, R.string.settings_fps_overlay_mode),
        entry(SettingsTab.Emulation, R.string.settings_fps_overlay_position),
        entry(SettingsTab.Emulation, R.string.settings_fps_overlay_scale),
        entry(SettingsTab.Emulation, R.string.settings_fps_overlay_metrics),
        if (hasSecondaryDisplay) entry(SettingsTab.DualScreen, R.string.settings_dual_screen_tab) else null,
        if (hasSecondaryDisplay) entry(SettingsTab.DualScreen, R.string.settings_companion_display_mode) else null,
        if (hasSecondaryDisplay) entry(SettingsTab.DualScreen, R.string.settings_companion_show_performance) else null,
        entry(SettingsTab.Updates, R.string.settings_updates_tab),
        entry(SettingsTab.Pro, R.string.settings_pro_title)
    ) + coreEntries(SettingsTab.Graphics, listOfNotNull(EcrCoreOptions.option("ecr_Display_CropMode")) + EcrCoreOptions.graphicsOptions()) +
        coreEntries(SettingsTab.Emulation, EcrCoreOptions.emulationOptions()) +
        coreEntries(SettingsTab.Controls, EcrCoreOptions.controlsOptions()) +
        coreEntries(SettingsTab.Audio, EcrCoreOptions.audioOptions())).distinctBy { it.ref }
}

@Composable
internal fun SettingsSearchResults(
    query: String,
    entries: List<SettingsSearchEntry>,
    onOpen: (SettingsTab) -> Unit
) {
    val filtered = remember(entries, query) { findSettings(entries, query) }
    SettingsSection(title = stringResource(R.string.settings_search_results_title)) {
        if (filtered.isEmpty()) {
            Box(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(horizontal = 16.dp, vertical = 8.dp),
                contentAlignment = Alignment.Center
            ) {
                Text(
                    text = stringResource(R.string.settings_search_no_results),
                    style = MaterialTheme.typography.bodyMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant
                )
            }
        } else {
            filtered.forEach { entry ->
                SettingsItem(
                    icon = entry.tab.icon(),
                    label = entry.title,
                    value = entry.summary,
                    onClick = { onOpen(entry.tab) }
                )
            }
        }
    }
}

/** The options whose name or tab holds [query]. */
internal fun findSettings(entries: List<SettingsSearchEntry>, query: String): List<SettingsSearchEntry> {
    val wanted = normalizeSettingsSearchToken(query)
    return entries.filter { entry -> normalizeSettingsSearchToken("${entry.title} ${entry.summary}").contains(wanted) }
}

private fun normalizeSettingsSearchToken(value: String): String {
    return value
        .lowercase()
        .replace(Regex("[^\\p{L}\\p{N}]+"), " ")
        .trim()
}
