// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.settings

import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.size
import androidx.compose.runtime.MutableState
import androidx.compose.runtime.Stable
import androidx.compose.runtime.State
import androidx.compose.runtime.derivedStateOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import com.sbro.emucorer.data.AppPreferences
import com.sbro.emucorer.data.CustomTouchControl
import com.sbro.emucorer.data.CustomTouchControlContent
import com.sbro.emucorer.data.CustomTouchControlLibrary
import com.sbro.emucorer.data.OverlayControlLayout
import com.sbro.emucorer.data.TouchLayoutDocument
import com.sbro.emucorer.data.overlayControlActionId
import java.util.UUID

/** What the editor tells its host: every call is one finished change, to be stored. */
internal class ControlsEditorHost(
    val onUpdateControlOffset: (String, Pair<Float, Float>) -> Unit,
    val onUpdateControlOffsets: (Map<String, Pair<Float, Float>>) -> Unit,
    val onUpdateControlScale: (String, Int) -> Unit,
    val onUpdateControlWidthScale: (String, Int) -> Unit,
    val onUpdateControlOpacity: (String, Int) -> Unit,
    val onUpdateControlCombo: (String, String?) -> Unit,
    val onSetControlVisible: (String, Boolean) -> Unit,
    val onSetStickSurfaceMode: (String, Boolean) -> Unit,
    val onResetLayout: () -> Unit,
    val onCustomControlsChange: (CustomTouchControlLibrary) -> Unit,
    val onRestoreLayout: ((Map<String, OverlayControlLayout>, CustomTouchControlLibrary) -> Unit)?
)

/** The dialog that is open over the editor; there is never more than one. */
internal sealed interface EditorDialog {
    data object CreateButton : EditorDialog
    data class CustomCombo(val customId: String) : EditorDialog
    data class StandardCombo(val controlId: String) : EditorDialog
    data class DeleteCustom(val control: CustomTouchControl) : EditorDialog
    data object SavedLayouts : EditorDialog
}

/**
 * The layout as it is being edited. A drag changes only the copy held here; the host hears about it when
 * the finger is lifted, and about every other edit at once.
 */
