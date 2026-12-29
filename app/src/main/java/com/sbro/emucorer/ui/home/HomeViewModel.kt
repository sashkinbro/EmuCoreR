// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.home

import android.app.Activity
import android.app.Application
import android.net.Uri
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.sbro.emucorer.R
import com.sbro.emucorer.core.BiosValidator
import com.sbro.emucorer.core.CoreBinaryFingerprint
import com.sbro.emucorer.core.EmulatorBridge
import com.sbro.emucorer.core.ProProductOffer
import com.sbro.emucorer.core.ProPurchaseManager
import com.sbro.emucorer.core.ProPurchaseTier
import com.sbro.emucorer.core.SetupValidator
import com.sbro.emucorer.core.StorageAccess
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.HomeBackgroundRepository
import com.sbro.emucorer.data.HomeBackgroundPreset
import com.sbro.emucorer.data.HomeBackgroundType
import com.sbro.emucorer.data.CoverArtRepository
import com.sbro.emucorer.data.CoreMaintenanceRepository
import com.sbro.emucorer.data.CoreUpdateResetAction
import com.sbro.emucorer.data.CustomGameCoverRepository
import com.sbro.emucorer.data.GameItem
import com.sbro.emucorer.data.groupLibraryDiscs
import com.sbro.emucorer.data.GameLibraryCacheRepository
import com.sbro.emucorer.data.GameLibraryCacheSnapshot
import com.sbro.emucorer.data.GameRepository
import com.sbro.emucorer.data.RecentGameEntry
import com.sbro.emucorer.data.decideCoreUpdateResetAction
import java.util.Locale
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.atomic.AtomicBoolean
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.collectLatest
import kotlinx.coroutines.flow.combine
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.flow.map
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import androidx.core.net.toUri
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withPermit
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import java.text.Normalizer
import kotlin.time.Duration.Companion.milliseconds
import kotlin.time.Duration.Companion.seconds

private const val STARTUP_PATH_CHECK_ATTEMPTS = 4
private const val STARTUP_PATH_CHECK_DELAY_MS = 200L
private val MISSING_SOURCE_CHECK_DELAY = 2.seconds
private val MISSING_SOURCE_CHECK_MAX_DELAY = 30.seconds

enum class HomeSortOption {
    TITLE_ASC,
    TITLE_DESC,
    RECENT_DESC,
    RECENT_ASC,
    SIZE_DESC,
    SIZE_ASC
}

enum class HomeLibraryViewMode {
    GRID, LIST, SHELF
}

data class HomeUiState(
    val games: List<GameItem> = emptyList(),
    /** The folders open, but have no games at all; [games] can also be empty because of a search. */
    val isLibraryEmpty: Boolean = false,
    val recentGames: List<GameItem> = emptyList(),
    val isLoading: Boolean = true,
    val isRefreshing: Boolean = false,
    val isBootstrapping: Boolean = true,
    val gameFolderSet: Boolean = false,
    val biosValid: Boolean = false,
    val showRecentGames: Boolean = true,
    val showHomeSearch: Boolean = false,
    val homeGridScale: Float = AppPreferences.DEFAULT_HOME_GRID_SCALE,
    val homeBackgroundType: HomeBackgroundType = HomeBackgroundType.NONE,
    val homeBackgroundPreset: HomeBackgroundPreset = HomeBackgroundPreset.OLYMPUS,
    val homeBackgroundRevision: Int = 0,
    val homeBackgroundDim: Int = AppPreferences.DEFAULT_HOME_BACKGROUND_DIM,
    val searchQuery: String = "",
    val sortOption: HomeSortOption = HomeSortOption.TITLE_ASC,
    val libraryViewMode: HomeLibraryViewMode = HomeLibraryViewMode.GRID,
    val groupDiscs: Boolean = true,
    val lastStandardLibraryViewMode: HomeLibraryViewMode = HomeLibraryViewMode.GRID,
    val isCoverArtDisabled: Boolean = true,
    val showWelcomeDialog: Boolean = false,
    val isProUnlocked: Boolean = false,
    val proPrice: String? = null,
    val proProducts: List<ProProductOffer> = emptyList(),
    val ownedProProductIds: Set<String> = emptySet(),
    val isProPurchaseStatusVerified: Boolean = false,
    val isProProductLoading: Boolean = false,
    val isProPurchaseInProgress: Boolean = false
)

private data class DeferredLibraryScan(
    val rootPaths: List<String>,
    val isInitialLoad: Boolean,
    val showRefreshIndicator: Boolean
)

class HomeViewModel(application: Application) : AndroidViewModel(application) {

    companion object {
        private const val AUTO_REFRESH_INTERVAL_MS = 15 * 60 * 1000L
    }

