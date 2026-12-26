// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import com.sbro.emucorer.ui.common.helpAside
import com.sbro.emucorer.ui.common.HelpAside
import com.sbro.emucorer.ui.common.NameAndChoices
import com.sbro.emucorer.ui.common.SliderFocus
import com.sbro.emucorer.ui.common.nameFocus
import com.sbro.emucorer.ui.common.sliderGroup
import com.sbro.emucorer.ui.common.sliderHelp
import android.widget.Toast
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.layout.layout
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import com.sbro.emucorer.R
import com.sbro.emucorer.core.EcrCoreOptionStrings
import com.sbro.emucorer.core.EcrCoreOptions
import com.sbro.emucorer.core.EcrOptions
import com.sbro.emucorer.data.PerGameSettings
import com.sbro.emucorer.ui.common.FadingLazyRow
import com.sbro.emucorer.ui.common.SyncedSlider
import com.sbro.emucorer.ui.common.TitleWithHelp
import com.sbro.emucorer.ui.common.gamepadFocusableCard
import com.sbro.emucorer.ui.common.premiumFilterChipColors
import com.sbro.emucorer.ui.common.tvFocusGroup
import com.sbro.emucorer.ui.theme.neon.neonChipShape
import com.sbro.emucorer.ui.theme.neon.neonShape
import com.sbro.emucorer.ui.theme.style.FilterChip
import com.sbro.emucorer.ui.theme.style.Surface
import com.sbro.emucorer.ui.theme.style.Switch

private val GameSettingsSectionContentPadding = 16.dp

@Composable
internal fun EditorSection(
    title: String,
    content: @Composable () -> Unit
) {
    Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
        Text(
            text = title,
            style = MaterialTheme.typography.titleSmall.copy(fontWeight = FontWeight.Bold),
            color = MaterialTheme.colorScheme.onSurface
        )
        Surface(
            modifier = Modifier.fillMaxWidth(),
            shape = neonShape(22.dp),
            color = MaterialTheme.colorScheme.surface,
            tonalElevation = 2.dp,
            border = BorderStroke(
                width = 1.dp,
                color = MaterialTheme.colorScheme.outlineVariant.copy(alpha = 0.72f)
            )
        ) {
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(GameSettingsSectionContentPadding),
                verticalArrangement = Arrangement.spacedBy(14.dp)
            ) {
                content()
            }
        }
    }
}

@Composable
internal fun CoreOptionManagerRows(
    options: List<EcrCoreOptions.Option>,
    draft: PerGameSettings,
    onDraftChange: (PerGameSettings) -> Unit
) {
    val valueOf: (EcrCoreOptions.Option) -> String = { option ->
        draft.coreOptions[option.key] ?: EcrOptions.value(option.key) ?: option.defaultValue
    }
    options.forEach { option ->
        val values = option.choices.map { it.value }
        val current = valueOf(option)
        val enabled = EcrCoreOptions.hasEffect(option.key, valueOf)
        val index = values.indexOf(current).let { if (it >= 0) it else 0 }
        val titleRes = EcrCoreOptionStrings.optionLabelRes[option.key]
        val title = if (titleRes != null) stringResource(titleRes) else option.label
        val descRes = EcrCoreOptionStrings.optionDescriptionRes[option.key]
        val help = if (descRes != null) {
            stringResource(descRes)
        } else {
            option.description.takeIf { it.isNotBlank() }
        }
        if (option.isBooleanToggle) {
            ToggleRow(
                title = title,
                checked = current.equals("true", ignoreCase = true),
                enabled = enabled,
                onCheckedChange = { on ->
                    onDraftChange(draft.copy(coreOptions = draft.coreOptions + (option.key to on.toString())))
                },
                helpText = help,
                onResetToDefault = {
                    onDraftChange(draft.copy(coreOptions = draft.coreOptions - option.key))
                }
            )
        } else {
            SelectionRow(
                title = title,
                options = option.choices.mapIndexed { choiceIndex, choice ->
                    val choiceRes = EcrCoreOptionStrings.choiceLabelRes[choice.label]
                    choiceIndex to (if (choiceRes != null) stringResource(choiceRes) else choice.label)
                },
                selectedValue = index,
                enabled = enabled,
                onSelected = { selected ->
                    values.getOrNull(selected)?.let { value ->
                        onDraftChange(draft.copy(coreOptions = draft.coreOptions + (option.key to value)))
                    }
                },
                helpText = help,
                onResetToDefault = {
                    onDraftChange(draft.copy(coreOptions = draft.coreOptions - option.key))
                },
                alwaysScroll = true
            )
        }
    }
}

