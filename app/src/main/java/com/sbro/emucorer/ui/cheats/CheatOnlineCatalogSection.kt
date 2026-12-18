package com.sbro.emucorer.ui.cheats

import android.widget.Toast
import androidx.compose.animation.AnimatedContent
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.slideInVertically
import androidx.compose.animation.slideOutVertically
import androidx.compose.animation.togetherWith
import androidx.compose.animation.core.tween
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.rounded.OpenInNew
import androidx.compose.material.icons.rounded.CloudDownload
import androidx.compose.material.icons.rounded.Info
import androidx.compose.material.icons.rounded.Refresh
import com.sbro.emucorer.ui.theme.style.Button
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import com.sbro.emucorer.ui.theme.style.OutlinedButton
import com.sbro.emucorer.ui.theme.style.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalUriHandler
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.sbro.emucorer.R
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.CheatRepository
import com.sbro.emucorer.data.GameItem
import com.sbro.emucorer.data.InstalledCheatPack
import com.sbro.emucorer.data.RemoteCheatPack
import com.sbro.emucorer.data.RemoteContentCatalogRepository
import com.sbro.emucorer.data.SelectedGameIdentity
import com.sbro.emucorer.ui.common.cheatCatalogGameTitleKey
import com.sbro.emucorer.ui.common.rememberRetainedState
import com.sbro.emucorer.ui.theme.neon.neonButtonShape
import com.sbro.emucorer.ui.theme.neon.neonShape
import java.util.Locale
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

internal data class IndexedRemoteCheatCatalog(
    val byCrc: Map<String, List<RemoteCheatPack>>,
    val bySerial: Map<String, List<RemoteCheatPack>>,
    val byTitle: Map<String, List<RemoteCheatPack>>
)

internal data class RemoteCheatSelection(
    val compatible: List<RemoteCheatPack>,
    val otherVersions: List<RemoteCheatPack>
)

internal fun indexRemoteCheatCatalog(entries: List<RemoteCheatPack>): IndexedRemoteCheatCatalog {
    val byCrc = mutableMapOf<String, MutableList<RemoteCheatPack>>()
    val bySerial = mutableMapOf<String, MutableList<RemoteCheatPack>>()
    val byTitle = mutableMapOf<String, MutableList<RemoteCheatPack>>()
    entries.forEach { entry ->
        byCrc.getOrPut(entry.crc.uppercase(Locale.US), ::mutableListOf).add(entry)
        entry.serials.forEach { serial ->
            bySerial.getOrPut(serial.uppercase(Locale.US), ::mutableListOf).add(entry)
        }
        val titleKey = entry.title.cheatCatalogGameTitleKey()
        if (titleKey.isNotEmpty()) byTitle.getOrPut(titleKey, ::mutableListOf).add(entry)
    }
    return IndexedRemoteCheatCatalog(
        byCrc = byCrc,
        bySerial = bySerial,
        byTitle = byTitle
    )
}

internal fun selectRemoteCheatPacks(
    index: IndexedRemoteCheatCatalog,
    serial: String?,
    crc: String?,
    gameTitle: String
): RemoteCheatSelection {
    val normalizedSerial = serial?.takeIf(String::isNotBlank)?.uppercase(Locale.US)
    val normalizedCrc = crc?.takeIf(String::isNotBlank)?.uppercase(Locale.US)
    val titleKey = gameTitle.cheatCatalogGameTitleKey()
    val compatibleById = linkedMapOf<String, RemoteCheatPack>()
    when {
        normalizedCrc != null -> index.byCrc[normalizedCrc].orEmpty()
            .filter { entry ->
                entry.serials.isEmpty() || normalizedSerial == null ||
                    entry.serials.any { it.equals(normalizedSerial, ignoreCase = true) }
            }
            .forEach { compatibleById[it.id] = it }
        normalizedSerial != null -> {
            index.bySerial[normalizedSerial].orEmpty().forEach { compatibleById[it.id] = it }
            index.byTitle[titleKey].orEmpty()
                .filter { it.serials.isEmpty() }
                .forEach { compatibleById[it.id] = it }
        }
        titleKey.isNotEmpty() -> index.byTitle[titleKey].orEmpty()
            .forEach { compatibleById[it.id] = it }
    }
    val compatible = compatibleById.values.sortedWith(
        compareByDescending<RemoteCheatPack> { it.crc.equals(normalizedCrc, ignoreCase = true) }
            .thenBy(RemoteCheatPack::title)
    )
    val compatibleIds = compatibleById.keys
    val otherVersions = if (titleKey.isEmpty()) {
        emptyList()
    } else {
        index.byTitle[titleKey].orEmpty()
            .filterNot { it.id in compatibleIds }
            .sortedWith(compareBy<RemoteCheatPack> { it.title }.thenBy { it.crc })
    }
    return RemoteCheatSelection(compatible = compatible, otherVersions = otherVersions)
}

