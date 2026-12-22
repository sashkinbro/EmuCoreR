package com.sbro.emucorer.data

import android.content.Context
import com.sbro.emucorer.core.AudioDefaults
import com.sbro.emucorer.core.EmulatorBridge
import org.json.JSONObject

data class PerGameSettings(
    val gameKey: String,
    val gameTitle: String,
    val gameSerial: String? = null,
    val renderer: Int = EmulatorBridge.AUTO_RENDERER,
    val upscaleMultiplier: Float = 1f,
    val aspectRatio: Int = 1,
    val localMultiplayerMode: Int = AppPreferences.LOCAL_MULTIPLAYER_OFF,
    val displayCrop: DisplayCrop = DisplayCrop.None,
    val showFps: Boolean = false,
    val fpsOverlayMode: Int = AppPreferences.FPS_OVERLAY_MODE_DETAILED,
    val racingMode: Boolean = false,
    val stickyButtons: Set<String> = emptySet(),
    val touchscreenRightStick: Boolean = AppPreferences.DEFAULT_TOUCHSCREEN_RIGHT_STICK,
    val touchscreenRightStickSensitivity: Int = AppPreferences.DEFAULT_TOUCHSCREEN_RIGHT_STICK_SENSITIVITY,
    val touchscreenLeftStick: Boolean = AppPreferences.DEFAULT_TOUCHSCREEN_LEFT_STICK,
    val touchscreenLeftStickSensitivity: Int = AppPreferences.DEFAULT_TOUCHSCREEN_LEFT_STICK_SENSITIVITY,
    val touchHaptics: Boolean = false,
    val touchHapticsPreset: Int = AppPreferences.DEFAULT_TOUCH_HAPTICS_PRESET,
    val gyroMode: Int = AppPreferences.GYRO_MODE_OFF,
    val gyroSensitivity: Int = AppPreferences.DEFAULT_GYRO_SENSITIVITY,
    val gyroSmoothing: Int = AppPreferences.DEFAULT_GYRO_SMOOTHING,
    val gyroInvertX: Boolean = false,
    val gyroInvertY: Boolean = false,
    val gamepadRightStickUpToR2: Boolean = false,
    val gamepadRightStickDownToL2: Boolean = false,
    val gamepadButtonHaptics: Boolean = false,
    val gamepadStickDeadzone: Int = AppPreferences.DEFAULT_GAMEPAD_STICK_DEADZONE,
    val gamepadLeftStickSensitivity: Int = AppPreferences.DEFAULT_GAMEPAD_STICK_SENSITIVITY,
    val gamepadRightStickSensitivity: Int = AppPreferences.DEFAULT_GAMEPAD_STICK_SENSITIVITY,
    val gamepadLeftStickNegativeDeadzone: Int = AppPreferences.DEFAULT_GAMEPAD_STICK_NEGATIVE_DEADZONE,
    val gamepadRightStickNegativeDeadzone: Int = AppPreferences.DEFAULT_GAMEPAD_STICK_NEGATIVE_DEADZONE,
    val gamepadLeftStickAntiDeadzone: Int = AppPreferences.DEFAULT_GAMEPAD_STICK_ANTI_DEADZONE,
    val gamepadRightStickAntiDeadzone: Int = AppPreferences.DEFAULT_GAMEPAD_STICK_ANTI_DEADZONE,
    val gamepadLeftStickCurve: Int = AppPreferences.DEFAULT_GAMEPAD_STICK_CURVE,
    val gamepadRightStickCurve: Int = AppPreferences.DEFAULT_GAMEPAD_STICK_CURVE,
    val gamepadBindingsByPad: Map<Int, Map<String, Int>> = emptyMap(),
    /** Null means this game inherits the global keyboard/mouse configuration. */
    val keyboardMouse: KeyboardMouseSettings? = null,
    val autoSaveOnExit: Boolean = false,
    val autoLoadOnStart: Boolean = false,
    val enableFastBoot: Boolean = true,
    val enableCheats: Boolean = false,
    val frameSkip: Int = 0,
    val frameLimitEnabled: Boolean = true,
    val targetFps: Int = 0,
    val textureFiltering: Int = 0,
    val shaderChainOverrideEnabled: Boolean? = null,
    val shaderChainPreset: String = "",
    val enableWidescreenPatches: Boolean = false,
    val touchControlVisualStyle: TouchControlVisualStyle? = null,
    val touchControlPressEffect: TouchControlPressEffect? = null,
    val touchControlsLayout: TouchControlsLayoutProfile? = null,
    val customTouchControls: CustomTouchControlLibrary? = null,
    val audioVolume: Int = AudioDefaults.VOLUME_DEFAULT,
    val audioMuted: Boolean = false,
    val audioOutputLatencyMs: Int = AudioDefaults.OUTPUT_LATENCY_MS_DEFAULT,
    val audioMinimalOutputLatency: Boolean = AudioDefaults.MINIMAL_OUTPUT_LATENCY_DEFAULT,
    val enableIcacheEmulation: Boolean = false,
    val enableCddaAudio: Boolean = true,
    val multitapMode: Int = 0,
    val cdReadAhead: Int = 0,
    /**
     * Per-game memory-card overrides: null = follow the global slot
     * assignment, "" = no card in the slot, otherwise a card file name.
     */
    val memoryCardSlot1: String? = null,
    val memoryCardSlot2: String? = null,
    /** Cards created for this game; hidden from other games' selectors. */
    val dedicatedMemoryCards: List<String> = emptyList(),
    /** Per-game ECR core option overrides (key -> value). */
    val coreOptions: Map<String, String> = emptyMap(),
    /** Sparse interface overrides (overlay, FPS overlay, auto-save); null = the game follows the app settings. */
    val interfaceSettings: PerGameInterfaceSettings? = null,
    val providedKeys: Set<String>? = null,
    val updatedAt: Long = System.currentTimeMillis()
)

