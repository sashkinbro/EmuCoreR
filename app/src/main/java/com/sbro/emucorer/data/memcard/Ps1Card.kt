// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.data.memcard

import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.nio.charset.Charset
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.text.Normalizer

/** There are fewer free blocks on the card than the saves take. */
class CardFullException : IOException("The card is full")

/** One save: its name on the card and the blocks it takes, 8 KB each. */
class CardSave(val name: String, val data: ByteArray) {
    init {
        if (!isName(name)) throw IOException("Not a name of a save")
        if (data.isEmpty() || data.size % Ps1Card.BLOCK != 0 || data.size / Ps1Card.BLOCK > Ps1Card.SLOTS) throw IOException("Not a save")
    }

    val blocks: Int get() = data.size / Ps1Card.BLOCK

    /** What the game calls the save. Most write it in wide Japanese letters, shown here as plain ones. */
    val title: String by lazy {
        if (!hasHead(data)) return@lazy ""
        var end = 4
        while (end < 4 + TITLE_BYTES && data[end] != 0.toByte()) end++
        Normalizer.normalize(String(data, 4, end - 4, SHIFT_JIS), Normalizer.Form.NFKC)
            .map { if (it.isISOControl() || it == '\uFFFD') ' ' else it }.joinToString("")
            .replace(Regex("\\s+"), " ").trim()
    }

    val icon: SaveIcon? by lazy { SaveIcon.of(data) }

    /** The frame of the card's directory, then the blocks: a .mcs file, which other programs read too. */
    fun toMcs(): ByteArray = Ps1Card.entry(Ps1Card.FIRST, data.size, Ps1Card.NO_NEXT, name) + data

    companion object {
        private const val TITLE_BYTES = 64
        private const val PSV_HEAD = 0x84
        private val SHIFT_JIS: Charset = Charset.forName("Shift_JIS")

        internal fun isName(name: String) = name.length in 1..Ps1Card.NAME_BYTES && name.all { it.code in 0x20..0x7E }
        internal fun hasHead(data: ByteArray) = data.size >= Ps1Card.BLOCK && data[0] == 'S'.code.toByte() && data[1] == 'C'.code.toByte()

        /** Reads a .mcs, a .psv of the PS3, or the bare blocks in a file that is called as the save. */
        fun of(bytes: ByteArray, fileName: String): CardSave {
            if (bytes.size > PSV_HEAD && bytes[0] == 0.toByte() && String(bytes, 1, 3, Charsets.ISO_8859_1) == "VSP") {
                val data = bytes.copyOfRange(PSV_HEAD, bytes.size)
                if (!hasHead(data)) throw IOException("Not a save of this console")
                return CardSave(Ps1Card.text(bytes, 0x64, Ps1Card.NAME_BYTES), data)
            }
            if (bytes.size % Ps1Card.BLOCK == Ps1Card.FRAME && bytes[0] == Ps1Card.FIRST.toByte()) {
                val data = bytes.copyOfRange(Ps1Card.FRAME, bytes.size)
                if (!hasHead(data)) throw IOException("Not a save")
                return CardSave(Ps1Card.text(bytes, 0x0A, Ps1Card.NAME_BYTES), data)
            }
            if (hasHead(bytes) && fileName.startsWith("B")) return CardSave(fileName, bytes)
            throw IOException("Not a save")
        }
    }
}

