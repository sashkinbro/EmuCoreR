// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.data

import com.sbro.emucorer.core.AudioDefaults
import com.sbro.emucorer.core.EcrOptions
import com.sbro.emucorer.core.RendererDefaults
import com.sbro.emucorer.core.normalizeUpscale
import org.json.JSONArray
import org.json.JSONObject

internal fun List<PerGameSettings>.toProfilesJson(): JSONObject =
    JSONObject().put("profiles", JSONArray().apply { this@toProfilesJson.forEach { put(it.toJson()) } })

/** A profile that can't be read is left out; the others are kept. */
internal fun JSONObject.toProfiles(): List<PerGameSettings> {
    val profiles = optJSONArray("profiles") ?: return emptyList()
    return (0 until profiles.length()).mapNotNull { index ->
        profiles.optJSONObject(index)?.let { item -> runCatching { item.toPerGameSettings() }.getOrNull() }
    }.filter { it.gameKey.isNotBlank() }
}

/** The core option behind the app's own widescreen switch; stored values of it move to the switch. */
internal const val WIDESCREEN_CORE_OPTION_KEY = "ecr_GPU_WidescreenHack"

internal fun JSONObject.toPerGameSettings(): PerGameSettings {
    val rawCoreOptions = optJSONObject("coreOptions")?.let { obj ->
        buildMap {
            obj.keys().forEach { optionKey ->
                val normalizedKey = EcrOptions.normalizeOptionKey(optionKey)
                obj.optString(optionKey).takeIf { it.isNotBlank() }?.let { value ->
                    if (normalizedKey == optionKey || !containsKey(normalizedKey)) {
                        put(normalizedKey, value)
                    }
                }
            }
        }
    } ?: emptyMap()
    val widescreenCoreOption = rawCoreOptions[WIDESCREEN_CORE_OPTION_KEY]?.equals("true", ignoreCase = true)
    val providedKeys = keys().asSequence().toSet() +
        listOfNotNull(widescreenCoreOption?.let { "enableWidescreenPatches" })
    return PerGameSettings(
        gameKey = optString("gameKey"),
        gameTitle = optString("gameTitle"),
        gameSerial = optString("gameSerial").takeIf { it.isNotBlank() },
        renderer = optInt("renderer", RendererDefaults.AUTO).let(::sanitizeRendererValue),
        upscaleMultiplier = readUpscaleMultiplier(),
        aspectRatio = optInt("aspectRatio", 1).let(::sanitizeAspectRatioValue),
        localMultiplayerMode = optInt(
            "localMultiplayerMode",
            AppPreferences.LOCAL_MULTIPLAYER_OFF
        ).let(::sanitizeLocalMultiplayerMode),
        displayCrop = optJSONObject("displayCrop")?.let { crop ->
            DisplayCrop(
                left = crop.optInt("left", 0),
                top = crop.optInt("top", 0),
                right = crop.optInt("right", 0),
                bottom = crop.optInt("bottom", 0)
            ).sanitized()
        } ?: DisplayCrop.None,
        showFps = optBoolean("showFps", false),
        fpsOverlayMode = optInt("fpsOverlayMode", AppPreferences.FPS_OVERLAY_MODE_DETAILED),
        racingMode = optBoolean("racingMode", false),
        stickyButtons = optJSONArray("stickyButtons")?.let { array ->
            (0 until array.length()).mapNotNull { index ->
                (array.opt(index) as? String)?.takeIf { it.isNotBlank() }
            }.toSet()
        } ?: emptySet(),
        touchscreenRightStick = optBoolean(
            "touchscreenRightStick",
            AppPreferences.DEFAULT_TOUCHSCREEN_RIGHT_STICK
        ),
        touchscreenRightStickSensitivity = optInt(
            "touchscreenRightStickSensitivity",
            AppPreferences.DEFAULT_TOUCHSCREEN_RIGHT_STICK_SENSITIVITY
        ).coerceIn(
            AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MIN,
            AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MAX
        ),
        touchscreenLeftStick = optBoolean(
            "touchscreenLeftStick",
            AppPreferences.DEFAULT_TOUCHSCREEN_LEFT_STICK
        ),
        touchscreenLeftStickSensitivity = optInt(
            "touchscreenLeftStickSensitivity",
            AppPreferences.DEFAULT_TOUCHSCREEN_LEFT_STICK_SENSITIVITY
        ).coerceIn(
            AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MIN,
            AppPreferences.TOUCHSCREEN_RIGHT_STICK_SENSITIVITY_MAX
        ),
        touchHaptics = optBoolean("touchHaptics", false),
        touchHapticsPreset = optInt("touchHapticsPreset", AppPreferences.DEFAULT_TOUCH_HAPTICS_PRESET)
            .coerceIn(AppPreferences.TOUCH_HAPTICS_PRESET_SOFT, AppPreferences.TOUCH_HAPTICS_PRESET_STRONG),
        gyroMode = optInt("gyroMode", AppPreferences.GYRO_MODE_OFF).coerceIn(AppPreferences.GYRO_MODE_OFF, AppPreferences.GYRO_MODE_STEERING),
        gyroSensitivity = optInt("gyroSensitivity", AppPreferences.DEFAULT_GYRO_SENSITIVITY).coerceIn(25, 300),
        gyroSmoothing = optInt("gyroSmoothing", AppPreferences.DEFAULT_GYRO_SMOOTHING).coerceIn(0, 90),
        gyroInvertX = optBoolean("gyroInvertX", false),
        gyroInvertY = optBoolean("gyroInvertY", false),
        gamepadRightStickUpToR2 = optBoolean("gamepadRightStickUpToR2", false),
        gamepadRightStickDownToL2 = optBoolean("gamepadRightStickDownToL2", false),
        gamepadButtonHaptics = optBoolean("gamepadButtonHaptics", false),
        gamepadStickDeadzone = optInt("gamepadStickDeadzone", AppPreferences.DEFAULT_GAMEPAD_STICK_DEADZONE)
            .coerceIn(0, 35),
        gamepadLeftStickSensitivity = optInt("gamepadLeftStickSensitivity", AppPreferences.DEFAULT_GAMEPAD_STICK_SENSITIVITY)
            .coerceIn(50, 200),
        gamepadRightStickSensitivity = optInt("gamepadRightStickSensitivity", AppPreferences.DEFAULT_GAMEPAD_STICK_SENSITIVITY)
            .coerceIn(50, 200),
        gamepadLeftStickNegativeDeadzone = optInt(
            "gamepadLeftStickNegativeDeadzone",
            AppPreferences.DEFAULT_GAMEPAD_STICK_NEGATIVE_DEADZONE
        ).coerceIn(0, AppPreferences.GAMEPAD_STICK_NEGATIVE_DEADZONE_MAX),
        gamepadRightStickNegativeDeadzone = optInt(
            "gamepadRightStickNegativeDeadzone",
            AppPreferences.DEFAULT_GAMEPAD_STICK_NEGATIVE_DEADZONE
        ).coerceIn(0, AppPreferences.GAMEPAD_STICK_NEGATIVE_DEADZONE_MAX),
        gamepadLeftStickAntiDeadzone = optInt(
            "gamepadLeftStickAntiDeadzone",
            AppPreferences.DEFAULT_GAMEPAD_STICK_ANTI_DEADZONE
        ).coerceIn(0, AppPreferences.GAMEPAD_STICK_ANTI_DEADZONE_MAX),
        gamepadRightStickAntiDeadzone = optInt(
            "gamepadRightStickAntiDeadzone",
            AppPreferences.DEFAULT_GAMEPAD_STICK_ANTI_DEADZONE
        ).coerceIn(0, AppPreferences.GAMEPAD_STICK_ANTI_DEADZONE_MAX),
        gamepadLeftStickCurve = optInt(
            "gamepadLeftStickCurve",
            AppPreferences.DEFAULT_GAMEPAD_STICK_CURVE
        ).coerceIn(AppPreferences.GAMEPAD_STICK_CURVE_MIN, AppPreferences.GAMEPAD_STICK_CURVE_MAX),
        gamepadRightStickCurve = optInt(
            "gamepadRightStickCurve",
            AppPreferences.DEFAULT_GAMEPAD_STICK_CURVE
        ).coerceIn(AppPreferences.GAMEPAD_STICK_CURVE_MIN, AppPreferences.GAMEPAD_STICK_CURVE_MAX),
        gamepadBindingsByPad = decodeGamepadBindingsByPerGameJson(optJSONObject("gamepadBindingsByPad")),
        keyboardMouse = KeyboardMouseSettingsCodec.decode(optJSONObject("keyboardMouse")),
        autoSaveOnExit = optBoolean("autoSaveOnExit", false),
        autoLoadOnStart = optBoolean("autoLoadOnStart", false),
        enableFastBoot = optBoolean("enableFastBoot", true),
        enableCheats = optBoolean("enableCheats", false),
        frameSkip = optInt("frameSkip", 0).coerceIn(0, 4),
        frameLimitEnabled = optBoolean("frameLimitEnabled", true),
        targetFps = optInt("targetFps", 0).let { if (it <= 0) 0 else it.coerceIn(20, 120) },
        textureFiltering = optInt("textureFiltering", 0).coerceIn(0, 3),
        shaderChainOverrideEnabled = if (has("shaderChainOverrideEnabled")) {
            optBoolean("shaderChainOverrideEnabled", false)
        } else {
            null
        },
        shaderChainPreset = optString("shaderChainPreset").trim(),
        enableWidescreenPatches = widescreenCoreOption ?: optBoolean("enableWidescreenPatches", false),
        audioVolume = AudioDefaults.coerceVolume(
            optInt("audioVolume", AudioDefaults.VOLUME_DEFAULT)
        ),
        audioMuted = optBoolean("audioMuted", false),
        audioOutputLatencyMs = AudioDefaults.coerceOutputLatencyMs(
            optInt("audioOutputLatencyMs", AudioDefaults.OUTPUT_LATENCY_MS_DEFAULT)
        ),
        audioMinimalOutputLatency = optBoolean(
            "audioMinimalOutputLatency",
            AudioDefaults.MINIMAL_OUTPUT_LATENCY_DEFAULT
        ),
        enableIcacheEmulation = optBoolean("enableIcacheEmulation", false),
        enableCddaAudio = optBoolean("enableCddaAudio", true),
        multitapMode = optInt("multitapMode", 0).coerceIn(0, 3),
        memoryCardSlot1 = optionalCardOverride("memoryCardSlot1")
            ?: legacyMemoryCardSlotOverride(
                rawCoreOptions["ecr_MemoryCards_Card1Type"]
                    ?: rawCoreOptions["swanstation_MemoryCards_Card1Type"]
            ),
        memoryCardSlot2 = optionalCardOverride("memoryCardSlot2")
            ?: legacyMemoryCardSlotOverride(
                rawCoreOptions["ecr_MemoryCards_Card2Type"]
                    ?: rawCoreOptions["swanstation_MemoryCards_Card2Type"]
            ),
        dedicatedMemoryCards = optJSONArray("dedicatedMemoryCards")?.let { array ->
            buildList {
                for (index in 0 until array.length()) {
                    val name = array.optString(index)
                    if (name.isNotBlank()) add(name)
                }
            }
        }.orEmpty(),
        touchControlVisualStyle = if (has("touchControlVisualStyle")) {
            TouchControlVisualStyle.fromPreference(optInt("touchControlVisualStyle"))
        } else {
            null
        },
        touchControlPressEffect = if (has("touchControlPressEffect")) {
            TouchControlPressEffect.fromPreference(optInt("touchControlPressEffect"))
        } else {
            null
        },
        touchControlsLayout = optJSONObject("touchControlsLayout")?.toTouchControlsLayoutProfile(),
        customTouchControls = CustomTouchControlLibrary.decodeOrNull(
            optString("customTouchControls")
        ),
        coreOptions = rawCoreOptions.filterKeys {
            it !in LEGACY_MEMORY_CARD_CORE_OPTION_KEYS && it != WIDESCREEN_CORE_OPTION_KEY
        },
        interfaceSettings = optJSONObject("interfaceSettings")?.let { json ->
            runCatching { PerGameInterfaceSettings.decode(json.toString()) }.getOrNull()
        }?.takeIf { it.providedKeys.isNotEmpty() },
        providedKeys = providedKeys,
        updatedAt = optLong("updatedAt", System.currentTimeMillis())
    )
}