internal data class ResolvedShaderChain(
    val enabled: Boolean,
    val preset: String
)

internal fun PerGameSettings.resolveShaderChain(
    globalEnabled: Boolean,
    globalPreset: String
): ResolvedShaderChain {
    val preset = when (shaderChainOverrideEnabled) {
        null -> globalPreset
        false -> ""
        true -> shaderChainPreset
    }.trim()
    val requestedEnabled = shaderChainOverrideEnabled ?: globalEnabled
    return ResolvedShaderChain(
        enabled = requestedEnabled && preset.isNotEmpty(),
        preset = preset.takeIf { requestedEnabled }.orEmpty()
    )
}

data class TouchControlsLayoutProfile(
    val dpadOffset: Pair<Float, Float> = AppPreferences.DEFAULT_DPAD_OFFSET_X to AppPreferences.DEFAULT_DPAD_OFFSET_Y,
    val lstickOffset: Pair<Float, Float> = AppPreferences.DEFAULT_LSTICK_OFFSET_X to AppPreferences.DEFAULT_LSTICK_OFFSET_Y,
    val rstickOffset: Pair<Float, Float> = AppPreferences.DEFAULT_RSTICK_OFFSET_X to AppPreferences.DEFAULT_RSTICK_OFFSET_Y,
    val actionOffset: Pair<Float, Float> = AppPreferences.DEFAULT_ACTION_OFFSET_X to AppPreferences.DEFAULT_ACTION_OFFSET_Y,
    val lbtnOffset: Pair<Float, Float> = AppPreferences.DEFAULT_LBTN_OFFSET_X to AppPreferences.DEFAULT_LBTN_OFFSET_Y,
    val rbtnOffset: Pair<Float, Float> = AppPreferences.DEFAULT_RBTN_OFFSET_X to AppPreferences.DEFAULT_RBTN_OFFSET_Y,
    val centerOffset: Pair<Float, Float> = AppPreferences.DEFAULT_CENTER_OFFSET_X to AppPreferences.DEFAULT_CENTER_OFFSET_Y,
    val stickScale: Int = 100,
    val controlLayouts: Map<String, OverlayControlLayout> = AppPreferences.defaultOverlayControlLayouts()
)

/**
 * Settings of single games. Every instance works on the same [PerGameSettingsStore], so a change made
 * in one screen is seen by all the others at once.
 */
class PerGameSettingsRepository internal constructor(private val store: PerGameSettingsStore) {
    constructor(context: Context) : this(PerGameSettingsStore.shared(context))

    fun get(gameKey: String): PerGameSettings? = store.profiles()[gameKey]

    fun getAll(): List<PerGameSettings> = store.profiles().values.toList()

    fun save(settings: PerGameSettings) {
        store.change { it + (settings.gameKey to settings.copy(updatedAt = System.currentTimeMillis())) }
    }

    /** Changes one profile without losing what others change at the same time; null leaves it as it is. */
    fun update(gameKey: String, transform: (PerGameSettings?) -> PerGameSettings?) {
        store.change { profiles ->
            val updated = transform(profiles[gameKey]) ?: return@change profiles
            profiles + (gameKey to updated.copy(updatedAt = System.currentTimeMillis()))
        }
    }

    fun delete(gameKey: String) = store.change { it - gameKey }

    fun deleteAll() = store.change { emptyMap() }

    /** Waits until everything changed so far is in the file. */
    fun flush() = store.flush()

    fun exportJson(): JSONObject = getAll().toProfilesJson()

    fun importJson(json: JSONObject) {
        val imported = json.toProfiles().associateBy { it.gameKey }
        store.change { imported }
        store.flush()
    }
}
