// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.CustomTouchControlLibrary
import com.sbro.emucorer.data.OverlayControlLayout
import com.sbro.emucorer.data.TouchControlPressEffect
import com.sbro.emucorer.data.TouchControlVisualStyle
import com.sbro.emucorer.data.TouchControlsLayoutProfile
import com.sbro.emucorer.ui.emulation.EmulationUiState

data class ControlsEditorState(
    val overlayScale: Int = 100,
    val touchControlVisualStyle: TouchControlVisualStyle = TouchControlVisualStyle.CLASSIC,
    val touchControlPressEffect: TouchControlPressEffect = TouchControlPressEffect.GROW,
    val dpadOffset: Pair<Float, Float> = AppPreferences.DEFAULT_DPAD_OFFSET_X to AppPreferences.DEFAULT_DPAD_OFFSET_Y,
    val lstickOffset: Pair<Float, Float> = AppPreferences.DEFAULT_LSTICK_OFFSET_X to AppPreferences.DEFAULT_LSTICK_OFFSET_Y,
    val rstickOffset: Pair<Float, Float> = AppPreferences.DEFAULT_RSTICK_OFFSET_X to AppPreferences.DEFAULT_RSTICK_OFFSET_Y,
    val actionOffset: Pair<Float, Float> = AppPreferences.DEFAULT_ACTION_OFFSET_X to AppPreferences.DEFAULT_ACTION_OFFSET_Y,
    val lbtnOffset: Pair<Float, Float> = AppPreferences.DEFAULT_LBTN_OFFSET_X to AppPreferences.DEFAULT_LBTN_OFFSET_Y,
    val rbtnOffset: Pair<Float, Float> = AppPreferences.DEFAULT_RBTN_OFFSET_X to AppPreferences.DEFAULT_RBTN_OFFSET_Y,
    val centerOffset: Pair<Float, Float> = AppPreferences.DEFAULT_CENTER_OFFSET_X to AppPreferences.DEFAULT_CENTER_OFFSET_Y,
    val stickScale: Int = 100,
    val stickToggleTarget: Int = AppPreferences.DEFAULT_STICK_TOGGLE_TARGET,
    val controlLayouts: Map<String, OverlayControlLayout> = AppPreferences.defaultOverlayControlLayouts(),
    val customControls: CustomTouchControlLibrary = CustomTouchControlLibrary.Empty
)

fun EmulationUiState.toControlsEditorState(): ControlsEditorState = ControlsEditorState(
    overlayScale = overlayScale,
    touchControlVisualStyle = touchControlVisualStyle,
    touchControlPressEffect = touchControlPressEffect,
    dpadOffset = dpadOffset,
    lstickOffset = lstickOffset,
    rstickOffset = rstickOffset,
    actionOffset = actionOffset,
    lbtnOffset = lbtnOffset,
    rbtnOffset = rbtnOffset,
    centerOffset = centerOffset,
    stickScale = stickScale,
    controlLayouts = controlLayouts,
    customControls = customTouchControls
)

fun TouchControlsLayoutProfile.toControlsEditorState(
    visualStyle: TouchControlVisualStyle,
    pressEffect: TouchControlPressEffect,
    overlayScale: Int,
    stickToggleTarget: Int = AppPreferences.DEFAULT_STICK_TOGGLE_TARGET,
    customControls: CustomTouchControlLibrary = CustomTouchControlLibrary.Empty
): ControlsEditorState = ControlsEditorState(
    overlayScale = overlayScale,
    touchControlVisualStyle = visualStyle,
    touchControlPressEffect = pressEffect,
    dpadOffset = dpadOffset,
    lstickOffset = lstickOffset,
    rstickOffset = rstickOffset,
    actionOffset = actionOffset,
    lbtnOffset = lbtnOffset,
    rbtnOffset = rbtnOffset,
    centerOffset = centerOffset,
    stickScale = stickScale,
    stickToggleTarget = AppPreferences.normalizeStickToggleTarget(stickToggleTarget),
    controlLayouts = controlLayouts,
    customControls = customControls
)

fun ControlsEditorState.toTouchControlsLayoutProfile(): TouchControlsLayoutProfile = TouchControlsLayoutProfile(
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
