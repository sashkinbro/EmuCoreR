// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.onboarding

import android.app.Activity
import android.app.Application
import android.net.Uri
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.sbro.emucorer.core.AppAnalytics
import com.sbro.emucorer.core.BiosValidator
import com.sbro.emucorer.core.EmulatorBridge
import com.sbro.emucorer.core.EmulatorDataLocation
import com.sbro.emucorer.core.EmulatorStorage
import com.sbro.emucorer.core.NativeApp
import com.sbro.emucorer.core.ProProductOffer
import com.sbro.emucorer.core.ProPurchaseManager
import com.sbro.emucorer.core.ProPurchaseTier
import com.sbro.emucorer.core.SetupValidator
import com.sbro.emucorer.core.StorageAccess
import com.sbro.emucorer.data.AppPreferences
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.collectLatest
import kotlinx.coroutines.flow.combine
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

data class OnboardingUiState(
    val biosPath: String? = null,
    val gamePaths: List<String> = emptyList(),
    val emulatorDataPath: String? = null,
    val sdCardDataPath: String? = null,
    val biosValid: Boolean = false,
    val gameFolderStatus: GameFolderStatus = GameFolderStatus.NOT_CHOSEN,
    val currentPage: Int = 0,
    val totalPages: Int = 5,
    val isProUnlocked: Boolean = false,
    val proPrice: String? = null,
    val proProducts: List<ProProductOffer> = emptyList(),
    val ownedProProductIds: Set<String> = emptySet(),
    val isProPurchaseStatusVerified: Boolean = false,
    val isProProductLoading: Boolean = false,
    val isProProductAvailable: Boolean = false,
    val isProPurchaseInProgress: Boolean = false,
    val proPurchaseMessageResId: Int? = null
) {
    val canContinue: Boolean get() = biosValid && gameFolderStatus.canContinue
}

class OnboardingViewModel(application: Application) : AndroidViewModel(application) {

    private val preferences = AppPreferences(application)
    private val proPurchaseManager = ProPurchaseManager.getInstance(application)
    private val biosRecheck = MutableStateFlow(0)
    private val gameFolderRecheck = MutableStateFlow(0)
    private val _uiState = MutableStateFlow(OnboardingUiState())
    val uiState: StateFlow<OnboardingUiState> = _uiState.asStateFlow()

    init {
        viewModelScope.launch {
            launch {
                proPurchaseManager.state.collect { proState ->
                    updateState(
                        isProUnlocked = proState.isProUnlocked,
                        proPrice = proState.productPrice,
                        proProducts = proState.products,
                        ownedProProductIds = proState.ownedProductIds,
                        isProPurchaseStatusVerified = proState.isPurchaseStatusVerified,
                        isProProductLoading = proState.isProductLoading,
                        isProProductAvailable = proState.isProductAvailable,
                        isProPurchaseInProgress = proState.isPurchaseInProgress,
                        proPurchaseMessageResId = proState.messageResId
                    )
                }
            }
            launch {
                // A folder chosen again may hold a BIOS by now, though its path is the same.
                combine(preferences.biosPath.distinctUntilChanged(), biosRecheck) { path, _ -> path }.collect { path ->
                    val biosValid = withContext(Dispatchers.IO) {
                        BiosValidator.hasUsableBiosFiles(getApplication(), path)
                    }
                    updateState(
                        biosPath = path,
                        biosValid = biosValid
                    )
                }
            }
            launch {
                // Choosing the same folder again does not change its path, so the check has its own trigger.
                combine(preferences.gamePaths.distinctUntilChanged(), gameFolderRecheck) { paths, _ -> paths }
                    .collectLatest { paths ->
                        val opens = withContext(Dispatchers.IO) {
                            paths.any { SetupValidator.isGameFolderAccessible(getApplication(), it) }
                        }
                        fun publish(hasGames: Boolean?) = updateState(
                            gamePaths = paths,
                            gameFolderStatus = GameFolderStatus.of(paths.isNotEmpty(), opens, hasGames)
                        )
                        publish(hasGames = null)
                        if (opens) {
                            publish(withContext(Dispatchers.IO) {
                                SetupValidator.hasCoreReadableGameFile(getApplication(), paths)
                            })
                        }
                    }
            }
            launch {
                preferences.emulatorDataPath.collect { path ->
                    updateState(emulatorDataPath = path)
                }
            }
            refreshEmulatorDataLocations()
        }
    }

    fun purchasePro(
        activity: Activity,
        tier: ProPurchaseTier = ProPurchaseTier.BASE,
        source: String = "other"
    ) {
        proPurchaseManager.purchase(activity, tier, source)
    }

    fun clearProPurchaseMessage() {
        proPurchaseManager.clearMessage()
    }

