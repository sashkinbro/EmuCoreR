// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.core

/** The disc image formats the app names to the player. */
object ImageConversionManager {
    val libraryFormats = listOf("CUE", "BIN", "ISO", "IMG", "CHD", "PBP", "ECM", "MDS", "ZIP", "7Z", "RAR")
    val recommendedFormats = listOf("CUE + BIN", "CHD", "ISO")
}