/** The picture of a save: one to three frames of 16 by 16 points. */
class SaveIcon(val frames: List<IntArray>, val frameMillis: Long) {
    companion object {
        const val SIDE = 16
        private const val PALETTE = 0x60
        private const val PIXELS = 0x80

        fun of(data: ByteArray): SaveIcon? {
            if (!CardSave.hasHead(data)) return null
            val flag = data[2].toInt() and 0xFF
            val count = if (flag in 0x11..0x13) flag and 0xF else return null
            val palette = IntArray(16) { i ->
                val colour = (data[PALETTE + i * 2].toInt() and 0xFF) or ((data[PALETTE + i * 2 + 1].toInt() and 0xFF) shl 8)
                // Zero is not black but nothing.
                if (colour == 0) 0 else {
                    fun part(shift: Int) = ((colour shr shift) and 31).let { (it shl 3) or (it shr 2) }
                    (0xFF shl 24) or (part(0) shl 16) or (part(5) shl 8) or part(10)
                }
            }
            val frames = List(count) { frame ->
                IntArray(SIDE * SIDE) { i ->
                    val pair = data[PIXELS + frame * SIDE * SIDE / 2 + i / 2].toInt() and 0xFF
                    palette[if (i % 2 == 0) pair and 15 else pair shr 4]
                }
            }
            // The console changes two pictures every 16 of its frames and three every 11.
            return SaveIcon(frames, if (count == 3) 220L else 320L)
        }
    }
}

/**
 * The image of one memory card: 16 blocks of 8 KB. The first holds the directory, a frame of 128 bytes for each of
 * the other 15. A save is a chain of blocks.
 */
class Ps1Card private constructor(private val file: File, private val bytes: ByteArray) {
    private fun state(slot: Int) = int(frame(slot))
    private fun next(slot: Int) = (bytes[frame(slot) + 8].toInt() and 0xFF) or ((bytes[frame(slot) + 9].toInt() and 0xFF) shl 8)
    private fun isFree(slot: Int) = state(slot) !in FIRST..LAST
    private fun int(at: Int) = (0..3).fold(0) { sum, i -> sum or ((bytes[at + i].toInt() and 0xFF) shl (i * 8)) }

    val freeBlocks: Int get() = (0 until SLOTS).count(::isFree)

    /** The blocks of the save that starts in [first], in their order, and whether none of them is missing. */
    private fun chain(first: Int): Pair<List<Int>, Boolean> {
        val chain = arrayListOf(first)
        while (true) {
            val next = next(chain.last())
            if (next == NO_NEXT) return chain to true
            if (next !in 0 until SLOTS || next in chain || state(next) !in MIDDLE..LAST) return chain to false
            chain += next
        }
    }

    private fun saveAt(first: Int): CardSave {
        val (chain, whole) = chain(first)
        if (!whole) throw IOException("A broken chain")
        val data = ByteArray(chain.size * BLOCK)
        chain.forEachIndexed { i, slot -> bytes.copyInto(data, i * BLOCK, (slot + 1) * BLOCK, (slot + 2) * BLOCK) }
        return CardSave(text(bytes, frame(first) + 0x0A, NAME_BYTES), data)
    }

    /** In the order they lie on the card. One damaged save does not hide the others. */
    fun saves(): List<CardSave> = (0 until SLOTS).filter { state(it) == FIRST }.mapNotNull { runCatching { saveAt(it) }.getOrNull() }

    fun delete(names: Collection<String>) {
        names.forEach(::remove)
        store()
    }

    private fun remove(name: String) {
        for (first in 0 until SLOTS) {
            if (state(first) != FIRST || text(bytes, frame(first) + 0x0A, NAME_BYTES) != name) continue
            for (slot in chain(first).first) {
                // As the console does it: marked as deleted, the rest stays.
                bytes[frame(slot)] = (state(slot) - FIRST + DELETED).toByte()
                sign(bytes, frame(slot))
            }
        }
    }

    /** All of them or none: the file changes only when every one has found its place. */
    fun write(saves: List<CardSave>) {
        for (save in saves) {
            remove(save.name)
            val slots = (0 until SLOTS).filter(::isFree).take(save.blocks)
            if (slots.size < save.blocks) throw CardFullException()
            slots.forEachIndexed { i, slot ->
                val state = if (i == 0) FIRST else if (i == slots.lastIndex) LAST else MIDDLE
                entry(state, if (i == 0) save.data.size else 0, slots.getOrNull(i + 1) ?: NO_NEXT, if (i == 0) save.name else "")
                    .copyInto(bytes, frame(slot))
                save.data.copyInto(bytes, (slot + 1) * BLOCK, i * BLOCK, (i + 1) * BLOCK)
            }
        }
        store()
    }

