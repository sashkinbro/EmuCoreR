// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.emulation

import android.content.Context
import android.util.Log
import com.sbro.emucorer.core.DocumentPathResolver
import com.sbro.emucorer.core.EcrCoreOptions
import com.sbro.emucorer.core.KeyboardMouseManager
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.CustomTouchControlLibrary
import com.sbro.emucorer.data.KeyboardMouseSettings
import com.sbro.emucorer.data.OverlayLayoutSnapshot
import com.sbro.emucorer.data.PerGameInterfaceSettings
import com.sbro.emucorer.data.PerGameSettings
import com.sbro.emucorer.data.PerGameSettingsRepository
import com.sbro.emucorer.data.SettingsSnapshot
import com.sbro.emucorer.data.TouchControlsLayoutProfile
import com.sbro.emucorer.data.saveTouchControlsLayout
import com.sbro.emucorer.data.withCustomTouchControls
import com.sbro.emucorer.data.withKeyboardMouseSettings
import com.sbro.emucorer.data.withTouchControlsLayout
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.combine
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.flow.flowOn
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.flow.updateAndGet
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

/**
 * The settings of the running session. A change is visible in [state] at once; the files are written
 * afterwards, one by one and in the order of the changes, to the game's profile or, when only the
 * BIOS runs, to the settings of the app.
 */
