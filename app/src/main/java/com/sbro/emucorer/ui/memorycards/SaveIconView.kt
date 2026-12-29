// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.memorycards

import android.graphics.Bitmap
import android.provider.Settings
import androidx.compose.foundation.Canvas
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.FilterQuality
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.compose.LocalLifecycleOwner
import androidx.lifecycle.repeatOnLifecycle
import com.sbro.emucorer.data.memcard.SaveIcon
import kotlinx.coroutines.delay

/** The icon of a save with its frames changing as on the console, every point of it a clean square. */
@Composable
internal fun SaveIconView(icon: SaveIcon, modifier: Modifier = Modifier) {
    val resolver = LocalContext.current.contentResolver
    val still = remember { runCatching { Settings.Global.getFloat(resolver, Settings.Global.ANIMATOR_DURATION_SCALE, 1f) == 0f }.getOrDefault(false) }
    val lifecycle = LocalLifecycleOwner.current.lifecycle
    val pictures = remember(icon) {
        icon.frames.map { Bitmap.createBitmap(it, SaveIcon.SIDE, SaveIcon.SIDE, Bitmap.Config.ARGB_8888).asImageBitmap() }
    }
    var shown by remember(icon) { mutableIntStateOf(0) }
    if (pictures.size > 1 && !still) {
        LaunchedEffect(icon) {
            lifecycle.repeatOnLifecycle(Lifecycle.State.RESUMED) {
                while (true) {
                    delay(icon.frameMillis)
                    shown = (shown + 1) % pictures.size
                }
            }
        }
    }
    Canvas(modifier) {
        val room = minOf(size.width, size.height).toInt()
        // Whole steps only: otherwise some points would come out wider than others.
        val side = if (room < SaveIcon.SIDE) room else room / SaveIcon.SIDE * SaveIcon.SIDE
        drawImage(
            image = pictures[shown],
            dstOffset = IntOffset(((size.width - side) / 2).toInt(), ((size.height - side) / 2).toInt()),
            dstSize = IntSize(side, side),
            filterQuality = FilterQuality.None
        )
    }
}

/** A soft light behind the icon, in the colour most of it has. */
internal fun Modifier.iconGlow(icon: SaveIcon?): Modifier {
    val seen = icon?.frames?.first()?.filter { it != 0 }?.ifEmpty { null } ?: return this
    fun part(shift: Int) = seen.sumOf { (it shr shift) and 0xFF } / seen.size
    val colour = Color(part(16), part(8), part(0))
    return drawBehind { drawRect(Brush.radialGradient(listOf(colour.copy(alpha = 0.55f), colour.copy(alpha = 0.12f)), radius = size.maxDimension * 0.7f)) }
}