internal fun PerGameSettings.toJson(): JSONObject {
    return JSONObject().apply {
        put("gameKey", gameKey)
        put("gameTitle", gameTitle)
        put("gameSerial", gameSerial)
        val keys = providedKeys
        fun shouldWrite(key: String): Boolean = keys == null || key in keys
        if (shouldWrite("memoryCardSlot1")) memoryCardSlot1?.let { put("memoryCardSlot1", it) }
        if (shouldWrite("memoryCardSlot2")) memoryCardSlot2?.let { put("memoryCardSlot2", it) }
        if (shouldWrite("dedicatedMemoryCards") && dedicatedMemoryCards.isNotEmpty()) {
            put("dedicatedMemoryCards", JSONArray().apply { dedicatedMemoryCards.forEach { put(it) } })
        }
        if (shouldWrite("renderer")) put("renderer", sanitizeRendererValue(renderer))
        if (shouldWrite("upscaleMultiplier")) put("upscaleMultiplier", upscaleMultiplier.toDouble())
        if (shouldWrite("aspectRatio")) put("aspectRatio", sanitizeAspectRatioValue(aspectRatio))
        if (shouldWrite("localMultiplayerMode")) {
            put("localMultiplayerMode", sanitizeLocalMultiplayerMode(localMultiplayerMode))
        }
        if (shouldWrite("displayCrop")) put("displayCrop", JSONObject().apply {
            val crop = displayCrop.sanitized()
            put("left", crop.left)
            put("top", crop.top)
            put("right", crop.right)
            put("bottom", crop.bottom)
        })
        if (shouldWrite("showFps")) put("showFps", showFps)
        if (shouldWrite("fpsOverlayMode")) put("fpsOverlayMode", fpsOverlayMode)
        if (shouldWrite("racingMode")) put("racingMode", racingMode)
        if (shouldWrite("stickyButtons")) put("stickyButtons", JSONArray(stickyButtons.sorted()))
        if (shouldWrite("touchscreenRightStick")) put("touchscreenRightStick", touchscreenRightStick)
        if (shouldWrite("touchscreenRightStickSensitivity")) {
            put("touchscreenRightStickSensitivity", touchscreenRightStickSensitivity)
        }
        if (shouldWrite("touchscreenLeftStick")) put("touchscreenLeftStick", touchscreenLeftStick)
        if (shouldWrite("touchscreenLeftStickSensitivity")) {
            put("touchscreenLeftStickSensitivity", touchscreenLeftStickSensitivity)
        }
        if (shouldWrite("touchHaptics")) put("touchHaptics", touchHaptics)
        if (shouldWrite("touchHapticsPreset")) put("touchHapticsPreset", touchHapticsPreset)
        if (shouldWrite("gyroMode")) put("gyroMode", gyroMode)
        if (shouldWrite("gyroSensitivity")) put("gyroSensitivity", gyroSensitivity)
        if (shouldWrite("gyroSmoothing")) put("gyroSmoothing", gyroSmoothing)
        if (shouldWrite("gyroInvertX")) put("gyroInvertX", gyroInvertX)
        if (shouldWrite("gyroInvertY")) put("gyroInvertY", gyroInvertY)
        if (shouldWrite("gamepadRightStickUpToR2")) put("gamepadRightStickUpToR2", gamepadRightStickUpToR2)
        if (shouldWrite("gamepadRightStickDownToL2")) put("gamepadRightStickDownToL2", gamepadRightStickDownToL2)
        if (shouldWrite("gamepadButtonHaptics")) put("gamepadButtonHaptics", gamepadButtonHaptics)
        if (shouldWrite("gamepadStickDeadzone")) put("gamepadStickDeadzone", gamepadStickDeadzone.coerceIn(0, 35))
        if (shouldWrite("gamepadLeftStickSensitivity")) put("gamepadLeftStickSensitivity", gamepadLeftStickSensitivity.coerceIn(50, 200))
        if (shouldWrite("gamepadRightStickSensitivity")) put("gamepadRightStickSensitivity", gamepadRightStickSensitivity.coerceIn(50, 200))
        if (shouldWrite("gamepadLeftStickNegativeDeadzone")) put(
            "gamepadLeftStickNegativeDeadzone",
            gamepadLeftStickNegativeDeadzone.coerceIn(0, AppPreferences.GAMEPAD_STICK_NEGATIVE_DEADZONE_MAX)
        )
        if (shouldWrite("gamepadRightStickNegativeDeadzone")) put(
            "gamepadRightStickNegativeDeadzone",
            gamepadRightStickNegativeDeadzone.coerceIn(0, AppPreferences.GAMEPAD_STICK_NEGATIVE_DEADZONE_MAX)
        )
        if (shouldWrite("gamepadLeftStickAntiDeadzone")) put(
            "gamepadLeftStickAntiDeadzone",
            gamepadLeftStickAntiDeadzone.coerceIn(0, AppPreferences.GAMEPAD_STICK_ANTI_DEADZONE_MAX)
        )
        if (shouldWrite("gamepadRightStickAntiDeadzone")) put(
            "gamepadRightStickAntiDeadzone",
            gamepadRightStickAntiDeadzone.coerceIn(0, AppPreferences.GAMEPAD_STICK_ANTI_DEADZONE_MAX)
        )
        if (shouldWrite("gamepadLeftStickCurve")) put(
            "gamepadLeftStickCurve",
            gamepadLeftStickCurve.coerceIn(AppPreferences.GAMEPAD_STICK_CURVE_MIN, AppPreferences.GAMEPAD_STICK_CURVE_MAX)
        )
        if (shouldWrite("gamepadRightStickCurve")) put(
            "gamepadRightStickCurve",
            gamepadRightStickCurve.coerceIn(AppPreferences.GAMEPAD_STICK_CURVE_MIN, AppPreferences.GAMEPAD_STICK_CURVE_MAX)
        )
        if (shouldWrite("gamepadBindingsByPad") && gamepadBindingsByPad.isNotEmpty()) {
            put("gamepadBindingsByPad", encodeGamepadBindingsPerGameJson(gamepadBindingsByPad))
        }
        if (shouldWrite("keyboardMouse") && keyboardMouse != null) {
            put("keyboardMouse", KeyboardMouseSettingsCodec.encode(keyboardMouse))
        }
        if (shouldWrite("autoSaveOnExit")) put("autoSaveOnExit", autoSaveOnExit)
        if (shouldWrite("autoLoadOnStart")) put("autoLoadOnStart", autoLoadOnStart)
        if (shouldWrite("enableFastBoot")) put("enableFastBoot", enableFastBoot)
        if (shouldWrite("enableCheats")) put("enableCheats", enableCheats)
        if (shouldWrite("frameSkip")) put("frameSkip", frameSkip.coerceIn(0, 4))
        if (shouldWrite("frameLimitEnabled")) put("frameLimitEnabled", frameLimitEnabled)
        if (shouldWrite("targetFps")) put("targetFps", targetFps)
        if (shouldWrite("textureFiltering")) put("textureFiltering", textureFiltering.coerceIn(0, 3))
        shaderChainOverrideEnabled?.let { overrideEnabled ->
            put("shaderChainOverrideEnabled", overrideEnabled)
            put("shaderChainPreset", shaderChainPreset.trim())
        }
        if (shouldWrite("enableWidescreenPatches")) put("enableWidescreenPatches", enableWidescreenPatches)
        if (shouldWrite("audioVolume")) put("audioVolume", audioVolume)
        if (shouldWrite("audioMuted")) put("audioMuted", audioMuted)
        if (shouldWrite("audioOutputLatencyMs")) put("audioOutputLatencyMs", audioOutputLatencyMs)
        if (shouldWrite("audioMinimalOutputLatency")) put("audioMinimalOutputLatency", audioMinimalOutputLatency)
        if (shouldWrite("enableIcacheEmulation")) put("enableIcacheEmulation", enableIcacheEmulation)
        if (shouldWrite("enableCddaAudio")) put("enableCddaAudio", enableCddaAudio)
        if (shouldWrite("multitapMode")) put("multitapMode", multitapMode)
        val sanitizedCoreOptions = coreOptions.filterKeys { it !in LEGACY_MEMORY_CARD_CORE_OPTION_KEYS }
        if (sanitizedCoreOptions.isNotEmpty()) {
            put("coreOptions", JSONObject().apply {
                sanitizedCoreOptions.forEach { (optionKey, optionValue) -> put(optionKey, optionValue) }
            })
        }
        if (shouldWrite("touchControlVisualStyle")) {
            touchControlVisualStyle?.let { put("touchControlVisualStyle", it.preferenceValue) }
        }
        if (shouldWrite("touchControlPressEffect")) {
            touchControlPressEffect?.let { put("touchControlPressEffect", it.preferenceValue) }
        }
        if (shouldWrite("touchControlsLayout")) touchControlsLayout?.let { put("touchControlsLayout", it.toJson()) }
        if (shouldWrite("customTouchControls")) {
            customTouchControls?.sanitized()?.let { put("customTouchControls", it.encode()) }
        }
        // Nested inside the profile object so cloud sync never gains a new top-level field.
        if (shouldWrite("interfaceSettings")) {
            interfaceSettings?.sanitized()?.takeIf { it.providedKeys.isNotEmpty() }?.let {
                put("interfaceSettings", JSONObject(it.encode()))
            }
        }
        put("updatedAt", updatedAt)
    }
}

