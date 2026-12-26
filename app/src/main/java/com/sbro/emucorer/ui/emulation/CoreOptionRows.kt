// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import androidx.compose.foundation.layout.size
import androidx.compose.runtime.Composable
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.remember
import androidx.compose.ui.res.stringResource
import com.sbro.emucorer.core.EcrCoreOptionStrings
import com.sbro.emucorer.core.EcrCoreOptions
import com.sbro.emucorer.core.NativeApp

/** The options of the core, as switches and rows of choices. */
@Composable
internal fun CoreOptionRows(
    options: List<EcrCoreOptions.Option>,
    gameValues: Map<String, String>,
    onValueChange: (String, String) -> Unit
) {
    // The core gets a new value a moment later, so the chosen one is shown from here.
    val chosen = remember { mutableStateMapOf<String, String>() }
    val change: (String, String) -> Unit = { key, value ->
        chosen[key] = value
        onValueChange(key, value)
    }
    val valueOf: (EcrCoreOptions.Option) -> String = { option ->
        chosen[option.key]
            ?: gameValues[option.key]
            ?: NativeApp.getCoreOption(option.key)
            ?: option.defaultValue
    }
    options.forEach { option ->
        val values = option.choices.map { it.value }
        val current = valueOf(option)
        val enabled = EcrCoreOptions.hasEffect(option.key, valueOf)
        val currentIndex = values.indexOf(current).let { if (it >= 0) it else 0 }
        val titleRes = EcrCoreOptionStrings.optionLabelRes[option.key]
        val title = if (titleRes != null) stringResource(titleRes) else option.label
        val descRes = EcrCoreOptionStrings.optionDescriptionRes[option.key]
        val help = if (descRes != null) {
            stringResource(descRes)
        } else {
            option.description.takeIf { it.isNotBlank() }
        }
        val choiceLabels = option.choices.map { choice ->
            val choiceRes = EcrCoreOptionStrings.choiceLabelRes[choice.label]
            if (choiceRes != null) stringResource(choiceRes) else choice.label
        }
        // Equal-width chips clip long labels; fall back to a horizontally
        // scrollable row whenever the labels cannot fit their share of the row.
        val labelsOverflow = choiceLabels.any { it.length > 30 / option.choices.size }
        if (option.isBooleanToggle) {
            SettingsToggle(
                title = title,
                checked = current.equals("true", ignoreCase = true),
                enabled = enabled,
                onCheckedChange = { on -> change(option.key, on.toString()) },
                helpText = help,
                onResetToDefault = { change(option.key, option.defaultValue) }
            )
        } else {
            LiveSelectionRow(
                title = title,
                options = option.choices.mapIndexed { index, _ ->
                    LiveSelectionOption(index, choiceLabels[index])
                },
                currentValue = currentIndex,
                enabled = enabled,
                onValueChange = { index ->
                    values.getOrNull(index)?.let { change(option.key, it) }
                },
                allowWrap = false,
                horizontalScrolling = option.choices.size > 4 || labelsOverflow,
                helpText = help,
                onResetToDefault = { change(option.key, option.defaultValue) }
            )
        }
    }
}
