// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import android.content.Context
import com.sbro.emucorer.core.DocumentPathResolver
import com.sbro.emucorer.core.EmulatorBridge
import com.sbro.emucorer.core.GameMetadata
import com.sbro.emucorer.data.GameRepository
import com.sbro.emucorer.data.ps1.Ps1TitleIndexRepository
import java.io.File

/** What is known about the game at [path], from its disc, its file name and the list of PS1 games. */
internal fun describeGame(context: Context, path: String, metadata: GameMetadata, isFile: Boolean): PlayedGame {
    val title = EmulatorBridge.cleanGameDisplayTitle(metadata.title, path)
    val fileRegion = regionOfFile(context, path)
    val serial = metadata.serial?.takeIf(String::isNotBlank)
        // The name of the file may have no serial: look for one by the title.
        ?: Ps1TitleIndexRepository(context)
            .serialForTitle(title, when (fileRegion) { "NTSC" -> 'U'; "PAL" -> 'E'; else -> null })
            ?.let(::formatDiscSerial)
            .orEmpty()
    return PlayedGame(
        path = path,
        title = title,
        serial = serial,
        regionLabel = regionOfSerial(serial) ?: fileRegion.orEmpty(),
        coverPath = GameRepository().findCoverForGame(
            path = path,
            context = context,
            serial = serial.takeIf(String::isNotBlank),
            title = title
        ),
        source = if (path.startsWith("content://")) "content_uri" else if (isFile) "file" else "unknown"
    )
}

private val NOT_ALPHANUMERIC = Regex("[^A-Z0-9]")

internal fun formatDiscSerial(serial: String): String {
    val compact = serial.uppercase().replace(NOT_ALPHANUMERIC, "")
    return if (compact.length >= 8) "${compact.take(4)}-${compact.substring(4)}" else serial
}

internal fun regionOfSerial(serial: String): String? =
    when (serial.uppercase().replace(NOT_ALPHANUMERIC, "").take(4)) {
        "SCUS", "SLUS", "SCPS", "SLPS", "SLPM", "SCPM", "PAPX", "PBPX", "ESPM", "PCPX" -> "NTSC"
        "SCES", "SLES", "SCED", "SLED" -> "PAL"
        else -> null
    }

private fun regionOfFile(context: Context, path: String): String? {
    if (path.isBlank()) return null
    val name = if (path.startsWith("content://")) DocumentPathResolver.getDisplayName(context, path) else File(path).name
    return regionOfFileName(name)
}

internal fun regionOfFileName(name: String): String? {
    val lower = name.lowercase()
    return when {
        "usa" in lower || "(u)" in lower || "ntsc-u" in lower || "us " in lower -> "NTSC"
        "japan" in lower || "jpn" in lower || "(j)" in lower || "ntsc-j" in lower -> "NTSC"
        "europe" in lower || "eur" in lower || "(e)" in lower || "pal" in lower -> "PAL"
        else -> null
    }
}