    private val repository = GameRepository()
    private val libraryCacheRepository = GameLibraryCacheRepository(application)
    private val customGameCoverRepository = CustomGameCoverRepository(application)
    private val preferences = AppPreferences(application)
    private val homeBackgroundRepository = HomeBackgroundRepository(application)
    private val proPurchaseManager = ProPurchaseManager.getInstance(application)
    @Volatile private var allGames: List<GameItem> = emptyList()
    private var recentEntries: List<RecentGameEntry> = emptyList()
    private var coverSyncJob: Job? = null
    private var searchJob: Job? = null
    private var biosInitialized = false
    private var libraryInitialized = false
    private var currentLibraryRoot: String? = null
    private var currentLibraryPaths: List<String> = emptyList()
    private var preferEnglishGameTitles = false
    private var titlesPreferenceInitialized = false
    private var coverArtStyleInitialized = false
    private var coverBaseUrlInitialized = false
    private var coverCacheRevisionInitialized = false
    private var customCoversRevisionInitialized = false
    private var currentCoverArtStyle = AppPreferences.COVER_ART_STYLE_DEFAULT
    private var currentCoverDownloadBaseUrl: String? = null
    private val scanMutex = Mutex()
    private var deferredLibraryScan: DeferredLibraryScan? = null
    private var deferredWorkJob: Job? = null
    private var deferredCoverSync = false

    private enum class Source { GAMES, BIOS }

    // What is set up but cannot be read now, such as a card that is still being mounted.
    private val missingSources = MutableStateFlow(emptySet<Source>())
    private val sourceChecks = MutableStateFlow(0)

    private val _uiState = MutableStateFlow(HomeUiState())
    val uiState: StateFlow<HomeUiState> = _uiState.asStateFlow()

    private val publishLock = Any()

    // Sorting asks for the same names again and again, and a search does on every letter.
    private val searchTokens = ConcurrentHashMap<String, String>()
    private val sortTokens = ConcurrentHashMap<String, String>()

