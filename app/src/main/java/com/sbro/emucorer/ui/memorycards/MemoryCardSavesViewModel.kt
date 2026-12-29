// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.memorycards

import android.app.Application
import android.net.Uri
import androidx.annotation.StringRes
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.sbro.emucorer.R
import com.sbro.emucorer.core.DocumentPathResolver
import com.sbro.emucorer.core.EmulatorBridge
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.ContentLibraryRepository
import com.sbro.emucorer.data.GameItem
import com.sbro.emucorer.data.MemoryCardInfo
import com.sbro.emucorer.data.MemoryCardRepository
import com.sbro.emucorer.data.memcard.CardFullException
import com.sbro.emucorer.data.memcard.CardSave
import com.sbro.emucorer.data.memcard.Ps1Card
import com.sbro.emucorer.data.memcard.SaveIcon
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.IOException
import java.io.InputStream
import java.util.zip.ZipEntry
import java.util.zip.ZipInputStream
import java.util.zip.ZipOutputStream
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.receiveAsFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext

/** A save as the screen shows it. */
internal class SaveRow(
    /** Its name on the card, one for every save there. */
    val name: String,
    val title: String,
    val blocks: Int,
    val game: GameItem?,
    val icon: SaveIcon?
) {
    val label: String get() = title.ifBlank { name }
}

internal enum class CardProblem { NEW, UNREADABLE }

internal data class CardSavesState(
    val card: MemoryCardInfo? = null,
    val loading: Boolean = true,
    val problem: CardProblem? = null,
    val saves: List<SaveRow> = emptyList(),
    val freeBlocks: Int = 0,
    /** Names marked by the user; null while nothing is being marked. */
    val marked: Set<String>? = null,
    val working: Boolean = false,
    val otherCards: List<MemoryCardInfo> = emptyList(),
    /** Titles of saves that are already where others should go, and what to do when they may be replaced. */
    val question: SaveQuestion? = null
)

internal class SaveQuestion(val taken: List<String>, val replace: () -> Unit)

internal class MemoryCardSavesViewModel(app: Application) : AndroidViewModel(app) {
    private val repository = MemoryCardRepository(app, AppPreferences(app))
    private val library = ContentLibraryRepository(app)
    private val _state = MutableStateFlow(CardSavesState())
    val state: StateFlow<CardSavesState> = _state.asStateFlow()
    private val _messages = Channel<Int>(Channel.BUFFERED)
    val messages = _messages.receiveAsFlow()
    private var loading: Job? = null
    private var cardName: String? = null

    fun open(name: String) {
        if (cardName == name) return
        cardName = name
        load()
    }

    private fun load() {
        loading?.cancel()
        loading = viewModelScope.launch {
            val cards = withContext(Dispatchers.IO) { repository.listCards() }
            val card = cards.firstOrNull { it.name == cardName }
            _state.update { it.copy(card = card, otherCards = cards.filter { other -> other.name != cardName }) }
            if (card == null) {
                _state.update { it.copy(loading = false, problem = CardProblem.UNREADABLE) }
                return@launch
            }
            val path = File(card.path)
            val games = HashMap<String, GameItem>()
            for (game in runCatching { library.loadGames() }.getOrDefault(emptyList())) {
                for (item in listOf(game) + game.discs.map { it.game }) {
                    item.serial?.let(Ps1Card::plainSerial)?.ifEmpty { null }?.let { games.putIfAbsent(it, game) }
                }
            }
            val read = withContext(Dispatchers.IO) {
                runCatching {
                    val opened = Ps1Card.open(path)
                    opened.saves().map { SaveRow(it.name, it.title, it.blocks, Ps1Card.serialOf(it.name)?.let(games::get), it.icon) } to opened.freeBlocks
                }
            }
            val (rows, free) = read.getOrElse { error ->
                if (error is CancellationException) throw error
                val fresh = withContext(Dispatchers.IO) { runCatching { Ps1Card.isNew(path) }.getOrDefault(false) }
                _state.update {
                    it.copy(loading = false, saves = emptyList(), marked = null, problem = if (fresh) CardProblem.NEW else CardProblem.UNREADABLE)
                }
                return@launch
            }
            _state.update {
                it.copy(
                    loading = false, problem = null, saves = rows, freeBlocks = free,
                    marked = it.marked?.intersect(rows.map(SaveRow::name).toSet())?.ifEmpty { null }
                )
            }
        }
    }

    fun startMarking(name: String? = null) = _state.update { it.copy(marked = setOfNotNull(name)) }
    fun stopMarking() = _state.update { it.copy(marked = null) }
    fun markAll() = _state.update { it.copy(marked = it.saves.map(SaveRow::name).toSet()) }
    fun toggle(name: String) = _state.update { it.copy(marked = it.marked?.let { marked -> if (name in marked) marked - name else marked + name }) }
    fun dropQuestion() = _state.update { it.copy(question = null) }

    fun format() = work(R.string.card_saves_formatted) { card ->
        if (!Ps1Card.isNew(card)) throw IOException("Not a new card")
        Ps1Card.format(card)
    }

    fun delete(names: Collection<String>) = work(R.string.card_saves_deleted) { Ps1Card.open(it).delete(names) }