@Composable
internal fun CheatOnlineCatalogSection(
    selectedGame: GameItem?,
    identity: SelectedGameIdentity?,
    resolvingIdentity: Boolean,
    gamesLoading: Boolean,
    installedPacks: List<InstalledCheatPack>,
    onInstalled: (gameKey: String, serial: String?, crc: String?, gamePath: String?) -> Unit,
    onCatalogLoaded: (List<RemoteCheatPack>) -> Unit,
    onBusyChanged: (Boolean) -> Unit
) {
    val context = LocalContext.current
    val uriHandler = LocalUriHandler.current
    val scope = rememberCoroutineScope()
    val catalogRepository = remember(context) { RemoteContentCatalogRepository(context) }
    val cheatRepository = remember(context) { CheatRepository(context) }
    val preferences = remember(context) { AppPreferences(context) }

    // Retained so scrolling the card out of view and back does not reset the
    // loaded catalog, re-run the loaders or replay the entrance animation.
    var packs by rememberRetainedState("cheat_online_catalog.packs", emptyList<RemoteCheatPack>())
    var loading by rememberRetainedState("cheat_online_catalog.loading", true)
    var cached by rememberRetainedState("cheat_online_catalog.cached", false)
    var loadFailed by rememberRetainedState("cheat_online_catalog.load_failed", false)
    var installingPackId by rememberRetainedState<String?>("cheat_online_catalog.installing", null)
    // Bumped by the Retry button to restart the loader; also lets each automatic
    // attempt force a network fetch instead of silently re-reading the cache.
    var retryToken by rememberRetainedState("cheat_online_catalog.retry_token", 0)

    val installSuccessMessage = stringResource(R.string.cheat_manager_download_success)
    val installFailureMessage = stringResource(R.string.cheat_manager_download_failed)

    LaunchedEffect(retryToken) {
        // The first attempt uses the cache fast path; every automatic retry after
        // a failure (and every manual retry) actually hits the network. This is
        // what makes a catalog that failed once recover without restarting the
        // app, e.g. when the very first request after install hasn't got a
        // usable network yet.
        var attempt = 0
        var retryDelayMs = CHEAT_CATALOG_RETRY_BASE_DELAY_MS
        while (isActive) {
            val forceRefresh = retryToken > 0 || attempt > 0
            // Keep an already loaded catalog on screen while it is refreshed in
            // the background; only an empty section shows the loading spinner.
            if (attempt == 0 && packs.isEmpty()) loading = true
            val catalog = withContext(Dispatchers.IO) {
                runCatching { catalogRepository.loadCheatCatalog(forceRefresh = forceRefresh) }.getOrNull()
            }
            // A failed refresh (offline, bad response) must not wipe a previously
            // loaded catalog: only replace the packs when the new result is usable.
            if (catalog != null && (catalog.entries.isNotEmpty() || packs.isEmpty())) {
                packs = catalog.entries
                cached = catalog.fromCache
                loadFailed = catalog.entries.isEmpty()
            } else if (catalog == null && packs.isEmpty()) {
                loadFailed = true
            }
            loading = false
            if (!loadFailed) {
                if (catalog?.cacheHit == true && !forceRefresh) {
                    val refreshed = withContext(Dispatchers.IO) {
                        runCatching { catalogRepository.loadCheatCatalog(forceRefresh = true) }.getOrNull()
                    }
                    if (refreshed != null && refreshed.entries.isNotEmpty()) {
                        packs = refreshed.entries
                        cached = refreshed.fromCache
                        loadFailed = false
                    }
                }
                break
            }
            attempt += 1
            delay(retryDelayMs)
            retryDelayMs = (retryDelayMs * 2).coerceAtMost(CHEAT_CATALOG_RETRY_MAX_DELAY_MS)
        }
    }

    LaunchedEffect(packs) {
        onCatalogLoaded(packs)
    }

    val serial = identity?.serial
    val crc = identity?.crc
    // The catalog index only depends on the downloaded packs, so it is built
    // off the main thread instead of on every game switch. Retaining it keeps
    // the section rendered while the LazyColumn item is scrolled out of view;
    // it is only cleared when the packs actually change so a stale index can
    // never match the fresh catalog.
    var catalogIndex by rememberRetainedState<IndexedRemoteCheatCatalog?>(
        "cheat_online_catalog.index",
        null
    )
    var indexedPacks by rememberRetainedState<List<RemoteCheatPack>?>(
        "cheat_online_catalog.indexed_packs",
        null
    )
    LaunchedEffect(packs) {
        if (catalogIndex != null && indexedPacks == packs) return@LaunchedEffect
        if (indexedPacks != null && indexedPacks != packs) catalogIndex = null
        val built = withContext(Dispatchers.Default) { indexRemoteCheatCatalog(packs) }
        catalogIndex = built
        indexedPacks = packs
    }
    val selection = remember(catalogIndex, serial, crc, selectedGame?.title) {
        val index = catalogIndex
        if (index == null) {
            RemoteCheatSelection(emptyList(), emptyList())
        } else {
            selectRemoteCheatPacks(
                index = index,
                serial = serial,
                crc = crc,
                gameTitle = selectedGame?.title.orEmpty()
            )
        }
    }
    val phase = when {
        // The library can still be loading when the catalog arrives, so keep
        // showing the spinner instead of briefly flashing "no packs for this
        // game" before the selected game is known.
        gamesLoading || loading || resolvingIdentity || (catalogIndex == null && packs.isNotEmpty()) ->
            CheatOnlinePhase.LOADING
        selectedGame == null -> CheatOnlinePhase.NO_GAME
        loadFailed -> CheatOnlinePhase.ERROR
        selection.compatible.isEmpty() && selection.otherVersions.isEmpty() -> CheatOnlinePhase.EMPTY
        else -> CheatOnlinePhase.CONTENT
    }

    Surface(
        modifier = Modifier.fillMaxWidth(),
        shape = neonShape(24.dp),
        color = MaterialTheme.colorScheme.surface,
        contentColor = MaterialTheme.colorScheme.onSurface,
        border = BorderStroke(1.dp, MaterialTheme.colorScheme.outlineVariant.copy(alpha = 0.7f))
    ) {
        Column(modifier = Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(14.dp)) {
            Text(
                text = stringResource(R.string.cheat_catalog_title),
                style = MaterialTheme.typography.titleLarge,
                fontWeight = FontWeight.Bold
            )
            Text(
                text = stringResource(R.string.cheat_catalog_description),
                style = MaterialTheme.typography.bodyMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant
            )
            AnimatedContent(
                targetState = phase,
                transitionSpec = {
                    (fadeIn(tween(220)) + slideInVertically(tween(220)) { height -> height / 10 }) togetherWith
                        (fadeOut(tween(140)) + slideOutVertically(tween(140)) { height -> -height / 12 })
                },
                label = "onlineCheatContent"
            ) { state ->
                when (state) {
                    CheatOnlinePhase.LOADING -> Row(
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(10.dp)
                    ) {
                        CircularProgressIndicator(modifier = Modifier.size(22.dp), strokeWidth = 2.dp)
                        Text(stringResource(R.string.content_catalog_loading))
                    }
                    CheatOnlinePhase.NO_GAME, CheatOnlinePhase.EMPTY -> CheatCatalogEmptyState()
                    CheatOnlinePhase.ERROR -> Column(
                        verticalArrangement = Arrangement.spacedBy(10.dp)
                    ) {
                        Text(
                            text = stringResource(R.string.content_catalog_failed),
                            color = MaterialTheme.colorScheme.error,
                            style = MaterialTheme.typography.bodyMedium
                        )
                        OutlinedButton(
                            shape = neonButtonShape(),
                            onClick = { retryToken += 1 }
                        ) {
                            Icon(Icons.Rounded.Refresh, contentDescription = null)
                            Spacer(Modifier.width(7.dp))
                            Text(stringResource(R.string.hub_retry))
                        }
                    }
                    CheatOnlinePhase.CONTENT -> Column(verticalArrangement = Arrangement.spacedBy(14.dp)) {
                        if (selection.compatible.isNotEmpty()) {
                            CheatCatalogSectionTitle(
                                text = stringResource(R.string.content_compatible_game_version_section)
                            )
                            selection.compatible.forEach { pack ->
                                CheatCatalogCard(
                                    pack = pack,
                                    compatible = true,
                                    installed = installedPacks.any { it.id == pack.id },
                                    installing = installingPackId == pack.id,
                                    onSource = { val _ = runCatching { uriHandler.openUri(pack.sourceUrl) } },
                                    onInstall = {
                                        if (installingPackId == null) {
                                            val targetSerial = identity?.serial
                                            val targetCrc = pack.crc
                                            val targetGameKey = if (!targetSerial.isNullOrBlank()) {
                                                "${targetSerial}_$targetCrc"
                                            } else {
                                                targetCrc
                                            }
                                            val capturedPath = selectedGame?.path
                                            installingPackId = pack.id
                                            onBusyChanged(true)
                                            scope.launch {
                                                try {
                                                    val success = withContext(Dispatchers.IO) {
                                                        runCatching {
                                                            val text = catalogRepository.downloadCheatText(pack)
                                                            val imported = cheatRepository.importCheatFile(
                                                                gameKey = targetGameKey,
                                                                contents = text,
                                                                enableAllByDefault = false,
                                                                mergeWithExisting = true,
                                                                installedPack = InstalledCheatPack(
                                                                    id = pack.id,
                                                                    title = pack.title,
                                                                    crc = pack.crc,
                                                                    blockCount = pack.blockCount
                                                                )
                                                            )
                                                            if (imported > 0) {
                                                                preferences.setEnableCheats(true)
                                                                true
                                                            } else {
                                                                false
                                                            }
                                                        }.getOrDefault(false)
                                                    }
                                                    if (success) {
                                                        onInstalled(targetGameKey, targetSerial, targetCrc, capturedPath)
                                                    }
                                                    Toast.makeText(
                                                        context,
                                                        if (success) installSuccessMessage else installFailureMessage,
                                                        Toast.LENGTH_LONG
                                                    ).show()
                                                } finally {
                                                    // Leaving the screen cancels this scope; without the
                                                    // finally the retained state would keep the card stuck
                                                    // in the "installing" state until the process dies.
                                                    installingPackId = null
                                                    onBusyChanged(false)
                                                }
                                            }
                                        }
                                    }
                                )
                            }
                        }
                        if (selection.otherVersions.isNotEmpty()) {
                            CheatCatalogSectionTitle(
                                text = stringResource(R.string.content_other_game_versions_section)
                            )
                            selection.otherVersions.forEach { pack ->
                                CheatCatalogCard(
                                    pack = pack,
                                    compatible = false,
                                    installed = false,
                                    installing = false,
                                    onSource = { val _ = runCatching { uriHandler.openUri(pack.sourceUrl) } },
                                    onInstall = {}
                                )
                            }
                        }
                    }
                }
            }
            if (cached) {
                Text(
                    text = stringResource(R.string.content_catalog_cached),
                    style = MaterialTheme.typography.labelMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant
                )
            }
        }
    }
}

