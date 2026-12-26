// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.common

internal fun Int.toRgbHex(): String = "#%06X".format(this and 0x00FFFFFF)

internal fun String.parseRgbHex(): Int? {
    val normalized = trim().removePrefix("#")
    if (normalized.length != 6) return null
    return normalized.toLongOrNull(16)?.let { (it or 0xFF000000L).toInt() }
}
