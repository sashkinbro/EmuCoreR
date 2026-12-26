// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.common.helppreview

import com.sbro.emucorer.R
import com.sbro.emucorer.ui.common.helppreview.EmuKit.AMBER
import com.sbro.emucorer.ui.common.helppreview.EmuKit.TEAL

// Geometry correction (PGXP) previews, all drawn in the same little room ([Ps1World]) so the only thing
// that changes between the two sides is the artefact the option is about.

private val ringPos = FloatArray(2)

/** The room with [setup] applied to its effects; [focus] puts a ring around a world point. */
private fun room(setup: (Ps1World.Fx, Boolean) -> Unit, focus: FloatArray? = null) = PreviewDrawer { c, w, h, t, after, _, _ ->
    val f = Ps1World.fx.reset()
    setup(f, after)
    if (focus != null) {
        Ps1World.screenOf(w, h, t, focus[0], focus[1], focus[2], ringPos)
        f.focusX = ringPos[0]
        f.focusY = ringPos[1]
        f.focusColor = if (after) TEAL else AMBER
    }
    Ps1World.draw(c, w, h, t, f)
}

private fun geometry(setup: (Ps1World.Fx, Boolean) -> Unit, focus: FloatArray? = null) =
    CustomPreview(room(setup, focus), layout = PreviewLayout.SideBySide, labels = HELP_OFF_ON)

internal val HELP_OFF_ON = R.string.help_preview_off to R.string.help_preview_on

/** Geometry correction: without it every corner sits on the coarse pixel grid and the room wobbles. */
internal val pgxpEnablePreview = geometry({ f, after -> f.snap = !after })

/** Culling correction: without it small polygons drop out now and then and leave holes. */
internal val pgxpCullingPreview = geometry({ f, after -> f.holes = !after }, floatArrayOf(0.4f, 0.9f, 0f))

/** Perspective-correct textures: without it the floor tiles and the crate bend along their diagonals. */
internal val pgxpTexturePreview = geometry({ f, after -> f.perspective = after })

/** Perspective-correct colours: the lamp's pool of light skews along each tile's diagonal without it. */
internal val pgxpColorPreview = geometry({ f, after -> f.gouraud = true; f.colorPerspective = after })

/** Depth buffer: without it the marking on the floor flickers in and out against the tile under it. */
internal val pgxpDepthBufferPreview = geometry({ f, after -> f.zFight = !after }, floatArrayOf(-0.95f, 0f, 1.6f))

/** Depth test for transparent polygons: without it the glass is drawn over the pillar standing in front. */
internal val pgxpTransparentDepthPreview = geometry({ f, after -> f.glassOnTop = !after }, floatArrayOf(-2.4f, 1.2f, 1.9f))

/** Vertex cache: when tracking fails for some corners, those fall back to the grid and the crate warps. */
internal val pgxpVertexCachePreview = geometry({ f, after -> f.snapSome = !after }, floatArrayOf(0.4f, 0.9f, 0f))

/** CPU mode: the gem is moved by game code; only with CPU tracking does it stop wobbling too. */
internal val pgxpCpuPreview = geometry({ f, after -> f.snapGem = !after }, floatArrayOf(2.3f, 1.45f, 0.9f))

/** Preserve projection precision: the far tower keeps shaking without the extra precision. */
internal val pgxpPreserveProjPreview = geometry({ f, after -> f.snapFar = !after }, floatArrayOf(0.4f, 2.1f, -14f))

/** Tolerance: with none, a corner whose tracked position went wrong shoots off; a tolerance rejects it. */
internal val pgxpTolerancePreview = CustomPreview(
    room({ f, after -> f.spike = !after }, floatArrayOf(0.4f, 1.1f, 0f)),
    layout = PreviewLayout.SideBySide,
    labels = R.string.ecr_core_choice_none to R.string.ecr_core_choice_1_0_pixels
)

/**
 * Depth clear threshold: set too low, the depth buffer is wiped in the middle of the scene and the floor
 * marking starts flickering again; the default keeps it steady.
 */
internal val pgxpDepthClearPreview = CustomPreview(
    room({ f, after -> f.zFight = !after }, floatArrayOf(-0.95f, 0f, 1.6f)),
    layout = PreviewLayout.SideBySide,
    labelText = previewTexts("50", "300")
)