    private fun store() = store(file, bytes)

    companion object {
        const val SLOTS = 15
        internal const val BLOCK = 8192
        internal const val FRAME = 128
        internal const val NAME_BYTES = 20
        internal const val FIRST = 0x51
        private const val MIDDLE = 0x52
        private const val LAST = 0x53
        private const val FREE = 0xA0
        private const val DELETED = 0xA1
        internal const val NO_NEXT = 0xFFFF
        private const val SIZE = 16 * BLOCK

        private fun frame(slot: Int) = (slot + 1) * FRAME

        private fun sign(bytes: ByteArray, at: Int) {
            var sum = 0
            for (i in at until at + FRAME - 1) sum = sum xor bytes[i].toInt()
            bytes[at + FRAME - 1] = sum.toByte()
        }

        internal fun entry(state: Int, size: Int, next: Int, name: String): ByteArray {
            val out = ByteArray(FRAME)
            out[0] = state.toByte()
            for (i in 0..3) out[4 + i] = (size shr (i * 8)).toByte()
            out[8] = next.toByte()
            out[9] = (next shr 8).toByte()
            name.forEachIndexed { i, letter -> out[0x0A + i] = letter.code.toByte() }
            sign(out, 0)
            return out
        }

        internal fun text(bytes: ByteArray, at: Int, most: Int): String {
            var end = at
            while (end < at + most && bytes[end] != 0.toByte()) end++
            return String(bytes, at, end - at, Charsets.ISO_8859_1)
        }

        private fun read(file: File): ByteArray {
            if (file.length() != SIZE.toLong()) throw IOException("Not a memory card")
            return file.readBytes()
        }

        private fun isFormatted(bytes: ByteArray) = bytes[0] == 'M'.code.toByte() && bytes[1] == 'C'.code.toByte()

        fun open(file: File): Ps1Card {
            val bytes = read(file)
            if (!isFormatted(bytes)) throw IOException("Not formatted")
            return Ps1Card(file, bytes)
        }

        /** Nothing has been written to it yet. */
        fun isNew(file: File): Boolean = read(file).let { bytes -> bytes.all { it == 0.toByte() } || bytes.all { it == (-1).toByte() } }

        fun format(file: File) = store(file, blank())

        internal fun blank(): ByteArray {
            val bytes = ByteArray(SIZE)
            for (at in listOf(0, 63 * FRAME)) {
                bytes[at] = 'M'.code.toByte()
                bytes[at + 1] = 'C'.code.toByte()
                sign(bytes, at)
            }
            for (slot in 0 until SLOTS) entry(FREE, 0, NO_NEXT, "").copyInto(bytes, frame(slot))
            // The list of worn-out frames, empty.
            for (i in 16..35) {
                for (at in listOf(0, 1, 2, 3, 8, 9)) bytes[i * FRAME + at] = -1
                sign(bytes, i * FRAME)
            }
            return bytes
        }

        /** The old card stays whole until the new one is on the storage. */
        private fun store(file: File, bytes: ByteArray) {
            val part = File.createTempFile(".card-", ".tmp", file.absoluteFile.parentFile)
            try {
                FileOutputStream(part).use {
                    it.write(bytes)
                    it.fd.sync()
                }
                Files.move(part.toPath(), file.toPath(), StandardCopyOption.REPLACE_EXISTING)
            } finally {
                part.delete()
            }
        }

        /** "BASLUS-00594..." is a save of SLUS-00594; letters and digits only, for lists write the serial in many ways. */
        fun serialOf(name: String): String? =
            Regex("^B[A-Z]([A-Z]{4})[-P]?(\\d{5})").find(name)?.let { it.groupValues[1] + it.groupValues[2] }

        fun plainSerial(serial: String) = serial.filter(Char::isLetterOrDigit).uppercase()
    }
}
