// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import com.sbro.emucorer.R
import com.sbro.emucorer.core.EcrCoreOptions
import com.sbro.emucorer.core.EmulatorBridge
import com.sbro.emucorer.core.RendererDefaults
import com.sbro.emucorer.core.buildUpscaleOptions
import com.sbro.emucorer.core.upscaleKeyToMultiplier
import com.sbro.emucorer.core.upscaleMultiplierKey
import com.sbro.emucorer.data.DisplayCrop
import com.sbro.emucorer.data.PerGameSettings
import com.sbro.emucorer.data.RetroArchShaderPreset

private const val SHADER_PRESET_USE_GLOBAL = "__emucorer_use_global_shader__"

internal fun LazyListScope.gameGraphicsTab(
    draft: PerGameSettings,
    defaultProfile: PerGameSettings,
    shaderPresets: List<RetroArchShaderPreset>,
    globalShaderPreset: String,
    onRemoveShaderPresets: suspend (Set<String>) -> Boolean,
    onDraftChange: (PerGameSettings) -> Unit
) {
    item(key = "graphics") {
        GraphicsProfileSection(draft, defaultProfile, shaderPresets, globalShaderPreset, onRemoveShaderPresets, onDraftChange)
    }
}

@Composable
private fun GraphicsProfileSection(
    draft: PerGameSettings,
    defaultProfile: PerGameSettings,
    shaderPresets: List<RetroArchShaderPreset>,
    globalShaderPreset: String,
    onRemoveShaderPresets: suspend (Set<String>) -> Boolean,
    onDraftChange: (PerGameSettings) -> Unit
) {
    val maxUpscaleMultiplier = remember(draft.renderer) {
        EmulatorBridge.getMaxUpscaleMultiplier(RendererDefaults.normalizeAndroidRenderer(draft.renderer))
    }
    EditorSection(title = stringResource(R.string.game_settings_manager_section_profile)) {
        SelectionRow(
            title = stringResource(R.string.settings_renderer),
            options = listOf(
                12 to stringResource(R.string.settings_renderer_opengl),
                14 to stringResource(R.string.settings_renderer_vulkan),
                13 to stringResource(R.string.settings_renderer_software)
            ),
            selectedValue = RendererDefaults.normalizeAndroidRenderer(draft.renderer),
            onSelected = { onDraftChange(draft.copy(renderer = it)) },
            helpText = stringResource(R.string.settings_help_renderer),
            onResetToDefault = {
                onDraftChange(draft.copy(renderer = RendererDefaults.normalizeAndroidRenderer(defaultProfile.renderer)))
            }
        )
        // Internal resolution is the app-level per-game setting
        // (draft.upscaleMultiplier) - the same value the in-game
        // resolution selector edits. Exposing the raw core option
        // (ecr_GPU_ResolutionScale) here duplicated the
        // setting: the manager showed the catalogue default (1x)
        // while the game ran the in-game value, and a single edit
        // here pinned a core-option override that shadowed the
        // app-level value at launch forever.
        SelectionRow(
            title = stringResource(R.string.settings_upscale),
            helpText = stringResource(R.string.help_app_upscale),
            options = buildUpscaleOptions(stringResource(R.string.settings_upscale_native), maxUpscaleMultiplier),
            selectedValue = upscaleMultiplierKey(draft.upscaleMultiplier.coerceAtMost(maxUpscaleMultiplier.toFloat())),
            onSelected = { key ->
                onDraftChange(draft.copy(upscaleMultiplier = upscaleKeyToMultiplier(key)))
            },
            onResetToDefault = {
                onDraftChange(
                    draft.copy(
                        upscaleMultiplier = upscaleKeyToMultiplier(
                            upscaleMultiplierKey(defaultProfile.upscaleMultiplier)
                        )
                    )
                )
            }
        )
        SelectionRow(
            title = stringResource(R.string.settings_aspect_ratio),
            options = listOf(
                1 to stringResource(R.string.settings_aspect_ratio_auto),
                2 to stringResource(R.string.settings_aspect_ratio_43),
                3 to stringResource(R.string.settings_aspect_ratio_169),
                4 to stringResource(R.string.settings_aspect_ratio_107),
                0 to stringResource(R.string.emulation_aspect_stretch)
            ),
            selectedValue = draft.aspectRatio,
            onSelected = { onDraftChange(draft.copy(aspectRatio = it)) },
            helpText = stringResource(R.string.settings_help_aspect_ratio),
            onResetToDefault = {
                onDraftChange(draft.copy(aspectRatio = defaultProfile.aspectRatio))
            }
        )
        CoreOptionManagerRows(
            options = listOfNotNull(EcrCoreOptions.option("ecr_Display_CropMode")),
            draft = draft,
            onDraftChange = onDraftChange
        )
        SelectionRow(
            title = stringResource(R.string.settings_display_crop),
            options = DisplayCrop.EdgePresets.map { pixels ->
                pixels to if (pixels == 0) {
                    stringResource(R.string.ecr_choice_off)
                } else {
                    pixels.toString()
                }
            },
            selectedValue = draft.displayCrop.uniformPixels ?: -1,
            onSelected = { onDraftChange(draft.copy(displayCrop = DisplayCrop.uniform(it))) },
            helpText = stringResource(R.string.settings_display_crop_desc),
            onResetToDefault = {
                onDraftChange(draft.copy(displayCrop = defaultProfile.displayCrop))
            }
        )
        CoreOptionManagerRows(
            options = EcrCoreOptions.graphicsOptions(),
            draft = draft,
            onDraftChange = onDraftChange
        )
        val globalShaderPresetName = shaderPresets
            .firstOrNull { it.absolutePath == globalShaderPreset }
            ?.label
            ?.substringAfterLast('/')
            ?: stringResource(R.string.settings_shader_preset_none)
        val globalScopeLabel = stringResource(R.string.controls_editor_global_scope)
        val globalValueLabel = stringResource(
            R.string.emulation_shaders_global_value,
            globalShaderPresetName
        )
        val useGlobalShaderLabel = "$globalScopeLabel · $globalValueLabel"
        ShaderPresetSelector(
            title = stringResource(R.string.settings_shader_preset),
            presets = shaderPresets,
            onRemove = onRemoveShaderPresets,
            selectedPath = when (draft.shaderChainOverrideEnabled) {
                null -> SHADER_PRESET_USE_GLOBAL
                false -> ""
                true -> draft.shaderChainPreset
            },
            onSelect = { selectedPath ->
                onDraftChange(
                    when (selectedPath) {
                        SHADER_PRESET_USE_GLOBAL -> draft.copy(
                            shaderChainOverrideEnabled = null,
                            shaderChainPreset = ""
                        )
                        "" -> draft.copy(
                            shaderChainOverrideEnabled = false,
                            shaderChainPreset = ""
                        )
                        else -> draft.copy(
                            shaderChainOverrideEnabled = true,
                            shaderChainPreset = selectedPath
                        )
                    }
                )
            },
            helpText = stringResource(R.string.settings_help_shader_preset),
            leadingOptions = listOf(
                SHADER_PRESET_USE_GLOBAL to useGlobalShaderLabel
            ),
            cardHorizontalPadding = 0.dp
        )
    }
}