    init {
        viewModelScope.launch {
            preferences.homeGridScale.collect { scale ->
                _uiState.update { it.copy(homeGridScale = scale) }
            }
        }
        viewModelScope.launch {
            preferences.homeBackgroundType.collect { type ->
                val availableType = if (
                    type == HomeBackgroundType.BUILT_IN ||
                    homeBackgroundRepository.existingFile(type) != null
                ) {
                    type
                } else {
                    HomeBackgroundType.NONE
                }
                _uiState.update { it.copy(homeBackgroundType = availableType) }
            }
        }
        viewModelScope.launch {
            preferences.homeBackgroundPreset.collect { preset ->
                _uiState.update { it.copy(homeBackgroundPreset = preset) }
            }
        }
        viewModelScope.launch {
            preferences.homeBackgroundRevision.collect { revision ->
                _uiState.update { it.copy(homeBackgroundRevision = revision) }
            }
        }
        viewModelScope.launch {
            preferences.homeBackgroundDim.collect { dim ->
                _uiState.update { it.copy(homeBackgroundDim = dim) }
            }
        }
        viewModelScope.launch {
            preferences.welcomeDialogShown.distinctUntilChanged().collect { shown ->
                _uiState.update { it.copy(showWelcomeDialog = !shown) }
            }
        }
        viewModelScope.launch {
            val context = getApplication<Application>()
            val currentFingerprint = withContext(Dispatchers.IO) {
                CoreBinaryFingerprint.current(context)
            }
            val storedFingerprint = preferences.lastCoreBinaryFingerprint.first()
            val hadExistingInstall = preferences.welcomeDialogShown.first()
            when (decideCoreUpdateResetAction(storedFingerprint, currentFingerprint, hadExistingInstall)) {
                CoreUpdateResetAction.STORE_SILENTLY ->
                    preferences.setLastCoreBinaryFingerprint(currentFingerprint)
                CoreUpdateResetAction.RESET_AUTOMATICALLY -> {
                    withContext(Dispatchers.IO) {
                        CoreMaintenanceRepository(context).resetGeneratedCoreState()
                        preferences.setLastCoreBinaryFingerprint(currentFingerprint)
                    }
                    android.widget.Toast.makeText(
                        context,
                        R.string.core_update_reset_done,
                        android.widget.Toast.LENGTH_SHORT
                    ).show()
                }
                CoreUpdateResetAction.NONE -> Unit
            }
        }
        viewModelScope.launch {
            proPurchaseManager.state.collect { proState ->
                _uiState.update { it.copy(
                    isProUnlocked = proState.isProUnlocked,
                    proPrice = proState.productPrice,
                    proProducts = proState.products,
                    ownedProProductIds = proState.ownedProductIds,
                    isProPurchaseStatusVerified = proState.isPurchaseStatusVerified,
                    isProProductLoading = proState.isProductLoading,
                    isProPurchaseInProgress = proState.isPurchaseInProgress
                ) }
            }
        }
        viewModelScope.launch {
            var checked: Pair<List<String>, List<String>>? = null
            preferences.gamePaths.distinctUntilChanged().combine(sourceChecks) { paths, _ -> paths }.collect { paths ->
                val context = getApplication<Application>()
                val effectivePaths = filterAccessibleGamePaths(context, paths)
                markSource(Source.GAMES, missing = effectivePaths.size < paths.size)
                // Another look at the same folders that found nothing new.
                if (checked == paths to effectivePaths) return@collect
                checked = paths to effectivePaths
                val libraryKey = libraryKey(effectivePaths)
                if (currentLibraryRoot != libraryKey) {
                    allGames = emptyList()
                }
                currentLibraryPaths = effectivePaths
                currentLibraryRoot = libraryKey
                if (effectivePaths.isNotEmpty()) {
                    val cacheSnapshot = withContext(Dispatchers.IO) { resolveCacheSnapshot(libraryKey) }
                    val hasCachedGames = cacheSnapshot.games.isNotEmpty()
                    if (hasCachedGames) {
                        allGames = cacheSnapshot.games
                        currentLibraryRoot = libraryKey
                        libraryInitialized = true
                        _uiState.update { it.copy(
                            gameFolderSet = true,
                            isLoading = false,
                            isRefreshing = false
                        ) }
                        publishVisibleGames()
                        updateBootstrapState()
                    } else {
                        libraryInitialized = false
                        updateBootstrapState()
                        _uiState.update { it.copy(
                            gameFolderSet = true,
                            isLoading = true,
                            isRefreshing = false
                        ) }
                    }
                    requestLibraryScan(effectivePaths, isInitialLoad = true)
                } else {
                    allGames = emptyList()
                    currentLibraryRoot = null
                    currentLibraryPaths = emptyList()
                    libraryInitialized = true
                    _uiState.update { it.copy(
                        gameFolderSet = false,
                        isLoading = false,
                        isRefreshing = false
                    ) }
                    publishVisibleGames()
                    updateBootstrapState()
                }
            }
        }
        viewModelScope.launch {
            preferences.biosPath.distinctUntilChanged().combine(sourceChecks) { path, _ -> path }.collect { path ->
                val biosValid = hasUsableBiosWithRetry(getApplication(), path)
                markSource(Source.BIOS, missing = !biosValid && !path.isNullOrBlank())
                _uiState.update { it.copy(biosValid = biosValid) }
                biosInitialized = true
                updateBootstrapState()
            }
        }
        viewModelScope.launch {
            preferences.preferEnglishGameTitles.distinctUntilChanged().collect { enabled ->
                val shouldRefreshLibrary = titlesPreferenceInitialized && preferEnglishGameTitles != enabled
                preferEnglishGameTitles = enabled
                titlesPreferenceInitialized = true
                if (!shouldRefreshLibrary) return@collect
                if (currentLibraryPaths.isEmpty()) return@collect
                allGames = emptyList()
                requestLibraryScan(currentLibraryPaths)
            }
        }
        viewModelScope.launch {
            preferences.recentGames.distinctUntilChanged().collect { entries ->
                recentEntries = entries
                publishVisibleGames()
            }
        }
        viewModelScope.launch {
            preferences.showRecentGames.distinctUntilChanged().collect { enabled ->
                _uiState.update { it.copy(showRecentGames = enabled) }
                publishVisibleGames()
            }
        }
        viewModelScope.launch {
            preferences.showHomeSearch.distinctUntilChanged().collect { enabled ->
                _uiState.update { it.copy(showHomeSearch = enabled) }
            }
        }
        viewModelScope.launch {
            preferences.homeLibraryViewMode.distinctUntilChanged().collect { mode ->
                val resolvedMode = when (mode) {
                    1 -> HomeLibraryViewMode.LIST
                    2 -> HomeLibraryViewMode.SHELF
                    else -> HomeLibraryViewMode.GRID
                }
                val lastStandardMode = when (resolvedMode) {
                    HomeLibraryViewMode.SHELF -> _uiState.value.lastStandardLibraryViewMode
                    else -> resolvedMode
                }
                _uiState.update { it.copy(
                    libraryViewMode = resolvedMode,
                    lastStandardLibraryViewMode = lastStandardMode
                ) }
            }
        }
        viewModelScope.launch {
            preferences.homeGroupDiscs.distinctUntilChanged().collect { enabled ->
                _uiState.update { it.copy(groupDiscs = enabled) }
                publishVisibleGames()
            }
        }
        viewModelScope.launch {
            preferences.coverArtStyle.distinctUntilChanged().collect { style ->
                _uiState.update { it.copy(
                    isCoverArtDisabled = style == AppPreferences.COVER_ART_STYLE_DISABLED
                ) }
                val shouldRefreshLibrary = coverArtStyleInitialized && currentCoverArtStyle != style
                currentCoverArtStyle = style
                coverArtStyleInitialized = true
                if (shouldRefreshLibrary) {
                    withContext(Dispatchers.IO) { handleCoverSourceChanged() }
                }
            }
        }
        viewModelScope.launch {
            preferences.coverDownloadBaseUrl.distinctUntilChanged().collect { baseUrl ->
                val shouldRefreshLibrary = coverBaseUrlInitialized && currentCoverDownloadBaseUrl != baseUrl
                currentCoverDownloadBaseUrl = baseUrl
                coverBaseUrlInitialized = true
                if (shouldRefreshLibrary) {
                    withContext(Dispatchers.IO) { handleCoverSourceChanged() }
                }
            }
        }
        viewModelScope.launch {
            preferences.coverCacheRevision.collect {
                if (coverCacheRevisionInitialized) {
                    withContext(Dispatchers.IO) { handleCoverCacheCleared() }
                } else {
                    coverCacheRevisionInitialized = true
                }
            }
        }
        viewModelScope.launch {
            preferences.customCoversRevision.collect {
                if (customCoversRevisionInitialized) handleCustomCoversReset()
                else customCoversRevisionInitialized = true
            }
        }
    }

