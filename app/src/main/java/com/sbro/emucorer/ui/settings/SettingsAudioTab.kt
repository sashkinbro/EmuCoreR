// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.VolumeOff
import androidx.compose.material.icons.automirrored.rounded.VolumeUp
import androidx.compose.material.icons.rounded.GraphicEq
import androidx.compose.material.icons.rounded.MusicNote
import androidx.compose.material.icons.rounded.Speed
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.res.stringResource
import androidx.lifecycle.viewmodel.compose.viewModel
import com.sbro.emucorer.R
import com.sbro.emucorer.core.AudioDefaults
import com.sbro.emucorer.core.EcrCoreOptions
import com.sbro.emucorer.core.NativeApp
import kotlin.math.roundToInt

internal fun LazyListScope.audioTab(state: SettingsUiState, viewModel: SettingsViewModel) {
    settingsPart("audio-control") { AudioControlSection(state, viewModel) }
    settingsPart("audio-output") { AudioOutputSection(state, viewModel) }
    settingsPart("audio-core") { CoreAudioSection(state, viewModel) }
}

@Composable
private fun AudioControlSection(state: SettingsUiState, viewModel: SettingsViewModel) {
    SettingsSection(title = stringResource(R.string.settings_audio_control)) {
        ToggleItem(
            icon = Icons.AutoMirrored.Rounded.VolumeOff,
            title = stringResource(R.string.settings_audio_mute),
            subtitle = stringResource(R.string.settings_audio_mute_desc),
            checked = state.audioMuted,
            onCheckedChange = viewModel::setAudioMuted,
            helpText = stringResource(R.string.settings_help_audio_mute),
            onResetToDefault = { viewModel.setAudioMuted(SettingsDefaults.audioMuted) }
        )
        SliderItem(
            icon = Icons.AutoMirrored.Rounded.VolumeUp,
            title = stringResource(R.string.settings_audio_volume),
            subtitle = "${state.audioVolume}%",
            value = state.audioVolume.toFloat(),
            range = AudioDefaults.VOLUME_MIN.toFloat()..AudioDefaults.VOLUME_MAX.toFloat(),
            steps = 0,
            onValueChange = { viewModel.setAudioVolume(it.roundToInt()) },
            valueLabel = { "${it.roundToInt()}%" },
            helpText = stringResource(R.string.settings_help_audio_volume),
            onResetToDefault = { viewModel.setAudioVolume(SettingsDefaults.audioVolume) }
        )
    }
}

@Composable
private fun AudioOutputSection(state: SettingsUiState, viewModel: SettingsViewModel) {
    SettingsSection(title = stringResource(R.string.settings_audio_output)) {
        SliderItem(
            icon = Icons.Rounded.GraphicEq,
            title = stringResource(R.string.settings_audio_output_latency),
            subtitle = "${state.audioOutputLatencyMs} ms",
            value = state.audioOutputLatencyMs.toFloat(),
            range = AudioDefaults.OUTPUT_LATENCY_MS_MIN.toFloat()..
                AudioDefaults.OUTPUT_LATENCY_MS_MAX.toFloat(),
            steps = 0,
            onValueChange = { viewModel.setAudioOutputLatencyMs(it.roundToInt()) },
            valueLabel = { "${it.roundToInt()} ms" },
            helpText = stringResource(R.string.settings_help_audio_output_latency),
            onResetToDefault = {
                viewModel.setAudioOutputLatencyMs(SettingsDefaults.audioOutputLatencyMs)
            }
        )
        ToggleItem(
            icon = Icons.Rounded.Speed,
            title = stringResource(R.string.settings_audio_minimal_latency),
            subtitle = stringResource(R.string.settings_audio_minimal_latency_desc),
            checked = state.audioMinimalOutputLatency,
            onCheckedChange = viewModel::setAudioMinimalOutputLatency,
            helpText = stringResource(R.string.settings_help_audio_minimal_latency),
            onResetToDefault = {
                viewModel.setAudioMinimalOutputLatency(SettingsDefaults.audioMinimalOutputLatency)
            }
        )
    }
}

@Composable
private fun CoreAudioSection(state: SettingsUiState, viewModel: SettingsViewModel) {
    SettingsSection(title = stringResource(R.string.settings_core_audio)) {
        ToggleItem(
            icon = Icons.Rounded.MusicNote,
            title = stringResource(R.string.settings_enable_cdda_audio),
            helpText = stringResource(R.string.help_app_cdda),
            subtitle = stringResource(R.string.settings_enable_cdda_audio_desc),
            checked = state.enableCddaAudio,
            onCheckedChange = viewModel::setEnableCddaAudio,
            onResetToDefault = { viewModel.setEnableCddaAudio(SettingsDefaults.enableCddaAudio) }
        )
        var coreAudioOptionsVersion by remember { mutableIntStateOf(0) }
        CoreOptionSettingsRows(
            options = remember { EcrCoreOptions.audioOptions() },
            version = coreAudioOptionsVersion,
            onValueChange = { key, value ->
                NativeApp.setCoreOption(key, value)
                coreAudioOptionsVersion++
            }
        )
    }
}
