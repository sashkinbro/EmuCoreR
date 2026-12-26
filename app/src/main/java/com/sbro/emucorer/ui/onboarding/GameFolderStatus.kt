// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.onboarding

/** How the chosen game folders look to the first-run setup. */
enum class GameFolderStatus {
    NOT_CHOSEN,

    /** Chosen, but none of the folders opens. */
    UNREACHABLE,

    /** A folder opens; looking for games may take a while and must not hold the user. */
    CHECKING,

    /** A folder opens, no game was found in it. Games can be copied there later. */
    NO_GAMES,
    READY;

    /** Only a folder that opens is needed: an empty one must not stop the setup. */
    val canContinue: Boolean get() = this == CHECKING || this == NO_GAMES || this == READY

    companion object {
        /** [hasGames] is null until the search for games has finished. */
        fun of(anyChosen: Boolean, anyOpens: Boolean, hasGames: Boolean?): GameFolderStatus = when {
            !anyChosen -> NOT_CHOSEN
            !anyOpens -> UNREACHABLE
            hasGames == null -> CHECKING
            hasGames -> READY
            else -> NO_GAMES
        }
    }
}