    fun onFolderSelected(uri: Uri) {
        val context = getApplication<Application>()
        viewModelScope.launch(Dispatchers.IO) {
            StorageAccess.takePersistableReadPermission(context, uri)
            val rawPath = uri.toString()
            preferences.addGamePath(rawPath)
        }
    }

    fun onBiosFolderSelected(uri: Uri) {
        val context = getApplication<Application>()
        viewModelScope.launch(Dispatchers.IO) {
            val previousPath = preferences.biosPath.first()
            StorageAccess.takePersistableReadPermission(context, uri)
            preferences.setBiosPath(uri.toString())
            if (previousPath != uri.toString()) {
                StorageAccess.releasePersistedPermission(context, previousPath)
            }
        }
    }

    private fun markSource(source: Source, missing: Boolean) =
        missingSources.update { if (missing) it + source else it - source }

    /** Looks again, less and less often, for folders that could not be read. Runs while the library is on screen. */
    suspend fun watchMissingSources() = missingSources.map { it.isNotEmpty() }.distinctUntilChanged().collectLatest { missing ->
        var wait = MISSING_SOURCE_CHECK_DELAY
        while (missing) {
            delay(wait)
            sourceChecks.update { it + 1 }
            wait = (wait * 2).coerceAtMost(MISSING_SOURCE_CHECK_MAX_DELAY)
        }
    }

    /** Coming back to a library without games: some may have been copied into its folders meanwhile. */
    fun rescanEmptyLibrary() {
        val state = _uiState.value
        if (!libraryInitialized || allGames.isNotEmpty() || state.isLoading || state.isRefreshing) return
        if (scanMutex.isLocked) return
        requestLibraryScan(currentLibraryPaths)
    }

    fun refreshGames() {
        viewModelScope.launch {
            if (_uiState.value.isLoading || _uiState.value.isRefreshing) return@launch
            val paths = preferences.gamePaths.first()
            if (paths.isEmpty()) return@launch
            requestLibraryScan(paths, showRefreshIndicator = true)
        }
    }

    suspend fun setCustomCover(game: GameItem, sourceUri: Uri): Boolean = withContext(Dispatchers.IO) {
        scanMutex.withLock {
            val customCoverPath = customGameCoverRepository.saveCustomCover(game.path, sourceUri)
                ?: return@withLock false
            synchronized(this@HomeViewModel) {
                // Reset may have removed the file after its save completed.
                if (customGameCoverRepository.findCustomCoverPath(game.path) != customCoverPath)
                    return@withLock false
                allGames = allGames.map { current ->
                    if (current.path == game.path) current.copy(coverArtPath = customCoverPath) else current
                }
            }
            publishVisibleGames()
            currentLibraryRoot?.let { libraryCacheRepository.save(it, allGames, preferEnglishGameTitles) }
            true
        }
    }

    suspend fun resetCustomCover(game: GameItem): Boolean = withContext(Dispatchers.IO) {
        val result = customGameCoverRepository.removeCustomCover(game.path)
        preferences.notifyCustomCoversReset()
        result
    }

    private suspend fun handleCustomCoversReset() = withContext(Dispatchers.IO) {
        scanMutex.withLock {
            coverSyncJob?.cancel()
            val context = getApplication<Application>()
            val replacements = allGames.filter { customGameCoverRepository.isCustomCoverPath(it.coverArtPath) }
                .associate { game ->
                    game.path to (game.coverArtPath to repository.findCoverForGame(game.path, context, game.serial, game.title))
                }
            synchronized(this@HomeViewModel) {
                allGames = allGames.map { game ->
                    val replacement = replacements[game.path]
                    if (replacement != null && game.coverArtPath == replacement.first &&
                        customGameCoverRepository.findCustomCoverPath(game.path) == null) {
                        game.copy(coverArtPath = replacement.second)
                    } else game
                }
            }
            publishVisibleGames()
            currentLibraryRoot?.let { libraryCacheRepository.save(it, allGames, preferEnglishGameTitles) }
            syncMissingCovers()
        }
    }

    fun updateSearchQuery(query: String) {
        _uiState.update { it.copy(searchQuery = query) }
        searchJob?.cancel()
        searchJob = viewModelScope.launch {
            delay(180.milliseconds)
            publishVisibleGames()
        }
    }