    fun copy(names: Collection<String>, to: MemoryCardInfo, replace: Boolean = false) {
        val from = _state.value.card?.path?.let(::File) ?: return
        work(R.string.card_saves_copied) {
            val saves = Ps1Card.open(from).saves().filter { it.name in names }
            put(File(to.path), saves, replace) { copy(names, to, replace = true) }
        }
    }

    fun import(uris: List<Uri>, replace: Boolean = false) {
        if (uris.isEmpty()) return
        work(R.string.card_saves_imported) { card ->
            val saves = uris.flatMap(::readSaves)
            if (saves.isEmpty()) throw NotSavesException()
            put(card, saves, replace) { import(uris, replace = true) }
        }
    }

    private class NotSavesException : IOException()
    private class AskedException : IOException()

    private fun put(card: File, saves: List<CardSave>, replace: Boolean, again: () -> Unit) {
        if (Ps1Card.isNew(card)) Ps1Card.format(card)
        val target = Ps1Card.open(card)
        val names = saves.map { it.name }.toSet()
        val taken = target.saves().filter { it.name in names }
        if (taken.isNotEmpty() && !replace) {
            _state.update { it.copy(question = SaveQuestion(taken.map { save -> save.title.ifBlank { save.name } }) { dropQuestion(); again() }) }
            throw AskedException()
        }
        target.write(saves)
    }

    private fun readSaves(uri: Uri): List<CardSave> {
        val app = getApplication<Application>()
        val bytes = app.contentResolver.openInputStream(uri)?.use { it.readAtMost(MOST_FILE_BYTES) } ?: throw IOException("Nothing to read")
        val isZip = bytes.size > 4 && bytes[0] == 'P'.code.toByte() && bytes[1] == 'K'.code.toByte()
        if (!isZip) return listOf(parse(bytes, DocumentPathResolver.getDisplayName(app, uri.toString())))
        val out = ArrayList<CardSave>()
        ZipInputStream(bytes.inputStream()).use { zip ->
            while (true) {
                val entry = zip.nextEntry ?: break
                if (!entry.isDirectory && entry.name.endsWith(".mcs", ignoreCase = true)) {
                    out += parse(zip.readAtMost(MOST_SAVE_BYTES), entry.name.substringAfterLast('/'))
                }
            }
        }
        return out
    }

    private fun parse(bytes: ByteArray, name: String) = runCatching { CardSave.of(bytes, name) }.getOrElse { throw NotSavesException() }

    private fun InputStream.readAtMost(most: Int): ByteArray {
        val out = ByteArrayOutputStream()
        val part = ByteArray(1 shl 16)
        while (true) {
            val count = read(part)
            if (count < 0) return out.toByteArray()
            if (out.size() + count > most) throw NotSavesException()
            out.write(part, 0, count)
        }
    }

    /** One save becomes a .mcs file, more of them a .zip with such files. */
    fun export(names: List<String>, uri: Uri) = work(R.string.card_saves_exported, changes = false) { card ->
        val saves = Ps1Card.open(card).saves().filter { it.name in names }
        if (saves.isEmpty()) throw IOException("Nothing to write")
        val output = getApplication<Application>().contentResolver.openOutputStream(uri, "wt") ?: throw IOException("Nowhere to write")
        output.use { out ->
            val single = saves.singleOrNull()
            if (single != null) {
                out.write(single.toMcs())
            } else {
                ZipOutputStream(out).use { zip ->
                    for (save in saves) {
                        zip.putNextEntry(ZipEntry("${fileName(save.name)}.mcs"))
                        zip.write(save.toMcs())
                        zip.closeEntry()
                    }
                }
            }
        }
    }

    private fun work(@StringRes done: Int, changes: Boolean = true, action: suspend (File) -> Unit) {
        val card = _state.value.card?.path?.let(::File) ?: return
        viewModelScope.launch {
            // Not stopped halfway when the screen closes: a card is changed whole or not at all, a file is not left cut.
            val result = withContext(Dispatchers.IO + kotlinx.coroutines.NonCancellable) {
                lock.withLock {
                    // The core keeps the cards of a running game to itself and would write its own copy over ours.
                    if (changes && EmulatorBridge.isVmActive()) return@withLock R.string.files_game_running
                    _state.update { it.copy(working = true) }
                    try {
                        action(card)
                        done
                    } catch (_: AskedException) {
                        null
                    } catch (_: CardFullException) {
                        R.string.card_saves_full
                    } catch (_: NotSavesException) {
                        R.string.card_saves_not_a_save
                    } catch (_: Exception) {
                        R.string.files_failed
                    } catch (_: OutOfMemoryError) {
                        R.string.files_failed
                    } finally {
                        _state.update { it.copy(working = false) }
                    }
                }
            }
            if (result != null) _messages.trySend(result)
            if (result == done) _state.update { it.copy(marked = null) }
            if (changes) load()
        }
    }

    internal companion object {
        /** One card is changed at a time, whichever screen asks. */
        private val lock = Mutex()
        private const val MOST_FILE_BYTES = 8 * 1024 * 1024
        private const val MOST_SAVE_BYTES = 256 * 1024

        fun fileName(name: String) = name.replace(Regex("[^A-Za-z0-9._ -]"), "_")
    }
}
