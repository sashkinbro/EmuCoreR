// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.formats

import com.sbro.emucorer.ui.common.tvReadable
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.asPaddingValues
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.navigationBars
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Description
import androidx.compose.material.icons.rounded.FolderZip
import androidx.compose.material.icons.rounded.Memory
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import com.sbro.emucorer.ui.theme.style.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import com.sbro.emucorer.R
import com.sbro.emucorer.core.LocalTvUiEnvironment
import com.sbro.emucorer.core.ImageConversionManager
import com.sbro.emucorer.ui.common.ScreenTopBar
import com.sbro.emucorer.ui.common.appScreenTopPadding
import com.sbro.emucorer.ui.common.navigationBarsHorizontalPaddingValues
import com.sbro.emucorer.ui.common.rememberDebouncedClick
import com.sbro.emucorer.ui.theme.ScreenHorizontalPadding
import com.sbro.emucorer.ui.theme.neon.neonShape
import com.sbro.emucorer.ui.common.fadingVerticalScroll

@OptIn(ExperimentalLayoutApi::class)
@Composable
fun SupportedFormatsScreen(
    onBackClick: (() -> Unit)? = null
) {
    val topInset = appScreenTopPadding()
    val bottomInset = WindowInsets.navigationBars.asPaddingValues().calculateBottomPadding()
    val horizontalSystemBarPadding = navigationBarsHorizontalPaddingValues()

    Box(
        modifier = Modifier
            .fillMaxSize()
            .background(MaterialTheme.colorScheme.background)
            .padding(horizontalSystemBarPadding)
    ) {
        Column(
            modifier = Modifier
                .fillMaxSize()
                .fadingVerticalScroll(rememberScrollState())
                .padding(bottom = 24.dp + bottomInset),
            horizontalAlignment = Alignment.CenterHorizontally
        ) {
            FormatsTopBar(topInset = topInset, onBackClick = onBackClick)

            Column(
                modifier = Modifier
                    .tvColumn()
                    .fillMaxWidth()
                    .padding(horizontal = ScreenHorizontalPadding),
                verticalArrangement = Arrangement.spacedBy(14.dp)
            ) {
                HeroFormatsCard()

                FormatGroupCard(
                    icon = Icons.Rounded.Description,
                    title = stringResource(R.string.formats_ps1_supported_title),
                    body = stringResource(R.string.formats_ps1_supported_body),
                    formats = ImageConversionManager.libraryFormats
                )

                FormatGroupCard(
                    icon = Icons.Rounded.Memory,
                    title = stringResource(R.string.formats_ps1_recommended_title),
                    body = stringResource(R.string.formats_ps1_recommended_body),
                    formats = ImageConversionManager.recommendedFormats
                )

                FormatGroupCard(
                    icon = Icons.Rounded.FolderZip,
                    title = stringResource(R.string.formats_ps1_planned_title),
                    body = stringResource(R.string.formats_ps1_planned_body),
                    formats = listOf("M3U")
                )
            }
        }
    }
}

@Composable
private fun FormatsTopBar(
    topInset: androidx.compose.ui.unit.Dp,
    onBackClick: (() -> Unit)?
) {
    val handleBackClick = onBackClick?.let { rememberDebouncedClick(onClick = it) }

    val modifier = Modifier
        .tvColumn()
        .fillMaxWidth()
        .padding(start = ScreenHorizontalPadding, end = ScreenHorizontalPadding, top = topInset + 12.dp, bottom = 14.dp)
    if (handleBackClick != null) {
        ScreenTopBar(
            title = stringResource(R.string.formats_title),
            onBackClick = handleBackClick,
            modifier = modifier
        )
    } else {
        Text(
            text = stringResource(R.string.formats_title),
            modifier = modifier.padding(horizontal = 10.dp),
            style = MaterialTheme.typography.titleLarge.copy(fontWeight = FontWeight.Bold),
            color = MaterialTheme.colorScheme.onSurface
        )
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun FormatGroupCard(
    icon: ImageVector,
    title: String,
    body: String,
    formats: List<String>
) {
    Surface(
        modifier = Modifier.fillMaxWidth().tvReadable(neonShape(20.dp)),
        shape = neonShape(20.dp),
        color = MaterialTheme.colorScheme.surface,
        tonalElevation = 1.dp,
        shadowElevation = 3.dp,
        border = BorderStroke(1.dp, MaterialTheme.colorScheme.outlineVariant.copy(alpha = 0.7f))
    ) {
        Column(
            modifier = Modifier.padding(16.dp),
            verticalArrangement = Arrangement.spacedBy(14.dp)
        ) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Surface(
                    shape = neonShape(14.dp),
                    color = MaterialTheme.colorScheme.primary.copy(alpha = 0.14f),
                    tonalElevation = 2.dp
                ) {
                    Box(modifier = Modifier.padding(10.dp)) {
                        Icon(
                            imageVector = icon,
                            contentDescription = null,
                            tint = MaterialTheme.colorScheme.primary,
                            modifier = Modifier.size(18.dp)
                        )
                    }
                }
                Column(modifier = Modifier.padding(start = 12.dp)) {
                    Text(
                        text = title,
                        style = MaterialTheme.typography.titleMedium.copy(fontWeight = FontWeight.SemiBold),
                        color = MaterialTheme.colorScheme.onSurface
                    )
                    Text(
                        text = body,
                        style = MaterialTheme.typography.bodyMedium,
                        color = MaterialTheme.colorScheme.onSurfaceVariant
                    )
                }
            }

            FlowRow(
                horizontalArrangement = Arrangement.spacedBy(8.dp),
                verticalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                formats.forEach { format ->
                    Surface(
                        shape = neonShape(16.dp),
                        color = MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.52f),
                        tonalElevation = 1.dp
                    ) {
                        Text(
                            text = format,
                            modifier = Modifier.padding(horizontal = 14.dp, vertical = 9.dp),
                            style = MaterialTheme.typography.labelLarge.copy(fontWeight = FontWeight.SemiBold),
                            color = MaterialTheme.colorScheme.onSurface
                        )
                    }
                }
            }
        }
    }
}

/** The page's intro: plain text on the page, not a tinted block of its own. */
@Composable
private fun HeroFormatsCard() {
    Column(
        modifier = Modifier.fillMaxWidth().padding(horizontal = 4.dp, vertical = 2.dp),
        verticalArrangement = Arrangement.spacedBy(4.dp)
    ) {
        Text(
            text = stringResource(R.string.formats_overview_title),
            style = MaterialTheme.typography.titleLarge.copy(fontWeight = FontWeight.Bold),
            color = MaterialTheme.colorScheme.onBackground
        )
        Text(
            text = stringResource(R.string.formats_overview_body),
            style = MaterialTheme.typography.bodyMedium,
            color = MaterialTheme.colorScheme.onSurfaceVariant
        )
    }
}

/** A TV keeps the content in a column in the middle; phones and tablets give it the whole width. */
@Composable
private fun Modifier.tvColumn(): Modifier =
    if (LocalTvUiEnvironment.current.enabled) widthIn(max = 760.dp) else this