    fun updateSortOption(option: HomeSortOption) {
        _uiState.update { it.copy(sortOption = option) }
        publishVisibleGames()
    }

    fun clearRecentGames() {
        viewModelScope.launch { preferences.clearRecentGames() }
    }

    fun toggleDiscGrouping() {
        viewModelScope.launch { preferences.setHomeGroupDiscs(!_uiState.value.groupDiscs) }
    }

    fun toggleLibraryViewMode() {
        viewModelScope.launch {
            val state = _uiState.value
            val targetMode = when (state.libraryViewMode) {
                HomeLibraryViewMode.GRID -> HomeLibraryViewMode.LIST
                HomeLibraryViewMode.LIST -> HomeLibraryViewMode.GRID
                HomeLibraryViewMode.SHELF -> state.lastStandardLibraryViewMode
            }
            preferences.setHomeLibraryViewMode(targetMode.toPreferenceValue())
        }
    }

    fun toggleShelfMode() {
        viewModelScope.launch {
            val state = _uiState.value
            val targetMode = if (state.libraryViewMode == HomeLibraryViewMode.SHELF) {
                state.lastStandardLibraryViewMode
            } else {
                HomeLibraryViewMode.SHELF
            }
            preferences.setHomeLibraryViewMode(targetMode.toPreferenceValue())
        }
    }

    private fun scanGames(
        paths: List<String>,
        isInitialLoad: Boolean = false,
        showRefreshIndicator: Boolean = false
    ) {
        val rootPath = libraryKey(paths)
        viewModelScope.launch(Dispatchers.IO) {
            scanMutex.withLock {
                try {
                    if (shouldDeferLibraryWork(paths, isInitialLoad, showRefreshIndicator)) return@withLock
                    val cacheSnapshot = resolveCacheSnapshot(rootPath)
                    val cachedGames = cacheSnapshot.games
                    val showFullScreenLoader = false
                    _uiState.update { it.copy(
                        isLoading = showFullScreenLoader,
                        isRefreshing = showRefreshIndicator && !showFullScreenLoader
                    ) }
                    publishCachedGamesIfAvailable(rootPath, cachedGames)
                    if (shouldSkipAutoRescan(isInitialLoad, cacheSnapshot)) {
                        libraryInitialized = true
                        _uiState.update { it.copy(
                            isLoading = false,
                            isRefreshing = false
                        ) }
                        updateBootstrapState()
                        syncMissingCovers()
                        return@withLock
                    }
                    val context = getApplication<Application>()
                    val cachedByPath = cachedGames.associateBy { it.path }
                    val scannedGames = paths.flatMap { path ->
                        if (path.startsWith("content://")) {
                            repository.scanDirectoryFromUri(
                                path.toUri(), context, cachedByPath,
                                shouldAbort = { EmulatorBridge.isVmActive() },
                                preferEnglishTitles = preferEnglishGameTitles
                            )
                        } else {
                            repository.scanDirectory(
                                path, context, cachedByPath,
                                shouldAbort = { EmulatorBridge.isVmActive() },
                                preferEnglishTitles = preferEnglishGameTitles
                            )
                        }
                    }.distinctBy { GameRepository.libraryIdentity(it.path) }
                        .sortedBy { it.title.lowercase() }
                    if (EmulatorBridge.isVmActive()) {
                        queueDeferredLibraryWork(
                            rootPaths = paths,
                            isInitialLoad = false,
                            showRefreshIndicator = showRefreshIndicator
                        )
                        _uiState.update { it.copy(
                            isLoading = false,
                            isRefreshing = false
                        ) }
                        return@withLock
                    }
                    allGames = scannedGames
                    currentLibraryRoot = rootPath
                    currentLibraryPaths = paths
                    libraryInitialized = true
                    _uiState.update { it.copy(
                        isLoading = false,
                        isRefreshing = false
                    ) }
                    publishVisibleGames()
                    updateBootstrapState()
                    libraryCacheRepository.save(rootPath, allGames, preferEnglishGameTitles)
                    syncMissingCovers()
                } catch (_: Exception) {
                    completeLibraryScanWithFallback(rootPath)
                }
            }
        }
    }

    private fun completeLibraryScanWithFallback(rootPath: String) {
        currentLibraryRoot = rootPath
        libraryInitialized = true
        _uiState.update { it.copy(
            isLoading = false,
            isRefreshing = false
        ) }
        publishVisibleGames()
        updateBootstrapState()
    }

    private fun requestLibraryScan(
        rootPaths: List<String>,
        isInitialLoad: Boolean = false,
        showRefreshIndicator: Boolean = false
    ) {
        val normalized = rootPaths.map(String::trim).filter(String::isNotBlank).distinct()
        if (normalized.isEmpty()) return
        if (shouldDeferLibraryWork(normalized, isInitialLoad, showRefreshIndicator)) return
        scanGames(normalized, isInitialLoad, showRefreshIndicator)
    }

