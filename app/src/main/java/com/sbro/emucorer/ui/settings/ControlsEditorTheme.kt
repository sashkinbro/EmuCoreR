// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.compose.foundation.background
import androidx.compose.material3.ColorScheme
import androidx.compose.material3.LocalContentColor
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.graphics.Color

/**
 * The editor is a dark overlay drawn over gameplay with its own fixed palette, so it gets a fixed dark color scheme:
 * theme-aware widgets inside it (chips, buttons, switches) would otherwise take a light theme's dark text and vanish
 * on the dark panels. Shapes and UI style still follow the active theme.
 */
@Composable
internal fun ControlsEditorTheme(content: @Composable () -> Unit) {
    val appColorScheme = MaterialTheme.colorScheme
    MaterialTheme(colorScheme = ControlsEditorColorScheme) {
        CompositionLocalProvider(LocalEditorAppColorScheme provides appColorScheme, content = content)
    }
}

/** The app theme's colour scheme, as it was outside the editor's dark panels. */
private val LocalEditorAppColorScheme =
    staticCompositionLocalOf<ColorScheme?> { null }

/** Menus and dialogs opened from the editor: drawn in the app theme's colours, not the editor's dark panel ones. */
@Composable
internal fun AppThemed(content: @Composable () -> Unit) {
    val scheme = LocalEditorAppColorScheme.current
    if (scheme == null) {
        content()
    } else {
        MaterialTheme(
            colorScheme = scheme,
            typography = MaterialTheme.typography,
            shapes = MaterialTheme.shapes
        ) {
            CompositionLocalProvider(
                LocalContentColor provides scheme.onSurface,
                content = content
            )
        }
    }
}

/** The app theme's accent for the editor's active tools and Done; the editor's own blue outside a theme. */
@Composable
internal fun editorAccent(): Color = LocalEditorAppColorScheme.current?.primary ?: Color(0xFF3565FF)

@Composable
internal fun editorOnAccent(): Color = LocalEditorAppColorScheme.current?.onPrimary ?: Color.White

internal val ControlsEditorColorScheme = darkColorScheme(
    primary = Color(0xFF7C9BFF),
    onPrimary = Color.White,
    primaryContainer = Color(0xFF3565FF),
    onPrimaryContainer = Color.White,
    secondary = Color(0xFF9DB3FF),
    onSecondary = Color(0xFF0D1424),
    secondaryContainer = Color(0xFF3565FF),
    onSecondaryContainer = Color.White,
    tertiary = Color(0xFF86D7FF),
    onTertiary = Color(0xFF0D1424),
    background = Color(0xFF0D1424),
    onBackground = Color.White,
    surface = Color(0xFF111827),
    onSurface = Color.White,
    surfaceVariant = Color(0xFF1E293B),
    onSurfaceVariant = Color.White.copy(alpha = 0.74f),
    surfaceContainerLowest = Color(0xFF0A101C),
    surfaceContainerLow = Color(0xFF0F1626),
    surfaceContainer = Color(0xFF141C2E),
    surfaceContainerHigh = Color(0xFF1A2338),
    surfaceContainerHighest = Color(0xFF212B42),
    outline = Color.White.copy(alpha = 0.34f),
    outlineVariant = Color.White.copy(alpha = 0.18f)
)