private fun TouchControlsLayoutProfile.toJson(): JSONObject {
    return JSONObject().apply {
        put("dpadOffset", dpadOffset.toJson())
        put("lstickOffset", lstickOffset.toJson())
        put("rstickOffset", rstickOffset.toJson())
        put("actionOffset", actionOffset.toJson())
        put("lbtnOffset", lbtnOffset.toJson())
        put("rbtnOffset", rbtnOffset.toJson())
        put("centerOffset", centerOffset.toJson())
        put(
            "stickScale",
            stickScale.coerceIn(AppPreferences.OVERLAY_CONTROL_SCALE_MIN, AppPreferences.OVERLAY_CONTROL_SCALE_MAX)
        )
        put("controlLayouts", controlLayouts.toJson())
    }
}

private fun JSONObject.toTouchControlsLayoutProfile(): TouchControlsLayoutProfile {
    val stickScale = optInt("stickScale", AppPreferences.OVERLAY_CONTROL_SCALE_DEFAULT)
        .coerceIn(AppPreferences.OVERLAY_CONTROL_SCALE_MIN, AppPreferences.OVERLAY_CONTROL_SCALE_MAX)
    val layouts = optJSONObject("controlLayouts")
        ?.toOverlayControlLayouts()
        ?.takeIf { it.isNotEmpty() }
        ?: AppPreferences.defaultOverlayControlLayouts(stickScale)
    return TouchControlsLayoutProfile(
        dpadOffset = readOffset("dpadOffset", AppPreferences.DEFAULT_DPAD_OFFSET_X to AppPreferences.DEFAULT_DPAD_OFFSET_Y),
        lstickOffset = readOffset("lstickOffset", AppPreferences.DEFAULT_LSTICK_OFFSET_X to AppPreferences.DEFAULT_LSTICK_OFFSET_Y),
        rstickOffset = readOffset("rstickOffset", AppPreferences.DEFAULT_RSTICK_OFFSET_X to AppPreferences.DEFAULT_RSTICK_OFFSET_Y),
        actionOffset = readOffset("actionOffset", AppPreferences.DEFAULT_ACTION_OFFSET_X to AppPreferences.DEFAULT_ACTION_OFFSET_Y),
        lbtnOffset = readOffset("lbtnOffset", AppPreferences.DEFAULT_LBTN_OFFSET_X to AppPreferences.DEFAULT_LBTN_OFFSET_Y),
        rbtnOffset = readOffset("rbtnOffset", AppPreferences.DEFAULT_RBTN_OFFSET_X to AppPreferences.DEFAULT_RBTN_OFFSET_Y),
        centerOffset = readOffset("centerOffset", AppPreferences.DEFAULT_CENTER_OFFSET_X to AppPreferences.DEFAULT_CENTER_OFFSET_Y),
        stickScale = stickScale,
        controlLayouts = layouts
    )
}