    private fun shouldDeferLibraryWork(
        rootPaths: List<String>,
        isInitialLoad: Boolean,
        showRefreshIndicator: Boolean
    ): Boolean {
        if (!EmulatorBridge.isVmActive()) return false
        val rootPath = libraryKey(rootPaths)
        val cacheSnapshot = resolveCacheSnapshot(rootPath)
        publishCachedGamesIfAvailable(rootPath, cacheSnapshot.games)
        queueDeferredLibraryWork(rootPaths, isInitialLoad, showRefreshIndicator)
        _uiState.update { it.copy(
            isLoading = false,
            isRefreshing = false
        ) }
        updateBootstrapState()
        return true
    }

    private fun queueDeferredLibraryWork(
        rootPaths: List<String>,
        isInitialLoad: Boolean,
        showRefreshIndicator: Boolean
    ) {
        val existing = deferredLibraryScan
        deferredLibraryScan = DeferredLibraryScan(
            rootPaths = rootPaths,
            isInitialLoad = isInitialLoad || existing?.isInitialLoad == true,
            showRefreshIndicator = showRefreshIndicator || existing?.showRefreshIndicator == true
        )
        startDeferredWorkMonitor()
    }

    private fun startDeferredWorkMonitor() {
        if (deferredWorkJob?.isActive == true) return
        deferredWorkJob = viewModelScope.launch {
            try {
                while (true) {
                    if (EmulatorBridge.isVmActive()) {
                        delay(1500.milliseconds)
                        continue
                    }

                    val pendingScan = deferredLibraryScan
                    if (pendingScan != null) {
                        deferredLibraryScan = null
                        requestLibraryScan(
                            rootPaths = pendingScan.rootPaths,
                            isInitialLoad = pendingScan.isInitialLoad,
                            showRefreshIndicator = pendingScan.showRefreshIndicator
                        )
                        return@launch
                    }

                    if (deferredCoverSync) {
                        deferredCoverSync = false
                        syncMissingCovers()
                        return@launch
                    }

                    return@launch
                }
            } finally {
                deferredWorkJob = null
                if (!EmulatorBridge.isVmActive() && (deferredLibraryScan != null || deferredCoverSync)) {
                    startDeferredWorkMonitor()
                }
            }
        }
    }

    private fun resolveCacheSnapshot(rootPath: String): GameLibraryCacheSnapshot {
        val inMemoryGames = allGames.takeIf { currentLibraryRoot == rootPath && it.isNotEmpty() }
        return if (inMemoryGames != null) {
            GameLibraryCacheSnapshot(inMemoryGames, System.currentTimeMillis())
        } else {
            libraryCacheRepository.loadSnapshot(rootPath, preferEnglishGameTitles)
        }
    }

    private fun libraryKey(paths: List<String>): String =
        GameLibraryCacheRepository.libraryKey(paths)

    private fun shouldSkipAutoRescan(isInitialLoad: Boolean, cacheSnapshot: GameLibraryCacheSnapshot): Boolean {
        if (!isInitialLoad) return false
        if (cacheSnapshot.games.isEmpty()) return false
        val coverRepository = CoverArtRepository(getApplication())
        if (currentCoverArtStyle != AppPreferences.COVER_ART_STYLE_DISABLED &&
            cacheSnapshot.games.any {
                it.serial.isNullOrBlank() || it.coverArtPath.isNullOrBlank() ||
                    coverRepository.isMissingManagedCover(it.coverArtPath) ||
                    customGameCoverRepository.isMissingCustomCover(it.coverArtPath)
            }
        ) {
            return false
        }
        val cacheAge = System.currentTimeMillis() - cacheSnapshot.savedAt
        return cacheAge in 0 until AUTO_REFRESH_INTERVAL_MS
    }

    private fun publishCachedGamesIfAvailable(rootPath: String, cachedGames: List<GameItem>) {
        if (cachedGames.isEmpty()) return
        if (currentLibraryRoot == rootPath && allGames.isNotEmpty()) return
        allGames = cachedGames
        currentLibraryRoot = rootPath
        libraryInitialized = true
        publishVisibleGames()
        updateBootstrapState()
    }