@Composable
internal fun CheatCatalogEmptyState() {
    Surface(
        modifier = Modifier.fillMaxWidth(),
        shape = neonShape(18.dp),
        color = MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.38f),
        contentColor = MaterialTheme.colorScheme.onSurface,
        border = BorderStroke(1.dp, MaterialTheme.colorScheme.outlineVariant.copy(alpha = 0.72f))
    ) {
        Row(
            modifier = Modifier.padding(horizontal = 16.dp, vertical = 18.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(12.dp)
        ) {
            Surface(
                shape = neonShape(14.dp),
                color = MaterialTheme.colorScheme.primaryContainer,
                contentColor = MaterialTheme.colorScheme.onPrimaryContainer
            ) {
                Icon(
                    imageVector = Icons.Rounded.Info,
                    contentDescription = null,
                    modifier = Modifier.padding(11.dp).width(22.dp)
                )
            }
            Text(
                text = stringResource(R.string.cheat_catalog_no_packs),
                modifier = Modifier.weight(1f),
                style = MaterialTheme.typography.bodyLarge,
                color = MaterialTheme.colorScheme.onSurfaceVariant
            )
        }
    }
}

@Composable
private fun CheatCatalogCard(
    pack: RemoteCheatPack,
    compatible: Boolean,
    installed: Boolean,
    installing: Boolean,
    onSource: () -> Unit,
    onInstall: () -> Unit
) {
    Surface(
        modifier = Modifier.fillMaxWidth(),
        shape = neonShape(18.dp),
        color = MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.38f),
        contentColor = MaterialTheme.colorScheme.onSurface
    ) {
        Column(modifier = Modifier.padding(14.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                Text(
                    text = pack.title,
                    modifier = Modifier.weight(1f),
                    style = MaterialTheme.typography.titleMedium,
                    fontWeight = FontWeight.SemiBold
                )
                if (compatible && installed) {
                    InstalledStatusLabel()
                }
            }
            Text(
                text = stringResource(R.string.cheat_manager_pack_meta, pack.crc, pack.blockCount),
                style = MaterialTheme.typography.labelMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant
            )
            ContentCompatibilityBadge(compatible = compatible)
            if (!compatible && pack.serials.isNotEmpty()) {
                Text(
                    text = stringResource(R.string.content_supported_serials, pack.serials.joinToString()),
                    style = MaterialTheme.typography.labelMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant
                )
            }
            if (pack.description.isNotBlank()) {
                Text(
                    text = pack.description,
                    style = MaterialTheme.typography.bodyMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    maxLines = 3,
                    overflow = TextOverflow.Ellipsis
                )
            }
            Text(
                text = stringResource(R.string.content_authors, pack.authors.joinToString()),
                style = MaterialTheme.typography.labelMedium,
                color = MaterialTheme.colorScheme.onSurfaceVariant
            )
            if (compatible) {
                Button(
                    shape = neonButtonShape(),
                    onClick = onInstall,
                    enabled = !installing,
                    modifier = Modifier.fillMaxWidth()
                ) {
                    if (installing) {
                        CircularProgressIndicator(modifier = Modifier.size(18.dp), strokeWidth = 2.dp)
                    } else {
                        Icon(
                            imageVector = if (installed) Icons.Rounded.Refresh else Icons.Rounded.CloudDownload,
                            contentDescription = null
                        )
                    }
                    Spacer(Modifier.width(7.dp))
                    Text(
                        text = stringResource(
                            if (installed) R.string.content_reinstall else R.string.content_download_install
                        ),
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis
                    )
                }
            }
            OutlinedButton(
                shape = neonButtonShape(),
                onClick = onSource,
                enabled = !installing,
                modifier = Modifier.fillMaxWidth()
            ) {
                Icon(Icons.AutoMirrored.Rounded.OpenInNew, contentDescription = null)
                Spacer(Modifier.width(7.dp))
                Text(
                    text = stringResource(R.string.content_source),
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis
                )
            }
        }
    }
}