internal class SessionSettingsKeeper(
    private val context: Context,
    private val preferences: AppPreferences,
    private val profiles: PerGameSettingsRepository,
    private val state: MutableStateFlow<EmulationUiState>,
    private val game: () -> PlayedGame,
    /** Must outlive the screen: what was changed right before leaving is saved too. */
    writer: CoroutineScope
) {
    private class Global(
        val settings: SettingsSnapshot,
        val layout: OverlayLayoutSnapshot,
        val interfaceSettings: PerGameInterfaceSettings,
        val profile: PerGameSettings?
    )

    /** Keeps the order of the visible state and of the writes the same, whichever thread changes it. */
    private val lock = Any()
    private val writes = Channel<suspend () -> Unit>(Channel.UNLIMITED)
    private val pendingWrites = MutableStateFlow(0)

    // What the game overrides, layered over the values of the app and never written there.
    private var gameLayout: TouchControlsLayoutProfile? = null
    private var gameControls: CustomTouchControlLibrary? = null
    private var gameInterface: PerGameInterfaceSettings? = null
    private var globalInterface = PerGameInterfaceSettings()

    private val _keyboardMouse = MutableStateFlow<KeyboardMouseSettings?>(null)
    val keyboardMouse: StateFlow<KeyboardMouseSettings?> = _keyboardMouse.asStateFlow()

    init {
        writer.launch(Dispatchers.IO) {
            for (write in writes) {
                try {
                    write()
                } catch (error: CancellationException) {
                    // Only the end of the app ends this; a write that gave up must not stop the others.
                    currentCoroutineContext().ensureActive()
                } catch (error: Exception) {
                    Log.w(TAG, "Could not save a setting", error)
                } finally {
                    pendingWrites.update { it - 1 }
                }
            }
        }
    }

    /** No more changes; those made already are still written. */
    fun close() {
        writes.close()
    }

    suspend fun awaitSaved() {
        pendingWrites.first { it == 0 }
    }

    private fun save(write: suspend () -> Unit) {
        pendingWrites.update { it + 1 }
        if (writes.trySend(write).isFailure) pendingWrites.update { it - 1 }
    }

    // region Following the settings of the app

    /** Follows the app's settings until cancelled. While own changes are being saved, older values are not shown. */
    suspend fun followPreferences() {
        combine(
            preferences.settingsSnapshot,
            preferences.overlayLayoutSnapshot,
            preferences.globalInterfaceSettings,
            pendingWrites
        ) { _, _, _, pending -> pending }
            .flowOn(Dispatchers.Default)
            .collect { pending -> if (pending == 0) applyGlobal(readGlobal()) }
    }

    private suspend fun readGlobal(): Global = withContext(Dispatchers.IO) {
        Global(
            settings = preferences.settingsSnapshot.first(),
            layout = preferences.overlayLayoutSnapshot.first(),
            interfaceSettings = preferences.readInterfaceSettings(),
            profile = game().key?.let(profiles::get)
        )
    }

    private fun applyGlobal(global: Global) = synchronized(lock) {
        // Something was changed while this was read: it is read again when that is saved.
        if (pendingWrites.value != 0) return@synchronized
        globalInterface = global.interfaceSettings
        state.update { it.withGlobal(global, inGame = game().key != null) }
    }

    private fun EmulationUiState.withGlobal(global: Global, inGame: Boolean): EmulationUiState {
        val settings = global.settings
        // A running game has its own values already; only what no game can override follows the app.
        val base = if (inGame) this else withGlobalSettings(settings)
        val layout = base.withOverlayLayout(global.layout)
        return (gameLayout?.let(layout::withTouchControlsLayout) ?: layout)
            .copy(
                confirmSaveLoadActions = settings.confirmSaveLoadActions,
                backButtonExitsGame = settings.backButtonExitsGame,
                gameMenuLayoutStyle = settings.gameMenuLayoutStyle,
                gameMenuTabOrder = settings.gameMenuTabOrder,
                hiddenGameMenuTabs = settings.hiddenGameMenuTabs,
                gameMenuSectionOrder = settings.gameMenuSectionOrder,
                hiddenGameMenuSections = settings.hiddenGameMenuSections,
                customTouchControls = gameControls ?: settings.customTouchControls,
                touchControlVisualStyle = global.profile?.touchControlVisualStyle ?: settings.touchControlVisualStyle,
                touchControlPressEffect = global.profile?.touchControlPressEffect ?: settings.touchControlPressEffect
            )
            .withInterfaceSettings(effectiveInterface())
    }

    // endregion

    // region The game of the session

    /** Shows the controls of the game from its first frame; the rest comes with [load]. */
    fun begin(profile: PerGameSettings?) = synchronized(lock) {
        takeOverrides(profile)
        state.update {
            it.withTouchControlsProfile(gameLayout, gameControls).withInterfaceSettings(effectiveInterface())
        }
    }

    /** Everything a session runs with: the settings of the app, and over them those of the game. */
    suspend fun load(ownProfile: Boolean) {
        awaitSaved()
        val profile = if (ownProfile) game().key?.let(profiles::get) else null
        val global = readGlobal()
        synchronized(lock) {
            globalInterface = global.interfaceSettings
            takeOverrides(profile)
            state.update {
                it.withGlobalSettings(global.settings)
                    .withProfile(profile)
                    .withGlobal(global, inGame = true)
                    .copy(
                        gameSettingsProfileActive = profile != null,
                        perGameCoreOptions = profile?.coreOptions.orEmpty().filterKeys { !EcrCoreOptions.isManagedKey(it) }
                    )
            }
            showKeyboardMouse(profile?.keyboardMouse)
        }
    }

    /** The game is over: back to the settings of the app. */
    suspend fun end() {
        synchronized(lock) {
            takeOverrides(null)
            state.update { it.copy(gameSettingsProfileActive = false, perGameCoreOptions = emptyMap()) }
            showKeyboardMouse(null)
        }
        applyGlobal(readGlobal())
    }

    private fun takeOverrides(profile: PerGameSettings?) {
        gameLayout = profile?.touchControlsLayout
        gameControls = profile?.customTouchControls
        gameInterface = profile?.interfaceSettings?.sanitized()?.takeIf { it.providedKeys.isNotEmpty() }
    }

    private fun effectiveInterface(): PerGameInterfaceSettings =
        gameInterface?.resolveAgainst(globalInterface) ?: globalInterface

    private fun showKeyboardMouse(settings: KeyboardMouseSettings?) {
        _keyboardMouse.value = settings
        KeyboardMouseManager.setPerGameOverride(settings)
    }

    /** The profile keeps the name of the game it was found under last. */
    fun rememberName(game: PlayedGame) {
        val key = game.key ?: return
        save {
            val title = titleOf(game)
            profiles.update(key) { profile ->
                profile?.takeIf { it.gameTitle != title || it.gameSerial != game.serialOrNull }
                    ?.copy(gameTitle = title, gameSerial = game.serialOrNull)
            }
        }
    }

    private fun titleOf(game: PlayedGame): String = game.title.takeIf { it.isNotBlank() && it != BIOS_TITLE }
        ?: game.key?.let { DocumentPathResolver.getDisplayName(context, it).substringBeforeLast('.') }
        ?: "Unknown Game"

    // endregion

    // region Changes

    /** Changes settings of the session. [saveGlobal] stores them for the app when no game runs. */
    fun change(
        saveGlobal: suspend AppPreferences.() -> Unit = {},
        shaders: ShaderChainUpdate? = null,
        transform: (EmulationUiState) -> EmulationUiState
    ) = synchronized(lock) {
        val game = game()
        val key = game.key
        val changed = state.updateAndGet {
            val next = transform(it)
            if (key == null) next else next.copy(gameSettingsProfileActive = true)
        }
        save {
            if (key == null) {
                preferences.saveGlobal()
            } else {
                val global = preferences.settingsSnapshot.first()
                val title = titleOf(game)
                profiles.update(key) { existing -> changed.toProfile(game, title, global, existing, shaders) }
            }
        }
    }

    suspend fun saveShaders(update: ShaderChainUpdate) {
        change(shaders = update) { it }
        awaitSaved()
    }

    /**
     * Interface settings belong to the app, except for those the game overrides in the per-game
     * manager: changing one of them changes the game's own value.
     */
    fun changeInterface(
        key: String,
        saveGlobal: suspend AppPreferences.() -> Unit,
        transform: (PerGameInterfaceSettings) -> PerGameInterfaceSettings
    ) = synchronized(lock) {
        val gameKey = game().key
        val own = gameInterface
        if (gameKey != null && own != null && key in own.providedKeys) {
            val changed = transform(own.resolveAgainst(globalInterface))
                .copy(providedKeys = own.providedKeys)
                .sanitized()
            gameInterface = changed
            save {
                profiles.update(gameKey) { existing ->
                    existing?.copy(
                        interfaceSettings = changed,
                        providedKeys = existing.providedKeys?.plus("interfaceSettings")
                    )
                }
            }
        } else {
            globalInterface = transform(globalInterface).sanitized()
            save { preferences.saveGlobal() }
        }
        state.update { it.withInterfaceSettings(effectiveInterface()) }
    }

    /** Changes where the on-screen controls are; in a game this makes a layout of its own. */
    fun changeLayout(transform: (EmulationUiState) -> EmulationUiState) = synchronized(lock) {
        val game = game()
        val key = game.key
        val layout = state.updateAndGet {
            val next = transform(it)
            if (key == null) next else next.copy(gameSettingsProfileActive = true)
        }.toTouchControlsLayout()
        gameLayout = layout.takeIf { key != null }
        save {
            if (key == null) {
                preferences.saveTouchControlsLayout(layout)
            } else {
                val title = titleOf(game)
                profiles.update(key) { it.withTouchControlsLayout(key, title, game.serialOrNull, layout) }
            }
        }
    }

    /** The built-in layout: for a game its own copy of it, or it would get the layout of the app. */
    fun resetLayout() = synchronized(lock) {
        if (game().key != null) {
            changeLayout { it.withTouchControlsLayout(TouchControlsLayoutProfile()) }
        } else {
            gameLayout = null
            gameControls = null
            save { preferences.resetControlsLayout() }
        }
    }

    fun changeCustomControls(library: CustomTouchControlLibrary) = synchronized(lock) {
        val controls = library.sanitized()
        val game = game()
        val key = game.key
        gameControls = controls.takeIf { key != null }
        state.update {
            it.copy(
                customTouchControls = controls,
                gameSettingsProfileActive = it.gameSettingsProfileActive || key != null
            )
        }
        save {
            if (key == null) {
                preferences.setCustomTouchControls(controls)
            } else {
                val title = titleOf(game)
                profiles.update(key) { it.withCustomTouchControls(key, title, game.serialOrNull, controls) }
            }
        }
    }

    /** Keyboard and mouse of this game; null follows the app again. */
    fun changeKeyboardMouse(settings: KeyboardMouseSettings?) = synchronized(lock) {
        val game = game()
        val key = game.key ?: return@synchronized
        showKeyboardMouse(settings)
        save {
            val title = titleOf(game)
            profiles.update(key) { (it ?: game.emptyProfile(key, title)).withKeyboardMouseSettings(settings) }
        }
    }

    /** A core option changed in a game is kept for that game only. */
    fun changeCoreOption(option: String, value: String) = synchronized(lock) {
        val game = game()
        val key = game.key ?: return@synchronized
        state.update {
            it.copy(
                gameSettingsProfileActive = true,
                perGameCoreOptions = if (EcrCoreOptions.isManagedKey(option)) it.perGameCoreOptions
                else it.perGameCoreOptions + (option to value)
            )
        }
        save {
            val title = titleOf(game)
            profiles.update(key) { existing ->
                val profile = existing ?: game.emptyProfile(key, title)
                profile.copy(coreOptions = profile.coreOptions + (option to value))
            }
        }
    }

    /** Owns nothing yet, so everything still follows the app. */
    private fun PlayedGame.emptyProfile(key: String, title: String) =
        PerGameSettings(gameKey = key, gameTitle = title, gameSerial = serialOrNull, providedKeys = emptySet())

    // endregion

    private companion object {
        const val TAG = "SessionSettings"
    }
}