    /**
     * Covers and scans publish from other threads than the search does. One after the other, each with the
     * search of its own moment, so the last one always shows what is asked for now.
     */
    private fun publishVisibleGames() = synchronized(publishLock) {
        val state = _uiState.value
        val query = normalizeSearchToken(state.searchQuery)
        val valid = allGames.filter { game ->
            !BiosValidator.isLikelyBiosLibraryEntry(
                fileName = game.fileName,
                title = game.title,
                serial = game.serial,
                fileSize = game.fileSize
            )
        }
        val grouped = groupLibraryDiscs(valid, state.groupDiscs)
        fun matches(game: GameItem): Boolean = (
            query.isBlank() ||
                searchToken(game.title).contains(query) ||
                searchToken(game.fileName).contains(query) ||
                searchToken(game.serial).contains(query)
            )
        val filtered = grouped.filter { game ->
            matches(game) || game.discs.any { matches(it.game) }
        }
        val sorted = when (state.sortOption) {
            HomeSortOption.TITLE_ASC -> filtered.sortedWith(
                compareBy<GameItem> { sortToken(it.title) }
                    .thenBy { sortToken(it.fileName) }
            )
            HomeSortOption.TITLE_DESC -> filtered.sortedWith(
                compareByDescending<GameItem> { sortToken(it.title) }
                    .thenByDescending { sortToken(it.fileName) }
            )
            HomeSortOption.RECENT_DESC -> filtered.sortedWith(
                compareByDescending<GameItem> { it.lastModified }
                    .thenBy { sortToken(it.title) }
            )
            HomeSortOption.RECENT_ASC -> filtered.sortedWith(
                compareBy<GameItem> { it.lastModified }
                    .thenBy { sortToken(it.title) }
            )
            HomeSortOption.SIZE_DESC -> filtered.sortedWith(
                compareByDescending<GameItem> { it.fileSize }
                    .thenBy { sortToken(it.title) }
            )
            HomeSortOption.SIZE_ASC -> filtered.sortedWith(
                compareBy<GameItem> { it.fileSize }
                    .thenBy { sortToken(it.title) }
            )
        }
        val gamesByPath = grouped.flatMap { game ->
            if (game.discs.isEmpty()) listOf(game.path to game)
            else game.discs.map { disc -> disc.game.path to game.copy(path = disc.game.path) }
        }.toMap()
        val recentGames = recentEntries.mapNotNull { entry ->
            gamesByPath[entry.path]
        }.filter { game -> matches(game) || game.discs.any { matches(it.game) } }
            .distinctBy { it.discs.firstOrNull()?.game?.path ?: it.path }
            .takeIf { state.showRecentGames }.orEmpty()
        _uiState.update {
            it.copy(games = sorted, isLibraryEmpty = valid.isEmpty(), recentGames = recentGames)
        }
    }

    fun dismissWelcomeDialog() {
        viewModelScope.launch { preferences.setWelcomeDialogShown(true) }
    }

    fun purchasePro(
        activity: Activity,
        tier: ProPurchaseTier = ProPurchaseTier.BASE,
        source: String = "other"
    ) {
        proPurchaseManager.purchase(activity, tier, source)
    }

    /**
     * Configured paths can be temporarily unreachable while FUSE/removable
     * storage finishes mounting at boot. Retry before treating a folder as
     * missing so Home does not ask for a folder that is already configured.
     */
    private suspend fun filterAccessibleGamePaths(
        context: Application,
        paths: List<String>
    ): List<String> {
        if (paths.isEmpty()) return paths
        return buildList {
            for (path in paths) {
                if (isGameFolderAccessibleWithRetry(context, path)) add(path)
            }
        }
    }

    private suspend fun isGameFolderAccessibleWithRetry(
        context: Application,
        path: String
    ): Boolean {
        repeat(STARTUP_PATH_CHECK_ATTEMPTS) { attempt ->
            val accessible = withContext(Dispatchers.IO) {
                SetupValidator.isGameFolderAccessible(context, path)
            }
            if (accessible) return true
            if (attempt < STARTUP_PATH_CHECK_ATTEMPTS - 1) {
                delay(STARTUP_PATH_CHECK_DELAY_MS shl attempt)
            }
        }
        return false
    }

    private suspend fun hasUsableBiosWithRetry(
        context: Application,
        path: String?
    ): Boolean {
        if (path.isNullOrBlank()) return false
        repeat(STARTUP_PATH_CHECK_ATTEMPTS) { attempt ->
            val usable = withContext(Dispatchers.IO) {
                BiosValidator.hasUsableBiosFiles(context, path)
            }
            if (usable) return true
            if (attempt < STARTUP_PATH_CHECK_ATTEMPTS - 1) {
                delay(STARTUP_PATH_CHECK_DELAY_MS shl attempt)
            }
        }
        return false
    }

    private fun updateBootstrapState() {
        _uiState.update { it.copy(
            isBootstrapping = !(biosInitialized && libraryInitialized)
        ) }
    }