@Composable
internal fun SelectionRow(
    title: String,
    options: List<Pair<Int, String>>,
    selectedValue: Int,
    onSelected: (Int) -> Unit,
    helpText: String? = null,
    onResetToDefault: (() -> Unit)? = null,
    alwaysScroll: Boolean = false,
    enabled: Boolean = true
) {
    val interactionSource = remember { MutableInteractionSource() }
    val context = LocalContext.current
    val resetToast = stringResource(R.string.settings_reset_to_default_toast)
    NameAndChoices(10.dp) {
        Row(
            modifier = Modifier.nameFocus(helpText).combinedClickable(
                interactionSource = interactionSource,
                indication = null,
                onClick = {},
                onLongClick = onResetToDefault.takeIf { enabled }?.let {
                    {
                        it()
                        Toast.makeText(context, resetToast, Toast.LENGTH_SHORT).show()
                    }
                }
            ),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp)
        ) {
            TitleWithHelp(
                text = title,
                helpText = helpText,
                onResetToDefault = onResetToDefault.takeIf { enabled },
                style = MaterialTheme.typography.bodyMedium.copy(fontWeight = FontWeight.SemiBold),
                color = MaterialTheme.colorScheme.onSurface.copy(alpha = if (enabled) 1f else 0.5f),
                modifier = Modifier.weight(1f)
            )
        }
        if (alwaysScroll || options.size > 3) {
            FadingLazyRow(
                modifier = Modifier
                    .fillMaxWidth()
                    .sectionContentFullBleed()
                    .tvFocusGroup(),
                contentPadding = PaddingValues(horizontal = GameSettingsSectionContentPadding),
                horizontalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                items(options, key = { it.first }) { (value, label) ->
                    val optionInteractionSource = remember { MutableInteractionSource() }
                    FilterChip(
                        shape = neonChipShape(),
                        selected = selectedValue == value,
                        enabled = enabled,
                        onClick = { onSelected(value) },
                        interactionSource = optionInteractionSource,
                        colors = premiumFilterChipColors(),
                        label = { Text(label) }
                    )
                }
            }
        } else {
            FlowRow(
                modifier = Modifier.tvFocusGroup(),
                horizontalArrangement = Arrangement.spacedBy(8.dp),
                verticalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                options.forEach { (value, label) ->
                    val optionInteractionSource = remember { MutableInteractionSource() }
                    FilterChip(
                        shape = neonChipShape(),
                        selected = selectedValue == value,
                        enabled = enabled,
                        onClick = { onSelected(value) },
                        interactionSource = optionInteractionSource,
                        colors = premiumFilterChipColors(),
                        label = { Text(label) }
                    )
                }
            }
        }
    }
}

/** [SelectionRow] for bit flags: every chip toggles its own bit. */
@Composable
internal fun BitmaskSelectionRow(
    title: String,
    options: List<Pair<Int, String>>,
    selectedMask: Int,
    onToggle: (Int) -> Unit,
    helpText: String? = null,
    onResetToDefault: (() -> Unit)? = null
) {
    val interactionSource = remember { MutableInteractionSource() }
    val context = LocalContext.current
    val resetToast = stringResource(R.string.settings_reset_to_default_toast)
    NameAndChoices(10.dp) {
        Row(
            modifier = Modifier.nameFocus(helpText).combinedClickable(
                interactionSource = interactionSource,
                indication = null,
                onClick = {},
                onLongClick = onResetToDefault?.let {
                    {
                        it()
                        Toast.makeText(context, resetToast, Toast.LENGTH_SHORT).show()
                    }
                }
            ),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp)
        ) {
            TitleWithHelp(
                text = title,
                helpText = helpText,
                onResetToDefault = onResetToDefault,
                style = MaterialTheme.typography.bodyMedium.copy(fontWeight = FontWeight.SemiBold),
                color = MaterialTheme.colorScheme.onSurface,
                modifier = Modifier.weight(1f)
            )
        }
        FadingLazyRow(
            modifier = Modifier
                .fillMaxWidth()
                .sectionContentFullBleed()
                .tvFocusGroup(),
            contentPadding = PaddingValues(horizontal = GameSettingsSectionContentPadding),
            horizontalArrangement = Arrangement.spacedBy(8.dp)
        ) {
            items(options, key = { it.first }) { (value, label) ->
                val optionInteractionSource = remember { MutableInteractionSource() }
                FilterChip(
                    shape = neonChipShape(),
                    selected = selectedMask and value != 0,
                    onClick = { onToggle(value) },
                    interactionSource = optionInteractionSource,
                    colors = premiumFilterChipColors(),
                    label = { Text(label) }
                )
            }
        }
    }
}