internal const val BIOS_TITLE = "PlayStation BIOS"

internal fun EmulationUiState.withOverlayLayout(snapshot: OverlayLayoutSnapshot): EmulationUiState = copy(
    overlayScale = snapshot.overlayScale,
    overlayOpacity = snapshot.overlayOpacity,
    hideOverlayOnGamepad = snapshot.hideOverlayOnGamepad,
    dpadOffset = snapshot.dpadOffset,
    lstickOffset = snapshot.lstickOffset,
    rstickOffset = snapshot.rstickOffset,
    actionOffset = snapshot.actionOffset,
    lbtnOffset = snapshot.lbtnOffset,
    rbtnOffset = snapshot.rbtnOffset,
    centerOffset = snapshot.centerOffset,
    stickScale = snapshot.stickScale,
    leftStickSensitivity = snapshot.leftStickSensitivity,
    rightStickSensitivity = snapshot.rightStickSensitivity,
    invertLeftStick = snapshot.invertLeftStick,
    invertRightStick = snapshot.invertRightStick,
    invertLeftStickHorizontal = snapshot.invertLeftStickHorizontal,
    invertRightStickHorizontal = snapshot.invertRightStickHorizontal,
    controlLayouts = snapshot.controlLayouts
)

internal fun EmulationUiState.toTouchControlsLayout(): TouchControlsLayoutProfile = TouchControlsLayoutProfile(
    dpadOffset = dpadOffset,
    lstickOffset = lstickOffset,
    rstickOffset = rstickOffset,
    actionOffset = actionOffset,
    lbtnOffset = lbtnOffset,
    rbtnOffset = rbtnOffset,
    centerOffset = centerOffset,
    stickScale = stickScale,
    controlLayouts = controlLayouts
)
