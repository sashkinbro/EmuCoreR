// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.runtime.Composable
import androidx.compose.ui.res.stringResource
import com.sbro.emucorer.R
import com.sbro.emucorer.core.AudioDefaults
import com.sbro.emucorer.core.EcrCoreOptions
import com.sbro.emucorer.data.PerGameSettings
import kotlin.math.roundToInt

internal fun LazyListScope.gameAudioTab(
    draft: PerGameSettings,
    defaultProfile: PerGameSettings,
    onDraftChange: (PerGameSettings) -> Unit
) {
    item(key = "volume") { VolumeSection(draft, defaultProfile, onDraftChange) }
    item(key = "output") { OutputSection(draft, defaultProfile, onDraftChange) }
    item(key = "core-audio") { CoreSoundSection(draft, defaultProfile, onDraftChange) }
}

@Composable
private fun VolumeSection(
    draft: PerGameSettings,
    defaultProfile: PerGameSettings,
    onDraftChange: (PerGameSettings) -> Unit
) {
    EditorSection(title = stringResource(R.string.settings_audio_control)) {
        ToggleRow(
            title = stringResource(R.string.settings_audio_mute),
            checked = draft.audioMuted,
            onCheckedChange = { onDraftChange(draft.copy(audioMuted = it)) },
            helpText = stringResource(R.string.settings_help_audio_mute),
            onResetToDefault = {
                onDraftChange(draft.copy(audioMuted = defaultProfile.audioMuted))
            }
        )
        SliderRow(
            title = stringResource(R.string.settings_audio_volume),
            value = draft.audioVolume.toFloat(),
            valueLabel = "${draft.audioVolume}%",
            range = AudioDefaults.VOLUME_MIN.toFloat()..AudioDefaults.VOLUME_MAX.toFloat(),
            steps = 0,
            onValueChange = { onDraftChange(draft.copy(audioVolume = it.roundToInt())) },
            helpText = stringResource(R.string.settings_help_audio_volume),
            onResetToDefault = {
                onDraftChange(draft.copy(audioVolume = defaultProfile.audioVolume))
            }
        )
    }
}

@Composable
private fun OutputSection(
    draft: PerGameSettings,
    defaultProfile: PerGameSettings,
    onDraftChange: (PerGameSettings) -> Unit
) {
    EditorSection(title = stringResource(R.string.settings_audio_output)) {
        SliderRow(
            title = stringResource(R.string.settings_audio_output_latency),
            value = draft.audioOutputLatencyMs.toFloat(),
            valueLabel = "${draft.audioOutputLatencyMs} ms",
            range = AudioDefaults.OUTPUT_LATENCY_MS_MIN.toFloat()..
                AudioDefaults.OUTPUT_LATENCY_MS_MAX.toFloat(),
            steps = 0,
            onValueChange = { onDraftChange(draft.copy(audioOutputLatencyMs = it.roundToInt())) },
            helpText = stringResource(R.string.settings_help_audio_output_latency),
            onResetToDefault = {
                onDraftChange(
                    draft.copy(audioOutputLatencyMs = defaultProfile.audioOutputLatencyMs)
                )
            }
        )
        ToggleRow(
            title = stringResource(R.string.settings_audio_minimal_latency),
            checked = draft.audioMinimalOutputLatency,
            onCheckedChange = { onDraftChange(draft.copy(audioMinimalOutputLatency = it)) },
            helpText = stringResource(R.string.settings_help_audio_minimal_latency),
            onResetToDefault = {
                onDraftChange(
                    draft.copy(
                        audioMinimalOutputLatency = defaultProfile.audioMinimalOutputLatency
                    )
                )
            }
        )
    }
}

@Composable
private fun CoreSoundSection(
    draft: PerGameSettings,
    defaultProfile: PerGameSettings,
    onDraftChange: (PerGameSettings) -> Unit
) {
    EditorSection(title = stringResource(R.string.settings_core_audio)) {
        ToggleRow(
            title = stringResource(R.string.settings_enable_cdda_audio),
            helpText = stringResource(R.string.help_app_cdda),
            checked = draft.enableCddaAudio,
            onCheckedChange = { onDraftChange(draft.copy(enableCddaAudio = it)) },
            onResetToDefault = { onDraftChange(draft.copy(enableCddaAudio = defaultProfile.enableCddaAudio)) }
        )
        CoreOptionManagerRows(
            options = EcrCoreOptions.audioOptions(),
            draft = draft,
            onDraftChange = onDraftChange
        )
    }
}