private fun Pair<Float, Float>.toJson(): JSONObject {
    return JSONObject()
        .put("x", first.toDouble())
        .put("y", second.toDouble())
}

private fun JSONObject.readOffset(key: String, fallback: Pair<Float, Float>): Pair<Float, Float> {
    val json = optJSONObject(key) ?: return fallback
    return json.optDouble("x", fallback.first.toDouble()).toFloat() to
        json.optDouble("y", fallback.second.toDouble()).toFloat()
}

private fun Map<String, OverlayControlLayout>.toJson(): JSONObject {
    return JSONObject().apply {
        forEach { (id, layout) ->
            put(id, layout.toJson())
        }
    }
}

private fun JSONObject.toOverlayControlLayouts(): Map<String, OverlayControlLayout> {
    return keys().asSequence().associateWith { id ->
        optJSONObject(id)?.toOverlayControlLayout() ?: OverlayControlLayout()
    }
}

private fun OverlayControlLayout.toJson(): JSONObject {
    return JSONObject()
        .put("offset", offset.toJson())
        .put(
            "scale",
            scale.coerceIn(AppPreferences.OVERLAY_CONTROL_SCALE_MIN, AppPreferences.OVERLAY_CONTROL_SCALE_MAX)
        )
        .put("widthScale", widthScale.coerceIn(100, 240))
        .put(
            "opacity",
            opacity.coerceIn(
                AppPreferences.OVERLAY_CONTROL_OPACITY_MIN,
                AppPreferences.OVERLAY_CONTROL_OPACITY_MAX
            )
        )
        .put("visible", visible)
        .put("surfaceOnly", surfaceOnly)
        .apply {
            secondaryActionId
                ?.takeIf { it in CustomTouchControl.ALLOWED_ACTION_IDS }
                ?.let { put("secondaryActionId", it) }
        }
}