@Composable
internal fun ToggleRow(
    title: String,
    checked: Boolean,
    onCheckedChange: (Boolean) -> Unit,
    helpText: String? = null,
    onResetToDefault: (() -> Unit)? = null,
    enabled: Boolean = true
) {
    val aside = remember { HelpAside() }
    val interactionSource = remember { MutableInteractionSource() }
    val context = LocalContext.current
    val resetToast = stringResource(R.string.settings_reset_to_default_toast)
    val shape = neonShape(14.dp)
    Row(
        modifier = Modifier
            .fillMaxWidth()
            .helpAside(aside, helpText != null)
            .combinedClickable(
                interactionSource = interactionSource,
                indication = null,
                enabled = enabled,
                onClick = { onCheckedChange(!checked) },
                onLongClick = onResetToDefault.takeIf { enabled }?.let {
                    {
                        it()
                        Toast.makeText(context, resetToast, Toast.LENGTH_SHORT).show()
                    }
                }
            )
            .gamepadFocusableCard(
                shape = shape,
                interactionSource = interactionSource,
                addFocusTarget = false
            )
            .padding(horizontal = 10.dp, vertical = 8.dp),
        verticalAlignment = Alignment.CenterVertically
    ) {
        Row(
            modifier = Modifier.weight(1f),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp)
        ) {
            TitleWithHelp(
                text = title,
                helpText = helpText,
                focusRequester = aside.button,
                returnFocusRequester = aside.row,
                onResetToDefault = onResetToDefault.takeIf { enabled },
                style = MaterialTheme.typography.bodyMedium.copy(fontWeight = FontWeight.SemiBold),
                modifier = Modifier.weight(1f),
                color = MaterialTheme.colorScheme.onSurface.copy(alpha = if (enabled) 1f else 0.5f)
            )
        }
        Switch(
            checked = checked,
            onCheckedChange = null,
            enabled = enabled
        )
    }
}

@Composable
internal fun SliderRow(
    title: String,
    value: Float,
    valueLabel: String,
    range: ClosedFloatingPointRange<Float>,
    steps: Int,
    onValueChange: (Float) -> Unit,
    valueLabelForValue: ((Float) -> String)? = null,
    helpText: String? = null,
    onResetToDefault: (() -> Unit)? = null
) {
    var sliderValue by remember { mutableFloatStateOf(value) }
    val sliderFocus = remember { SliderFocus() }
    val interactionSource = remember { MutableInteractionSource() }
    val context = LocalContext.current
    val resetToast = stringResource(R.string.settings_reset_to_default_toast)

    LaunchedEffect(value) {
        sliderValue = value
    }

    Column(Modifier.sliderGroup(sliderFocus), verticalArrangement = Arrangement.spacedBy(10.dp)) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .nameFocus(helpText)
                .combinedClickable(
                    interactionSource = interactionSource,
                    indication = null,
                    onClick = {},
                    onLongClick = onResetToDefault?.let {
                        {
                            it()
                            Toast.makeText(context, resetToast, Toast.LENGTH_SHORT).show()
                        }
                    }
                ),
            verticalAlignment = Alignment.CenterVertically
        ) {
            Row(
                modifier = Modifier.weight(1f),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                TitleWithHelp(
                    text = title,
                    helpText = helpText,
                    onResetToDefault = onResetToDefault,
                    style = MaterialTheme.typography.bodyMedium.copy(fontWeight = FontWeight.SemiBold),
                    modifier = Modifier.weight(1f).sliderHelp(sliderFocus),
                    color = MaterialTheme.colorScheme.onSurface
                )
            }
            Text(
                text = valueLabelForValue?.invoke(sliderValue) ?: valueLabel,
                style = MaterialTheme.typography.labelLarge,
                color = MaterialTheme.colorScheme.primary
            )
        }
        SyncedSlider(
            value = sliderValue,
            onValueChange = {
                sliderValue = it
                onValueChange(it)
            },
            valueRange = range,
            steps = steps
        )
    }
}

@Composable
internal fun ManagerActionButton(
    modifier: Modifier = Modifier,
    icon: ImageVector,
    title: String,
    onClick: () -> Unit
) {
    Surface(
        modifier = modifier,
        shape = neonShape(16.dp),
        color = MaterialTheme.colorScheme.primary.copy(alpha = 0.08f),
        border = BorderStroke(
            width = 1.dp,
            color = MaterialTheme.colorScheme.primary.copy(alpha = 0.10f)
        ),
        onClick = onClick
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 14.dp, vertical = 14.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(10.dp)
        ) {
            Icon(
                imageVector = icon,
                contentDescription = null,
                tint = MaterialTheme.colorScheme.primary
            )
            Text(
                text = title,
                style = MaterialTheme.typography.bodyMedium.copy(fontWeight = FontWeight.SemiBold),
                color = MaterialTheme.colorScheme.onSurface
            )
        }
    }
}

/** For rows that scroll sideways: they reach the edges of their section. */
internal fun Modifier.sectionContentFullBleed(): Modifier = bleed(GameSettingsSectionContentPadding)

/** Wider than its place by [side] on both sides. */
internal fun Modifier.bleed(side: Dp): Modifier = layout { measurable, constraints ->
    val sidePadding = side.roundToPx()
    val placeable = measurable.measure(
        constraints.copy(
            minWidth = constraints.minWidth + sidePadding * 2,
            maxWidth = constraints.maxWidth + sidePadding * 2
        )
    )
    layout(constraints.maxWidth, placeable.height) { placeable.placeRelative(-sidePadding, 0) }
}