    fun setBiosPath(uri: Uri) {
        val application = getApplication<Application>()
        viewModelScope.launch(Dispatchers.IO) {
            val previousPath = preferences.biosPath.first()
            StorageAccess.takePersistableReadPermission(application, uri)
            preferences.setBiosPath(uri.toString())
            biosRecheck.update { it + 1 }
            if (previousPath != uri.toString()) {
                StorageAccess.releasePersistedPermission(application, previousPath)
            }
            val settings = preferences.settingsSnapshot.first()
            EmulatorBridge.applyRuntimeConfig(
                biosPath = uri.toString(),
                emulatorDataPath = _uiState.value.emulatorDataPath,
                renderer = settings.renderer,
                upscaleMultiplier = settings.upscaleMultiplier,
                aspectRatio = settings.aspectRatio,
                displayCrop = settings.displayCrop,
                audioVolume = settings.audioVolume,
                audioMuted = settings.audioMuted,
                audioOutputLatencyMs = settings.audioOutputLatencyMs,
                audioMinimalOutputLatency = settings.audioMinimalOutputLatency,
                enableFastBoot = settings.enableFastBoot,
                frameLimitEnabled = settings.frameLimitEnabled,
                targetFps = settings.targetFps,
                textureFiltering = settings.textureFiltering,
                shaderChainEnabled = settings.shaderChainEnabled,
                shaderChainPreset = settings.shaderChainPreset,
                widescreenPatches = settings.enableWidescreenPatches,
                enableIcacheEmulation = settings.enableIcacheEmulation,
                enableCddaAudio = settings.enableCddaAudio,
                multitapMode = settings.multitapMode
            )
        }
    }

    fun setGamePath(uri: Uri) {
        val application = getApplication<Application>()
        viewModelScope.launch(Dispatchers.IO) {
            StorageAccess.takePersistableReadPermission(application, uri)
            val rawPath = uri.toString()
            // Persist the user's valid SAF selection immediately. Game discovery runs in
            // the gamePaths collector on Dispatchers.IO and must not make the selection vanish.
            preferences.addGamePath(rawPath)
            gameFolderRecheck.update { it + 1 }
        }
    }

    fun removeGamePath(path: String) {
        viewModelScope.launch(Dispatchers.IO) {
            preferences.removeGamePath(path)
            StorageAccess.releasePersistedPermission(getApplication(), path)
        }
    }

    fun setEmulatorDataLocation(location: EmulatorDataLocation) {
        val application = getApplication<Application>()
        viewModelScope.launch(Dispatchers.IO) {
            val preparedRoot = EmulatorStorage.prepareStandardDataRoot(application, location)
            if (preparedRoot == null) {
                withContext(Dispatchers.Main) {
                    android.widget.Toast.makeText(
                        application,
                        com.sbro.emucorer.R.string.emulator_data_location_error,
                        android.widget.Toast.LENGTH_LONG
                    ).show()
                }
                refreshEmulatorDataLocations()
                return@launch
            }
            preferences.setEmulatorDataPath(preparedRoot.preferencePath)
            NativeApp.reloadDataRoot(preparedRoot.preferencePath ?: "")
        }
    }

    fun refreshEmulatorDataLocations() {
        viewModelScope.launch(Dispatchers.IO) {
            val sdCardDataPath = EmulatorStorage.sdCardRoot(getApplication())?.absolutePath
            withContext(Dispatchers.Main) {
                updateState(sdCardDataPath = sdCardDataPath)
            }
        }
    }

    fun setCurrentPage(page: Int) {
        val currentState = _uiState.value
        _uiState.value = currentState.copy(currentPage = page.coerceIn(0, currentState.totalPages - 1))
    }

    fun completeOnboarding(onFinished: () -> Unit) {
        if (!_uiState.value.canContinue) return
        viewModelScope.launch {
            preferences.setOnboardingCompleted(true)
            AppAnalytics.logOnboardingCompleted()
            onFinished()
        }
    }

    private fun updateState(
        biosPath: String? = _uiState.value.biosPath,
        gamePaths: List<String> = _uiState.value.gamePaths,
        emulatorDataPath: String? = _uiState.value.emulatorDataPath,
        sdCardDataPath: String? = _uiState.value.sdCardDataPath,
        biosValid: Boolean = _uiState.value.biosValid,
        gameFolderStatus: GameFolderStatus = _uiState.value.gameFolderStatus,
        currentPage: Int = _uiState.value.currentPage,
        isProUnlocked: Boolean = _uiState.value.isProUnlocked,
        proPrice: String? = _uiState.value.proPrice,
        proProducts: List<ProProductOffer> = _uiState.value.proProducts,
        ownedProProductIds: Set<String> = _uiState.value.ownedProProductIds,
        isProPurchaseStatusVerified: Boolean = _uiState.value.isProPurchaseStatusVerified,
        isProProductLoading: Boolean = _uiState.value.isProProductLoading,
        isProProductAvailable: Boolean = _uiState.value.isProProductAvailable,
        isProPurchaseInProgress: Boolean = _uiState.value.isProPurchaseInProgress,
        proPurchaseMessageResId: Int? = _uiState.value.proPurchaseMessageResId
    ) {
        _uiState.value = OnboardingUiState(
            biosPath = biosPath,
            gamePaths = gamePaths,
            emulatorDataPath = emulatorDataPath,
            sdCardDataPath = sdCardDataPath,
            biosValid = biosValid,
            gameFolderStatus = gameFolderStatus,
            currentPage = currentPage.coerceIn(0, 4),
            totalPages = 5,
            isProUnlocked = isProUnlocked,
            proPrice = proPrice,
            proProducts = proProducts,
            ownedProProductIds = ownedProProductIds,
            isProPurchaseStatusVerified = isProPurchaseStatusVerified,
            isProProductLoading = isProProductLoading,
            isProProductAvailable = isProProductAvailable,
            isProPurchaseInProgress = isProPurchaseInProgress,
            proPurchaseMessageResId = proPurchaseMessageResId
        )
    }
}