private fun JSONObject.toOverlayControlLayout(): OverlayControlLayout {
    return OverlayControlLayout(
        offset = readOffset("offset", 0f to 0f),
        scale = optInt("scale", AppPreferences.OVERLAY_CONTROL_SCALE_DEFAULT)
            .coerceIn(AppPreferences.OVERLAY_CONTROL_SCALE_MIN, AppPreferences.OVERLAY_CONTROL_SCALE_MAX),
        widthScale = optInt("widthScale", 100).coerceIn(100, 240),
        opacity = optInt("opacity", AppPreferences.OVERLAY_CONTROL_OPACITY_DEFAULT)
            .coerceIn(
                AppPreferences.OVERLAY_CONTROL_OPACITY_MIN,
                AppPreferences.OVERLAY_CONTROL_OPACITY_MAX
            ),
        visible = optBoolean("visible", true),
        surfaceOnly = optBoolean("surfaceOnly", false),
        secondaryActionId = optString("secondaryActionId")
            .takeIf { it in CustomTouchControl.ALLOWED_ACTION_IDS }
    )
}

private fun sanitizeRendererValue(value: Int): Int {
    return RendererDefaults.normalizeAndroidRenderer(value)
}

private fun sanitizeAspectRatioValue(value: Int): Int {
    return if (value in 0..4) value else 1
}

