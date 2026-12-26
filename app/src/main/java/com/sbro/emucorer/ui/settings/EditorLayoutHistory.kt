// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.compose.foundation.layout.size
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import com.sbro.emucorer.data.CustomTouchControlLibrary
import com.sbro.emucorer.data.OverlayControlLayout

/** One persisted editor state: what undo/redo and saved layouts swap in and out. */
internal data class EditorLayoutSnapshot(
    val controlLayouts: Map<String, OverlayControlLayout>,
    val customControls: CustomTouchControlLibrary
)

/**
 * Undo/redo over the layouts the host has persisted. The host writes every committed edit (drag end,
 * stepper tap, reset) and hands the new state back; [settle] runs once that state has been quiet for
 * [SETTLE_MILLIS], so a multi-write edit (a reset touches every field of a control) becomes one step.
 */
internal class EditorLayoutHistory(initial: EditorLayoutSnapshot) {
    private val undoStack = ArrayDeque<EditorLayoutSnapshot>()
    private val redoStack = ArrayDeque<EditorLayoutSnapshot>()
    private var stable = initial
    /** Set while the host applies a snapshot we asked for; its echo must not become a new step. */
    private var restoring = false
    var canUndo by mutableStateOf(false)
        private set
    var canRedo by mutableStateOf(false)
        private set

    fun settle(current: EditorLayoutSnapshot) {
        if (current == stable) {
            restoring = false
            return
        }
        if (restoring) {
            restoring = false
        } else {
            undoStack.addLast(stable)
            while (undoStack.size > MAX_STEPS) undoStack.removeFirst()
            redoStack.clear()
        }
        stable = current
        refresh()
    }

    fun undo(): EditorLayoutSnapshot? = move(from = undoStack, to = redoStack)

    fun redo(): EditorLayoutSnapshot? = move(from = redoStack, to = undoStack)

    /** Records [target] as the next state (applying a saved layout), keeping the current one undoable. */
    fun push(target: EditorLayoutSnapshot) {
        if (target == stable) return
        undoStack.addLast(stable)
        while (undoStack.size > MAX_STEPS) undoStack.removeFirst()
        redoStack.clear()
        stable = target
        restoring = true
        refresh()
    }

    private fun move(from: ArrayDeque<EditorLayoutSnapshot>, to: ArrayDeque<EditorLayoutSnapshot>): EditorLayoutSnapshot? {
        val target = from.removeLastOrNull() ?: return null
        to.addLast(stable)
        stable = target
        restoring = true
        refresh()
        return target
    }

    private fun refresh() {
        canUndo = undoStack.isNotEmpty()
        canRedo = redoStack.isNotEmpty()
    }

    companion object {
        const val SETTLE_MILLIS = 350L
        const val MAX_STEPS = 60
    }
}
