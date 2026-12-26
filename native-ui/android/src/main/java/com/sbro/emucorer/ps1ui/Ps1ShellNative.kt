// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ps1ui

/**
 * JNI bridge for the native GLES 3.0 PS1 BIOS shell renderer.
 * Nothing in this module touches the emulation core.
 */
object Ps1ShellNative {
    init {
        System.loadLibrary("emucorer_ps1ui")
    }

    external fun nativeInit(): Boolean

    external fun nativeResize(width: Int, height: Int)

    external fun nativeDraw()

    external fun nativeShutdown()

    external fun nativeKey(key: Int)

    external fun nativeTouchDown(normX: Float, normY: Float)

    external fun nativeTouchMove(normX: Float, normY: Float)

    external fun nativeTouchUp(normX: Float, normY: Float)

    external fun nativeTouchCancel()

    external fun nativeTouchTwoFingerBack()

    external fun nativeTouchLongPress(normX: Float, normY: Float)

    external fun nativeSetStrings(keys: Array<String>, values: Array<String>)

    external fun nativeSetGames(
        titles: Array<String>,
        paths: Array<String>,
        serials: Array<String>,
        covers: Array<String>,
        sizes: Array<String>,
        dates: Array<String>,
        saveCounts: IntArray,
        latestSaveSlots: IntArray,
        latestSavePaths: Array<String>,
        discCounts: IntArray,
        discLabelsPacked: Array<String>,
        discPathsPacked: Array<String>,
    )

    external fun nativeSetSaves(
        titles: Array<String>,
        slots: Array<String>,
        slotNums: IntArray,
        dates: Array<String>,
        sizes: Array<String>,
        serials: Array<String>,
        previews: Array<String>,
        savePaths: Array<String>,
        gamePaths: Array<String>,
    )

    external fun nativeSetMemoryCards(
        slot1Name: String,
        slot1Size: String,
        slot1Status: String,
        slot2Name: String,
        slot2Size: String,
        slot2Status: String,
        cardNames: Array<String>,
        cardSizes: Array<String>,
        cardDates: Array<String>,
    )

    external fun nativeSetSettings(
        theme: Int,
        aspectMode: Int,
        orbsMode: Int,
        scanlinesMode: Int,
        bootAnimMode: Int,
        keyTone: Boolean,
        ambientSound: Boolean,
        swapConfirm: Boolean,
        touchControls: Boolean,
        time24h: Boolean,
        dateFormat: Int,
        keepScreenOn: Boolean,
    )

    external fun nativeSetSystemStatus(
        batteryLevel: Int,
        batteryCharging: Boolean,
        wifiConnected: Boolean,
        bluetoothConnected: Boolean,
        audioMuted: Boolean,
        freeStorage: String,
        deviceName: String,
        appVersion: String,
        biosStatus: String,
        biosValid: Boolean,
    )

    external fun nativeSetTouchMode(active: Boolean, showTutorial: Boolean)

    /** On a TV: no touch rows; [remote] shows the keys of a remote. */
    external fun nativeSetTvMode(tv: Boolean, remote: Boolean)

    external fun nativeSetGamesLoading(loading: Boolean)

    external fun nativeSetSavesLoading(loading: Boolean)

    external fun nativeTriggerTransition(kind: Int)

    /**
     * Where the player is as of the last drawn frame: {screen, main index, game tab, save slot}, with the
     * focused game's path in [gamePath]\[0]. Null before the first frame. Safe from any thread.
     */
    external fun nativeGetPlace(gamePath: Array<String>): IntArray?

    /**
     * Returns the player to a place, to the game once the library is there.
     * gameTab: 0 = All games, 1 = Recent (falls back to All while nothing was played).
     */
    external fun nativeSetPlace(screen: Int, mainIndex: Int, gameTab: Int, saveSlot: Int, gamePath: String)

    /** Recently played game paths, most recent first; drives the shell's "Recent" games tab. */
    external fun nativeSetRecentGames(paths: Array<String>)
}