private fun sanitizeLocalMultiplayerMode(value: Int): Int {
    return value.coerceIn(
        AppPreferences.LOCAL_MULTIPLAYER_OFF,
        AppPreferences.LOCAL_MULTIPLAYER_HORIZONTAL_CROP_SWAPPED
    )
}

/** Distinguishes an absent/null card override from an explicit empty string. */
private fun JSONObject.optionalCardOverride(key: String): String? =
    if (has(key) && !isNull(key)) optString(key) else null

private fun JSONObject.readUpscaleMultiplier(): Float {
    val doubleValue = optDouble("upscaleMultiplier", Double.NaN)
    return when {
        !doubleValue.isNaN() -> doubleValue.toFloat()
        has("upscaleMultiplier") -> optInt("upscaleMultiplier", 1).toFloat()
        else -> 1f
    }.let(::normalizeUpscale)
}

private fun decodeGamepadBindingsByPerGameJson(json: JSONObject?): Map<Int, Map<String, Int>> {
    if (json == null) return emptyMap()
    return runCatching {
        val result = mutableMapOf<Int, Map<String, Int>>()
        json.keys().forEach { key ->
            val padIndex = key.toIntOrNull() ?: return@forEach
            val bindingsObj = json.optJSONObject(key) ?: return@forEach
            val bindings = mutableMapOf<String, Int>()
            bindingsObj.keys().forEach { actionId ->
                val keyCode = bindingsObj.optInt(actionId, Int.MIN_VALUE)
                if (keyCode != Int.MIN_VALUE) bindings[actionId] = keyCode
            }
            if (bindings.isNotEmpty()) result[padIndex.coerceIn(0, 1)] = bindings
        }
        result
    }.getOrDefault(emptyMap())
}

private fun encodeGamepadBindingsPerGameJson(bindingsByPad: Map<Int, Map<String, Int>>): JSONObject {
    return JSONObject().apply {
        bindingsByPad.toSortedMap().forEach { (padIndex, bindings) ->
            if (bindings.isEmpty()) return@forEach
            put(
                padIndex.toString(),
                JSONObject().apply {
                    bindings.toSortedMap().forEach { (actionId, keyCode) ->
                        put(actionId, keyCode)
                    }
                }
            )
        }
    }
}