@Composable
private fun CheatCatalogSectionTitle(text: String) {
    Text(
        text = text,
        style = MaterialTheme.typography.titleMedium,
        fontWeight = FontWeight.Bold
    )
}

@Composable
internal fun ContentCompatibilityBadge(compatible: Boolean) {
    val background = if (compatible) {
        Color(0xFF1B6B3A)
    } else {
        MaterialTheme.colorScheme.errorContainer
    }
    val foreground = if (compatible) {
        Color.White
    } else {
        MaterialTheme.colorScheme.onErrorContainer
    }
    Surface(
        shape = neonShape(10.dp),
        color = background,
        contentColor = foreground
    ) {
        Text(
            text = stringResource(
                if (compatible) R.string.content_compatible
                else R.string.content_not_compatible
            ),
            modifier = Modifier.padding(horizontal = 10.dp, vertical = 5.dp),
            style = MaterialTheme.typography.labelMedium,
            fontWeight = FontWeight.SemiBold
        )
    }
}

private enum class CheatOnlinePhase {
    LOADING,
    NO_GAME,
    EMPTY,
    ERROR,
    CONTENT
}

private const val CHEAT_CATALOG_RETRY_BASE_DELAY_MS = 2_000L
private const val CHEAT_CATALOG_RETRY_MAX_DELAY_MS = 30_000L
