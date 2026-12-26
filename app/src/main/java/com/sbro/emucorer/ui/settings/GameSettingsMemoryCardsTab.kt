// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import android.widget.Toast
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.setValue
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import com.sbro.emucorer.R
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.MEMORY_CARD_OPTION_CREATE
import com.sbro.emucorer.data.MEMORY_CARD_OPTION_GLOBAL
import com.sbro.emucorer.data.MEMORY_CARD_OPTION_NONE
import com.sbro.emucorer.data.MemoryCardInfo
import com.sbro.emucorer.data.MemoryCardRepository
import com.sbro.emucorer.data.PerGameSettings
import com.sbro.emucorer.data.canCreateDedicatedCard
import com.sbro.emucorer.data.foreignDedicatedCardNames
import com.sbro.emucorer.data.memoryCardOptionFor
import com.sbro.emucorer.data.memoryCardSelectionForOption
import com.sbro.emucorer.data.perGameCardBaseName
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

@Composable
internal fun GameMemoryCardsSection(
    draft: PerGameSettings,
    foreignDedicatedCardNames: Set<String>,
    onDraftChange: (PerGameSettings) -> Unit
) {
    val context = LocalContext.current
    // A card takes a moment to make, the profile can change meanwhile.
    val latest by rememberUpdatedState(draft)
    val memoryCardRepository = remember(context) {
        MemoryCardRepository(context, AppPreferences(context))
    }
    var memoryCards by remember { mutableStateOf(emptyList<MemoryCardInfo>()) }
    var isCreatingCard by remember { mutableStateOf(false) }
    val scope = rememberCoroutineScope()
    val createCardLabel = stringResource(R.string.per_game_memory_card_create)
    val createCardFailedMessage = stringResource(R.string.memory_card_create_failed)
    LaunchedEffect(memoryCardRepository, draft.gameKey) {
        memoryCards = withContext(Dispatchers.IO) { memoryCardRepository.listCards() }
    }
    val canCreateOwnCard = remember(draft.dedicatedMemoryCards, memoryCards) {
        canCreateDedicatedCard(draft.dedicatedMemoryCards, memoryCards)
    }

    fun createDedicatedCard(assign: (String) -> Unit) {
        if (isCreatingCard) return
        scope.launch {
            isCreatingCard = true
            val created = withContext(Dispatchers.IO) {
                memoryCardRepository.ensureGameCard(
                    perGameCardBaseName(draft.gameSerial, draft.gameTitle)
                )
            }
            if (created != null) {
                memoryCards = withContext(Dispatchers.IO) { memoryCardRepository.listCards() }
                assign(created)
            } else {
                Toast.makeText(context, createCardFailedMessage, Toast.LENGTH_SHORT).show()
            }
            isCreatingCard = false
        }
    }

    EditorSection(title = stringResource(R.string.per_game_memory_cards_title)) {
        Text(
            text = stringResource(R.string.per_game_memory_cards_desc),
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant
        )
        MemoryCardSlotSelectionRow(
            title = stringResource(R.string.memory_card_slot_1),
            cards = memoryCards,
            selectedCardName = draft.memoryCardSlot1,
            excludedCardName = draft.memoryCardSlot2,
            hiddenCardNames = foreignDedicatedCardNames,
            createCardLabel = createCardLabel,
            showCreateCardOption = canCreateOwnCard,
            helpText = stringResource(R.string.settings_help_per_game_memory_cards),
            onCreateDedicatedCard = {
                createDedicatedCard { name ->
                    if (name.equals(latest.memoryCardSlot2, ignoreCase = true)) {
                        return@createDedicatedCard
                    }
                    onDraftChange(
                        latest.copy(
                            memoryCardSlot1 = name,
                            dedicatedMemoryCards = (latest.dedicatedMemoryCards + name)
                                .distinctBy { it.lowercase() }
                        )
                    )
                }
            },
            onSelected = { onDraftChange(draft.copy(memoryCardSlot1 = it)) }
        )
        MemoryCardSlotSelectionRow(
            title = stringResource(R.string.memory_card_slot_2),
            cards = memoryCards,
            selectedCardName = draft.memoryCardSlot2,
            excludedCardName = draft.memoryCardSlot1,
            hiddenCardNames = foreignDedicatedCardNames,
            createCardLabel = createCardLabel,
            showCreateCardOption = canCreateOwnCard,
            helpText = stringResource(R.string.settings_help_per_game_memory_cards),
            onCreateDedicatedCard = {
                createDedicatedCard { name ->
                    if (name.equals(latest.memoryCardSlot1, ignoreCase = true)) {
                        return@createDedicatedCard
                    }
                    onDraftChange(
                        latest.copy(
                            memoryCardSlot2 = name,
                            dedicatedMemoryCards = (latest.dedicatedMemoryCards + name)
                                .distinctBy { it.lowercase() }
                        )
                    )
                }
            },
            onSelected = { onDraftChange(draft.copy(memoryCardSlot2 = it)) }
        )
    }
}

@Composable
private fun MemoryCardSlotSelectionRow(
    title: String,
    cards: List<MemoryCardInfo>,
    selectedCardName: String?,
    excludedCardName: String?,
    hiddenCardNames: Set<String>,
    createCardLabel: String,
    showCreateCardOption: Boolean,
    helpText: String? = null,
    onCreateDedicatedCard: () -> Unit,
    onSelected: (String?) -> Unit
) {
    val useGlobalLabel = stringResource(R.string.settings_use_global)
    val noneLabel = stringResource(R.string.memory_card_slot_empty)
    val options = remember(
        cards,
        excludedCardName,
        hiddenCardNames,
        selectedCardName,
        showCreateCardOption,
        useGlobalLabel,
        noneLabel,
        createCardLabel
    ) {
        buildList {
            add(MEMORY_CARD_OPTION_GLOBAL to useGlobalLabel)
            add(MEMORY_CARD_OPTION_NONE to noneLabel)
            cards.forEachIndexed { index, card ->
                val isHidden = card.name.lowercase() in hiddenCardNames
                val isSelected = card.name.equals(selectedCardName, ignoreCase = true)
                if (!card.name.equals(excludedCardName, ignoreCase = true) && (!isHidden || isSelected)) {
                    add(index + 1 to card.name)
                }
            }
            if (showCreateCardOption) {
                add(MEMORY_CARD_OPTION_CREATE to createCardLabel)
            }
        }
    }
    SelectionRow(
        title = title,
        options = options,
        selectedValue = memoryCardOptionFor(selectedCardName, cards),
        helpText = helpText,
        onSelected = { value ->
            if (value == MEMORY_CARD_OPTION_CREATE) {
                onCreateDedicatedCard()
            } else {
                onSelected(memoryCardSelectionForOption(value, cards))
            }
        },
        onResetToDefault = { onSelected(null) },
        alwaysScroll = true
    )
}
