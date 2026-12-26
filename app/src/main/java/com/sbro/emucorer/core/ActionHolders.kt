// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.core

/**
 * The buttons that hold an action, such as fast-forward, which lasts until the last of them is
 * released. Callers synchronise externally.
 */
internal class ActionHolders {
    private val holders = mutableSetOf<String>()

    /** Returns whether anything holds the action now if that changed, otherwise null. */
    fun set(id: String, held: Boolean): Boolean? {
        val before = holders.isNotEmpty()
        if (held) holders.add(id) else holders.remove(id)
        return changeSince(before)
    }

    fun removeWhere(predicate: (String) -> Boolean): Boolean? {
        val before = holders.isNotEmpty()
        holders.removeAll(predicate)
        return changeSince(before)
    }

    private fun changeSince(before: Boolean): Boolean? {
        val after = holders.isNotEmpty()
        return if (before != after) after else null
    }
}