@Stable
internal class ControlsEditorModel(
    state: State<ControlsEditorState>,
    host: State<ControlsEditorHost>,
    selectedId: MutableState<String?>,
    showGrid: MutableState<Boolean>,
    snapToGrid: MutableState<Boolean>
) {
    val state by state
    private val host by host

    var controlLayouts by mutableStateOf(this.state.controlLayouts)
        private set
    var customControls by mutableStateOf(this.state.customControls.sanitized())
        private set
    val history = EditorLayoutHistory(EditorLayoutSnapshot(controlLayouts, customControls))

    var selectedId by selectedId
        private set
    var showGrid by showGrid
    var snapToGrid by snapToGrid
    var dialog by mutableStateOf<EditorDialog?>(null)
    var showAdjustPanel by mutableStateOf(false)
    var groupScalePercent by mutableIntStateOf(100)
        private set

    /** Where the selected control is on the canvas; a copy of a standard button starts from it. */
    var selectedGeometry by mutableStateOf<EditorControlGeometry?>(null)

    /** Scaling a group needs the live canvas, so the preview supplies the action. */
    var groupScaleAction: ((Float) -> Unit)? = null

    val canRestoreLayout: Boolean get() = host.onRestoreLayout != null

    private val defaultLayouts by derivedStateOf {
        AppPreferences.defaultOverlayControlLayouts(this.state.stickScale)
    }

    private val toggleStickId: String
        get() = if (
            AppPreferences.normalizeStickToggleTarget(state.stickToggleTarget) == AppPreferences.STICK_TOGGLE_LEFT
        ) {
            "left_stick"
        } else {
            "right_stick"
        }

    // What is selected. Derived, so that dragging a control doesn't redraw the tools and the panels.

    val selectedCustomControl: CustomTouchControl? by derivedStateOf {
        this.selectedId?.toCustomControlIdOrNull()?.let(::customControl)
    }
    val selectedIsGroup: Boolean get() = selectedId in ControlGroupIds
    val selectedIsStick: Boolean get() = isStick(selectedId)

    /** The layout of the selected standard control without its position. */
    val selectedLayout: OverlayControlLayout? by derivedStateOf {
        this.selectedId?.let { id ->
            (controlLayouts[id] ?: defaultLayouts[id] ?: OverlayControlLayout()).copy(offset = 0f to 0f)
        }
    }
    val canAddControl: Boolean by derivedStateOf {
        customControls.controls.size < CustomTouchControlLibrary.MAX_CONTROLS
    }
    val canDuplicateSelected: Boolean by derivedStateOf {
        val id = this.selectedId
        when {
            !canAddControl -> false
            selectedCustomControl != null -> true
            id != null && !selectedIsGroup -> overlayControlActionId(id) != null && selectedGeometry != null
            else -> false
        }
    }

    fun customControl(id: String): CustomTouchControl? = customControls.controls.firstOrNull { it.id == id }

    fun secondaryActionOf(controlId: String): String? =
        (controlLayouts[controlId] ?: defaultLayouts[controlId])?.secondaryActionId

    fun select(controlId: String?) {
        if (controlId == selectedId) return
        selectedId = controlId
        showAdjustPanel = false
        groupScalePercent = 100
        groupScaleAction = null
    }

    // The host's copy came back: after our own edit, or after a reset of everything.

    fun acceptControlLayouts(layouts: Map<String, OverlayControlLayout>) {
        controlLayouts = layouts
    }

    fun acceptCustomControls(library: CustomTouchControlLibrary) {
        customControls = library.sanitized()
    }

    // Standard controls

    private fun isStick(controlId: String?): Boolean = controlId == "left_stick" || controlId == "right_stick"

    private fun layoutOf(controlId: String): OverlayControlLayout =
        controlLayouts[controlId]
            ?: defaultLayouts[controlId]
            ?: OverlayControlLayout(scale = if (controlId.contains("stick")) state.stickScale else 100)

    fun offsetOf(controlId: String): Pair<Float, Float> = layoutOf(controlId).offset

    private inline fun edit(controlId: String, change: (OverlayControlLayout) -> OverlayControlLayout) {
        controlLayouts = controlLayouts + (controlId to change(layoutOf(controlId)))
    }

    fun moveControl(controlId: String, offset: Pair<Float, Float>) = edit(controlId) { it.copy(offset = offset) }

    fun commitPosition(controlId: String) = host.onUpdateControlOffset(controlId, offsetOf(controlId))

    fun commitPositions(controlIds: List<String>) =
        host.onUpdateControlOffsets(controlIds.associateWith(::offsetOf))

    fun setOffsets(offsets: Map<String, Pair<Float, Float>>) {
        if (offsets.isEmpty()) return
        controlLayouts = controlLayouts + offsets.mapValues { (id, offset) -> layoutOf(id).copy(offset = offset) }
        host.onUpdateControlOffsets(offsets)
    }

    private fun setVisible(controlId: String, visible: Boolean) {
        edit(controlId) { it.copy(visible = visible) }
        host.onSetControlVisible(controlId, visible)
    }

    fun setScale(controlId: String, scale: Int) {
        val next = scale.coerceIn(AppPreferences.OVERLAY_CONTROL_SCALE_MIN, AppPreferences.OVERLAY_CONTROL_SCALE_MAX)
        edit(controlId) { it.copy(scale = next) }
        host.onUpdateControlScale(controlId, next)
    }

    fun setWidthScale(controlId: String, widthScale: Int) {
        val next = widthScale.coerceIn(StickPanelWidthMin, StickPanelWidthMax)
        edit(controlId) { it.copy(widthScale = next) }
        host.onUpdateControlWidthScale(controlId, next)
    }

    fun setOpacity(controlId: String, opacity: Int) {
        val next = opacity.coerceIn(
            AppPreferences.OVERLAY_CONTROL_OPACITY_MIN,
            AppPreferences.OVERLAY_CONTROL_OPACITY_MAX
        )
        edit(controlId) { it.copy(opacity = next) }
        host.onUpdateControlOpacity(controlId, next)
    }

    fun setSecondaryAction(controlId: String, secondaryActionId: String?) {
        val next = secondaryActionId
            ?.takeIf { it in CustomTouchControl.ALLOWED_ACTION_IDS }
            ?.takeUnless { it == overlayControlActionId(controlId) }
        edit(controlId) { it.copy(secondaryActionId = next) }
        host.onUpdateControlCombo(controlId, next)
    }

    fun toggleStickSurfaceMode() {
        val controlId = selectedId?.takeIf(::isStick) ?: return
        val enabled = !layoutOf(controlId).surfaceOnly
        edit(controlId) { it.copy(surfaceOnly = enabled) }
        host.onSetStickSurfaceMode(controlId, enabled)
    }

    fun scaleGroupTo(percent: Int) {
        val next = percent.coerceIn(GroupScaleMinPercent, GroupScaleMaxPercent)
        groupScaleAction?.invoke(next.toFloat() / groupScalePercent.toFloat())
        groupScalePercent = next
    }

    fun toggleSelectedVisibility() {
        val controlId = selectedId ?: return
        val custom = selectedCustomControl
        if (custom != null) {
            updateCustomControl(custom.copy(enabled = !custom.enabled))
        } else if (controlId !in ControlGroupIds) {
            // The stick and its toggle D-pad share one slot. Showing either hides the other, but hiding
            // one never forces its counterpart back on, so both can stay hidden.
            val visibility = resolveControlVisibilityToggle(
                controlId = controlId,
                nextVisible = !layoutOf(controlId).visible,
                toggleStickId = toggleStickId
            )
            setVisible(controlId, visibility.controlVisible)
            visibility.pairedControlId?.let { setVisible(it, visibility.pairedControlVisible) }
        }
    }

    private fun resetControl(controlId: String) {
        val default = defaultLayouts[controlId] ?: OverlayControlLayout()
        controlLayouts = controlLayouts + (controlId to default)
        host.onUpdateControlOffset(controlId, default.offset)
        host.onUpdateControlScale(controlId, default.scale)
        host.onUpdateControlWidthScale(controlId, default.widthScale)
        host.onUpdateControlOpacity(controlId, default.opacity)
        host.onUpdateControlCombo(controlId, default.secondaryActionId)
        host.onSetControlVisible(controlId, default.visible)
        if (isStick(controlId)) host.onSetStickSurfaceMode(controlId, default.surfaceOnly)
    }

    fun resetSelected() {
        val controlId = selectedId ?: return
        val custom = selectedCustomControl
        if (custom != null) {
            val defaults = CustomTouchControl()
            updateCustomControl(
                custom.copy(
                    positionX = defaults.positionX,
                    positionY = defaults.positionY,
                    widthDp = defaults.widthDp,
                    heightDp = defaults.heightDp,
                    opacity = defaults.opacity
                )
            )
            return
        }
        when (controlId) {
            ControlGroupDpad -> DpadControlIds.forEach(::resetControl)
            ControlGroupActions -> ActionControlIds.forEach(::resetControl)
            else -> resetControl(controlId)
        }
        // Keep the stick and its toggle D-pad face in sync after a full reset.
        if (controlId == toggleStickId || controlId == "dpad_toggle") resetControl("dpad_toggle")
    }

    fun resetEverything() = host.onResetLayout()

    // Custom buttons

    private fun updateCustomControls(transform: (CustomTouchControlLibrary) -> CustomTouchControlLibrary) {
        val updated = transform(customControls).sanitized()
        customControls = updated
        host.onCustomControlsChange(updated)
    }

    fun updateCustomControl(control: CustomTouchControl) =
        updateCustomControls { it.replacing(control.copy(updatedAtMillis = System.currentTimeMillis())) }

    fun moveCustomControl(id: String, x: Float, y: Float) {
        val current = customControl(id) ?: return
        customControls = customControls.replacing(current.copy(positionX = x, positionY = y))
    }

    fun commitCustomControl(id: String) {
        customControl(id)?.let(::updateCustomControl)
    }

    fun setCustomCombo(control: CustomTouchControl, actionId: String, secondaryActionId: String?) =
        updateCustomControl(
            control.copy(
                actionId = actionId,
                secondaryActionId = secondaryActionId?.takeUnless { it == actionId },
                label = if (control.content == CustomTouchControlContent.SYMBOL) {
                    CustomTouchControl.defaultLabelFor(actionId)
                } else {
                    control.label
                }
            )
        )

    fun createCustomControl(name: String, actionId: String, secondaryActionId: String?) {
        if (!canAddControl || actionId !in CustomTouchControl.ALLOWED_ACTION_IDS) return
        val now = System.currentTimeMillis()
        val created = appearance(controlShapeKindForAction(actionId)).applyTo(
            CustomTouchControl(
                id = UUID.randomUUID().toString(),
                name = name.take(CustomTouchControl.MAX_NAME_LENGTH),
                actionId = actionId,
                secondaryActionId = secondaryActionId
                    ?.takeIf { it in CustomTouchControl.ALLOWED_ACTION_IDS && it != actionId },
                label = CustomTouchControl.defaultLabelFor(actionId),
                positionX = 0.5f,
                positionY = 0.5f,
                createdAtMillis = now,
                updatedAtMillis = now
            )
        ).copy(usesVectorStyle = true)
        updateCustomControls { it.copy(controls = it.controls + created) }
        select(customControlSelectionId(created.id))
    }

    /** Copies the selected button, a standard one as a custom button that looks like it. */
    fun duplicateSelected(name: String) {
        if (!canDuplicateSelected) return
        val source = selectedCustomControl
        val copyName = name.take(CustomTouchControl.MAX_NAME_LENGTH)
        val duplicate = source?.duplicate(
            id = UUID.randomUUID().toString(),
            name = copyName,
            nowMillis = System.currentTimeMillis()
        ) ?: copyOfStandardControl(copyName) ?: return
        val index = source?.let { customControls.controls.indexOf(it) + 1 } ?: customControls.controls.size
        updateCustomControls { library ->
            library.copy(controls = library.controls.toMutableList().apply { add(index, duplicate) })
        }
        select(customControlSelectionId(duplicate.id))
    }

    private fun copyOfStandardControl(name: String): CustomTouchControl? {
        val controlId = selectedId ?: return null
        val actionId = overlayControlActionId(controlId) ?: return null
        val geometry = selectedGeometry ?: return null
        val now = System.currentTimeMillis()
        return appearance(controlShapeKindForControlId(controlId)).applyTo(
            CustomTouchControl(
                id = UUID.randomUUID().toString(),
                name = name,
                actionId = actionId,
                secondaryActionId = secondaryActionOf(controlId),
                label = CustomTouchControl.defaultLabelFor(actionId),
                positionX = (geometry.positionX + CustomTouchControl.DEFAULT_DUPLICATE_OFFSET)
                    .coerceIn(CustomTouchControl.MIN_POSITION, CustomTouchControl.MAX_POSITION),
                positionY = (geometry.positionY + CustomTouchControl.DEFAULT_DUPLICATE_OFFSET)
                    .coerceIn(CustomTouchControl.MIN_POSITION, CustomTouchControl.MAX_POSITION),
                widthDp = geometry.widthDp,
                heightDp = geometry.heightDp,
                createdAtMillis = now,
                updatedAtMillis = now
            )
        ).copy(usesVectorStyle = true)
    }

    fun deleteCustomControl(control: CustomTouchControl) {
        updateCustomControls { it.removing(control.id) }
        if (selectedId == customControlSelectionId(control.id)) select(null)
    }

    private fun appearance(kind: ControlShapeKind): ControlAppearance =
        editorControlAppearance(state.touchControlVisualStyle, kind, ControlsEditorColorScheme)

    // Undo, redo and saved layouts

    fun undo() {
        history.undo()?.let(::restore)
    }

    fun redo() {
        history.redo()?.let(::restore)
    }

    fun currentDocument(): TouchLayoutDocument =
        TouchLayoutDocument(name = "", controlLayouts = controlLayouts, customControls = customControls)

    fun apply(document: TouchLayoutDocument) {
        val snapshot = EditorLayoutSnapshot(document.controlLayouts, document.customControls.sanitized())
        history.push(snapshot)
        restore(snapshot)
    }

    private fun restore(snapshot: EditorLayoutSnapshot) {
        val restoreLayout = host.onRestoreLayout ?: return
        controlLayouts = snapshot.controlLayouts
        customControls = snapshot.customControls
        // A custom button that the restored layout does not have can no longer stay selected.
        selectedId?.toCustomControlIdOrNull()?.let { if (customControl(it) == null) select(null) }
        restoreLayout(snapshot.controlLayouts, snapshot.customControls)
    }
}

internal data class EditorControlGeometry(
    val positionX: Float,
    val positionY: Float,
    val widthDp: Int,
    val heightDp: Int
)

private fun CustomTouchControlLibrary.replacing(control: CustomTouchControl): CustomTouchControlLibrary =
    copy(controls = controls.map { if (it.id == control.id) control else it })

private fun CustomTouchControlLibrary.removing(controlId: String): CustomTouchControlLibrary =
    copy(controls = controls.filterNot { it.id == controlId })