    private fun syncMissingCovers() {
        if (EmulatorBridge.isVmActive()) {
            deferredCoverSync = true
            startDeferredWorkMonitor()
            return
        }
        coverSyncJob?.cancel()
        val context = getApplication<Application>()
        coverSyncJob = viewModelScope.launch(Dispatchers.IO) {
            val coverRepository = CoverArtRepository(context)
            var removedStalePaths = false
            synchronized(this@HomeViewModel) {
                val checked = allGames.map { game ->
                    val hasSerial = !game.serial.isNullOrBlank()
                    val resolvedCoverPath = game.serial
                        ?.takeIf { it.isNotBlank() }
                        ?.let(coverRepository::findCachedCoverPath)
                    when {
                        coverRepository.isMissingManagedCover(game.coverArtPath) ||
                            customGameCoverRepository.isMissingCustomCover(game.coverArtPath) -> {
                            removedStalePaths = true
                            game.copy(coverArtPath = null)
                        }
                        hasSerial && resolvedCoverPath != game.coverArtPath &&
                            coverRepository.isManagedCoverCachePath(game.coverArtPath) -> {
                            removedStalePaths = true
                            game.copy(coverArtPath = resolvedCoverPath)
                        }
                        else -> game
                    }
                }
                // A library being made ready to show is dropped if the list is another one by then.
                if (removedStalePaths) allGames = checked
            }
            if (removedStalePaths) publishVisibleGames()
            val gamesToProcess = allGames.filter { it.coverArtPath == null || it.coverArtPath.startsWith("http") }
            if (gamesToProcess.isEmpty()) {
                if (removedStalePaths) {
                    currentLibraryRoot?.let { rootPath ->
                        libraryCacheRepository.save(rootPath, allGames, preferEnglishGameTitles)
                    }
                }
                return@launch
            }
            val semaphore = kotlinx.coroutines.sync.Semaphore(3)

            val shouldReschedule = AtomicBoolean(false)
            coroutineScope {
                gamesToProcess.forEach { game ->
                    launch {
                        semaphore.withPermit {
                            if (EmulatorBridge.isVmActive()) {
                                shouldReschedule.set(true)
                                return@withPermit
                            }
                            val downloadedCover = repository.downloadCoverForGame(game, context)
                            if (downloadedCover != null && downloadedCover != game.coverArtPath) {
                                synchronized(this@HomeViewModel) {
                                    allGames = allGames.map {
                                        if (it.path == game.path && !customGameCoverRepository.isCustomCoverPath(it.coverArtPath))
                                            it.copy(coverArtPath = downloadedCover) else it
                                    }
                                }
                                publishVisibleGames()
                            }
                        }
                    }
                }
            }
            if (shouldReschedule.get()) {
                deferredCoverSync = true
                startDeferredWorkMonitor()
            }
            currentLibraryRoot?.let { rootPath ->
                libraryCacheRepository.save(rootPath, allGames, preferEnglishGameTitles)
            }
        }
    }

    private fun handleCoverSourceChanged() {
        val rootPath = currentLibraryRoot ?: return
        val context = getApplication<Application>()
        val coverRepository = CoverArtRepository(context)
        val customCoverRepository = CustomGameCoverRepository(context)

        synchronized(this) {
            allGames = allGames.map { game ->
                val currentPath = game.coverArtPath
                if (customCoverRepository.isCustomCoverPath(currentPath)) {
                    return@map game
                }
                if (coverRepository.isManagedCoverCachePath(currentPath)) {
                    game.copy(coverArtPath = coverRepository.findCachedCoverPath(game.serial))
                } else {
                    game
                }
            }
        }
        publishVisibleGames()
        libraryCacheRepository.save(rootPath, allGames, preferEnglishGameTitles)

        requestLibraryScan(currentLibraryPaths)
    }

    private fun handleCoverCacheCleared() {
        if (EmulatorBridge.isVmActive()) {
            deferredCoverSync = true
            startDeferredWorkMonitor()
            return
        }
        val rootPath = currentLibraryRoot ?: return
        val coverRepository = CoverArtRepository(getApplication())
        synchronized(this) {
            allGames = allGames.map { game ->
                if (coverRepository.isManagedCoverCachePath(game.coverArtPath)) {
                    game.copy(coverArtPath = null)
                } else {
                    game
                }
            }
        }
        publishVisibleGames()
        libraryCacheRepository.save(rootPath, allGames, preferEnglishGameTitles)
        syncMissingCovers()
    }

    private fun searchToken(value: String?): String =
        if (value.isNullOrBlank()) "" else searchTokens.getOrPut(value) { normalizeSearchToken(value) }

    private fun sortToken(value: String?): String =
        if (value.isNullOrBlank()) "" else sortTokens.getOrPut(value) { normalizeSortToken(value) }

    private fun normalizeSearchToken(value: String?): String {
        if (value.isNullOrBlank()) return ""
        val normalized = Normalizer.normalize(value, Normalizer.Form.NFD)
        return normalized
            .replace(COMBINING_MARKS, "")
            .lowercase(Locale.ROOT)
            .replace(NON_WORD, " ")
            .trim()
    }

    private fun normalizeSortToken(value: String?): String {
        if (value.isNullOrBlank()) return ""
        val normalized = Normalizer.normalize(value, Normalizer.Form.NFD)
        return normalized
            .replace(COMBINING_MARKS, "")
            .lowercase(Locale.ROOT)
            .trim()
    }
}

// Compiled once: search normalizes three fields of every game on each keystroke.
private val COMBINING_MARKS = Regex("\\p{InCombiningDiacriticalMarks}+")
private val NON_WORD = Regex("[^\\p{L}\\p{N}]+")

private fun HomeLibraryViewMode.toPreferenceValue(): Int = when (this) {
    HomeLibraryViewMode.GRID -> 0
    HomeLibraryViewMode.LIST -> 1
    HomeLibraryViewMode.SHELF -> 2
}
