// SPDX-FileCopyrightText: 2026 EmuCore Team
// SPDX-License-Identifier: GPL-3.0-or-later

package com.sbro.emucorer.ui.common.helppreview

import android.graphics.Bitmap
import android.graphics.BitmapShader
import android.graphics.Canvas
import android.graphics.LinearGradient
import android.graphics.Paint
import android.graphics.Shader
import kotlin.math.cos
import kotlin.math.floor
import kotlin.math.roundToInt
import kotlin.math.sin
import kotlin.math.sqrt

/**
 * A tiny PlayStation-style 3D room for the geometry previews: a checker floor of a few large tiles, a wooden
 * crate turning in the middle, a stone pillar, a pane of glass and a floating gem, seen by a camera that
 * slowly sways. It draws the way the console did: polygons sorted back to front (no depth buffer), and
 * optionally with every vertex snapped to a coarse pixel grid ("wobble") and textures mapped without
 * perspective ("warping"), so each PGXP option can switch exactly one of those artefacts on or off.
 */
internal object Ps1World {
    /** What to get wrong this frame. Reset with [reset] before setting the fields a preview needs. */
    class Fx {
        /** Snap every vertex to the console's integer pixel grid. */
        var snap = false
        /** Snap only some of the crate's corners: tracking that failed for part of the model. */
        var snapSome = false
        /** Snap only the gem (moved by CPU code that geometry correction does not see). */
        var snapGem = false
        /** Snap only the far beacon, whose small coordinates lose the most precision. */
        var snapFar = false
        /** Perspective-correct texture mapping (subdivided); false maps each polygon affinely. */
        var perspective = true
        /** Draw the floor with vertex colours (a lamp's pool of light) instead of its texture. */
        var gouraud = false
        /** Interpolate those vertex colours in perspective. */
        var colorPerspective = true
        /** Small crate polygons drop out now and then. */
        var holes = false
        /** The painted floor marking fights with the floor under it. */
        var zFight = false
        /** The glass is drawn after the pillar in front of it, so it covers it. */
        var glassOnTop = false
        /** A corner of the crate now and then shoots off to a wrong position. */
        var spike = false
        /** A highlight ring around the spot the preview is about. */
        var focusX = -1f
        var focusY = -1f
        var focusColor = EmuKit.AMBER

        fun reset(): Fx {
            snap = false; snapSome = false; snapGem = false; snapFar = false
            perspective = true; gouraud = false; colorPerspective = true
            holes = false; zFight = false; glassOnTop = false; spike = false
            focusX = -1f; focusY = -1f; focusColor = EmuKit.AMBER
            return this
        }
    }

    val fx = Fx()

    // ------------------------------------------------------------------------------------------------
    // Camera.
    // ------------------------------------------------------------------------------------------------

    private var ex = 0f
    private var ey = 0f
    private var ez = 0f
    private var fx0 = 0f
    private var fy0 = 0f
    private var fz0 = 0f
    private var rx = 0f
    private var rz = 0f
    private var ux = 0f
    private var uy = 0f
    private var uz = 0f
    private var focal = 0f
    private var cx = 0f
    private var cy = 0f
    private var snapStep = 1f

    private fun camera(w: Float, h: Float, t: Float) {
        val a = 0.32f * sin(t * 0.45f)
        val r = 6.4f
        ex = sin(a) * r
        ey = 2.0f + 0.15f * sin(t * 0.31f)
        ez = cos(a) * r
        var dx = -ex
        var dy = 0.55f - ey
        var dz = -ez
        val dl = sqrt(dx * dx + dy * dy + dz * dz)
        dx /= dl; dy /= dl; dz /= dl
        fx0 = dx; fy0 = dy; fz0 = dz
        // right = forward × up(0,1,0) → (−dz, 0, dx) normalised.
        val rl = sqrt(dz * dz + dx * dx)
        rx = -dz / rl; rz = dx / rl
        // up = right × forward.
        ux = -rz * dy
        uy = rz * dx - rx * dz
        uz = rx * dy
        focal = h * 1.05f
        cx = w / 2f
        cy = h * 0.5f
        // The console drew at 320 × 240; a grid of about 1/100 of the picture height keeps the wobble readable.
        snapStep = h / 80f
    }

    /** Projects (x, y, z) into [px]/[py]/[pz] at [i]; returns false when behind the camera. */
    private fun project(x: Float, y: Float, z: Float, i: Int, snap: Boolean): Boolean {
        val dx = x - ex
        val dy = y - ey
        val dz = z - ez
        val vz = dx * fx0 + dy * fy0 + dz * fz0
        if (vz < 0.2f) return false
        val vx = dx * rx + dz * rz
        val vy = dx * ux + dy * uy + dz * uz
        var sx = cx + vx / vz * focal
        var sy = cy - vy / vz * focal
        if (snap) {
            sx = (sx / snapStep).roundToInt() * snapStep
            sy = (sy / snapStep).roundToInt() * snapStep
        }
        px[i] = sx
        py[i] = sy
        pz[i] = vz
        return true
    }

    private val px = FloatArray(64)
    private val py = FloatArray(64)
    private val pz = FloatArray(64)

    // ------------------------------------------------------------------------------------------------
    // Textures.
    // ------------------------------------------------------------------------------------------------

    private const val TEX = 64
    private var floorTex: Bitmap? = null
    private var crateTex: Array<Bitmap>? = null
    private var stoneTex: Array<Bitmap>? = null
    private var floorShader: BitmapShader? = null
    private var crateShaders: Array<BitmapShader>? = null
    private var stoneShaders: Array<BitmapShader>? = null

    private fun shade(color: Int, k: Float): Int {
        val r = (((color shr 16) and 0xFF) * k).toInt().coerceIn(0, 255)
        val g = (((color shr 8) and 0xFF) * k).toInt().coerceIn(0, 255)
        val b = ((color and 0xFF) * k).toInt().coerceIn(0, 255)
        return (0xFF shl 24) or (r shl 16) or (g shl 8) or b
    }

    private fun buildTextures() {
        if (floorTex != null) return
        val fp = IntArray(TEX * TEX)
        for (y in 0 until TEX) for (x in 0 until TEX) {
            val cell = ((x / 16) + (y / 16)) and 1
            val base = if (cell == 0) 0xFF2F6F73.toInt() else 0xFFD9CFB4.toInt()
            // Grout lines and a little speckle so warping is easy to see.
            val grout = x % 16 == 0 || y % 16 == 0
            val speck = ((x * 73 + y * 151) % 17) == 0
            fp[y * TEX + x] = when {
                grout -> 0xFF1B2A33.toInt()
                speck -> shade(base, 0.86f)
                else -> base
            }
        }
        floorTex = Bitmap.createBitmap(fp, TEX, TEX, Bitmap.Config.ARGB_8888)
        val levels = floatArrayOf(1f, 0.82f, 0.64f, 0.48f)
        crateTex = Array(levels.size) { li ->
            val cp = IntArray(TEX * TEX)
            for (y in 0 until TEX) for (x in 0 until TEX) {
                val frame = x < 7 || y < 7 || x >= TEX - 7 || y >= TEX - 7
                val diag = kotlin.math.abs(x - y) < 5 && !frame
                val plank = (y / 10) % 2 == 0
                val base = when {
                    frame || diag -> 0xFF8A5A2E.toInt()
                    plank -> 0xFFC98F52.toInt()
                    else -> 0xFFBA8247.toInt()
                }
                val nail = frame && (x in 2..4 || x in TEX - 5..TEX - 3) && (y in 2..4 || y in TEX - 5..TEX - 3)
                cp[y * TEX + x] = shade(if (nail) 0xFFE8E2D0.toInt() else base, levels[li])
            }
            Bitmap.createBitmap(cp, TEX, TEX, Bitmap.Config.ARGB_8888)
        }
        stoneTex = Array(levels.size) { li ->
            val sp = IntArray(TEX * TEX)
            for (y in 0 until TEX) for (x in 0 until TEX) {
                val row = y / 16
                val off = if (row % 2 == 0) 0 else 16
                val joint = y % 16 == 0 || (x + off) % 32 == 0
                val n = ((x * 31 + y * 57) % 13) / 13f
                val base = if (joint) 0xFF4D5560.toInt() else MiniScene.mix(0xFF8E96A3.toInt(), 0xFF7A828F.toInt(), n)
                sp[y * TEX + x] = shade(base, levels[li])
            }
            Bitmap.createBitmap(sp, TEX, TEX, Bitmap.Config.ARGB_8888)
        }
        floorShader = BitmapShader(floorTex!!, Shader.TileMode.REPEAT, Shader.TileMode.REPEAT)
        crateShaders = Array(levels.size) { BitmapShader(crateTex!![it], Shader.TileMode.CLAMP, Shader.TileMode.CLAMP) }
        stoneShaders = Array(levels.size) { BitmapShader(stoneTex!![it], Shader.TileMode.REPEAT, Shader.TileMode.REPEAT) }
    }

    // ------------------------------------------------------------------------------------------------
    // Drawing primitives.
    // ------------------------------------------------------------------------------------------------

    private val texPaint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val colPaint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val flat = Paint(Paint.ANTI_ALIAS_FLAG)
    private const val SUB = 6
    private val verts = FloatArray((SUB + 1) * (SUB + 1) * 2)
    private val texs = FloatArray((SUB + 1) * (SUB + 1) * 2)
    private val cols = IntArray((SUB + 1) * (SUB + 1))
    private val idx = ShortArray(SUB * SUB * 6)
    private val quad = FloatArray(12)
    private val quadCol = IntArray(4)

    /**
     * A textured quad with corners (x0,y0,z0)…(x3,y3,z3) in order around it and texture repeats [rep].
     * [persp] subdivides it so the texture follows perspective; otherwise it is two affine triangles.
     */
    private fun texQuad(
        c: Canvas, shader: BitmapShader?, rep: Float, persp: Boolean, snap: Boolean,
        colors: IntArray? = null, alpha: Int = 255, halfOnly: Boolean = false
    ): Boolean {
        val n = if (persp && !halfOnly) SUB else 1
        var k = 0
        for (j in 0..n) {
            val v = j / n.toFloat()
            for (i in 0..n) {
                val s = i / n.toFloat()
                // Bilinear position on the quad: 0 → 1 along the first edge, 3 → 2 along the opposite one.
                val ax = quad[0] + (quad[3] - quad[0]) * s
                val ay = quad[1] + (quad[4] - quad[1]) * s
                val az = quad[2] + (quad[5] - quad[2]) * s
                val bx = quad[9] + (quad[6] - quad[9]) * s
                val by = quad[10] + (quad[7] - quad[10]) * s
                val bz = quad[11] + (quad[8] - quad[11]) * s
                if (!project(ax + (bx - ax) * v, ay + (by - ay) * v, az + (bz - az) * v, 0, snap)) return false
                verts[k * 2] = px[0]
                verts[k * 2 + 1] = py[0]
                texs[k * 2] = s * TEX * rep
                texs[k * 2 + 1] = v * TEX * rep
                if (colors != null) {
                    val top = MiniScene.mix(colors[0], colors[1], s)
                    val bottom = MiniScene.mix(colors[3], colors[2], s)
                    cols[k] = (alpha shl 24) or (MiniScene.mix(top, bottom, v) and 0xFFFFFF)
                }
                k++
            }
        }
        var m = 0
        for (j in 0 until n) for (i in 0 until n) {
            val a = (j * (n + 1) + i).toShort()
            val b = (j * (n + 1) + i + 1).toShort()
            val d = ((j + 1) * (n + 1) + i).toShort()
            val e = ((j + 1) * (n + 1) + i + 1).toShort()
            idx[m++] = a; idx[m++] = b; idx[m++] = e
            idx[m++] = a; idx[m++] = e; idx[m++] = d
        }
        // A polygon that lost one of its triangles: the hole culling leaves.
        if (halfOnly) m = 3
        val paint = if (shader != null) texPaint.also { it.shader = shader; it.alpha = alpha } else colPaint
        c.drawVertices(
            Canvas.VertexMode.TRIANGLES, k * 2, verts, 0,
            if (shader != null) texs else null, 0,
            if (colors != null) cols else null, 0,
            idx, 0, m, paint
        )
        return true
    }

    private fun setQuad(
        x0: Float, y0: Float, z0: Float, x1: Float, y1: Float, z1: Float,
        x2: Float, y2: Float, z2: Float, x3: Float, y3: Float, z3: Float
    ) {
        quad[0] = x0; quad[1] = y0; quad[2] = z0
        quad[3] = x1; quad[4] = y1; quad[5] = z1
        quad[6] = x2; quad[7] = y2; quad[8] = z2
        quad[9] = x3; quad[10] = y3; quad[11] = z3
    }

    // ------------------------------------------------------------------------------------------------
    // Objects: the crate's corners are kept so a failed vertex can be shown on it.
    // ------------------------------------------------------------------------------------------------

    private val crate = FloatArray(8 * 3)
    private val CUBE_FACES = intArrayOf(
        0, 1, 2, 3, // front  (z+)
        5, 4, 7, 6, // back   (z−)
        4, 0, 3, 7, // left   (x−)
        1, 5, 6, 2, // right  (x+)
        3, 2, 6, 7, // top    (y+)
    )

    private fun box(out: FloatArray, cxw: Float, bottom: Float, czw: Float, half: Float, height: Float, turn: Float) {
        val cs = cos(turn)
        val sn = sin(turn)
        for (i in 0 until 8) {
            val lx = if (i == 1 || i == 2 || i == 5 || i == 6) half else -half
            val lz = if (i < 4) half else -half
            val ly = if (i == 2 || i == 3 || i == 6 || i == 7) height else 0f
            out[i * 3] = cxw + lx * cs - lz * sn
            out[i * 3 + 1] = bottom + ly
            out[i * 3 + 2] = czw + lx * sn + lz * cs
        }
    }

    /** Average view depth of a box face, for back-to-front sorting. */
    private fun faceDepth(v: FloatArray, f: Int): Float {
        var s = 0f
        for (k in 0 until 4) {
            val i = CUBE_FACES[f * 4 + k]
            val dx = v[i * 3] - ex
            val dy = v[i * 3 + 1] - ey
            val dz = v[i * 3 + 2] - ez
            s += dx * fx0 + dy * fy0 + dz * fz0
        }
        return s / 4f
    }

    /** Whether the face looks towards the camera (its normal points back at the eye). */
    private fun facing(v: FloatArray, f: Int): Boolean {
        val a = CUBE_FACES[f * 4]
        val b = CUBE_FACES[f * 4 + 1]
        val d = CUBE_FACES[f * 4 + 3]
        val e1x = v[b * 3] - v[a * 3]
        val e1y = v[b * 3 + 1] - v[a * 3 + 1]
        val e1z = v[b * 3 + 2] - v[a * 3 + 2]
        val e2x = v[d * 3] - v[a * 3]
        val e2y = v[d * 3 + 1] - v[a * 3 + 1]
        val e2z = v[d * 3 + 2] - v[a * 3 + 2]
        val nx = e1y * e2z - e1z * e2y
        val ny = e1z * e2x - e1x * e2z
        val nz = e1x * e2y - e1y * e2x
        return nx * (ex - v[a * 3]) + ny * (ey - v[a * 3 + 1]) + nz * (ez - v[a * 3 + 2]) > 0f
    }

    /** Light level 0..3 for a face from its normal (a lamp up and to the left). */
    private fun faceLevel(v: FloatArray, f: Int): Int {
        val a = CUBE_FACES[f * 4]
        val b = CUBE_FACES[f * 4 + 1]
        val d = CUBE_FACES[f * 4 + 3]
        val e1x = v[b * 3] - v[a * 3]
        val e1y = v[b * 3 + 1] - v[a * 3 + 1]
        val e1z = v[b * 3 + 2] - v[a * 3 + 2]
        val e2x = v[d * 3] - v[a * 3]
        val e2y = v[d * 3 + 1] - v[a * 3 + 1]
        val e2z = v[d * 3 + 2] - v[a * 3 + 2]
        var nx = e1y * e2z - e1z * e2y
        var ny = e1z * e2x - e1x * e2z
        var nz = e1x * e2y - e1y * e2x
        val l = sqrt(nx * nx + ny * ny + nz * nz)
        nx /= l; ny /= l; nz /= l
        val lit = (-0.45f * nx + 0.75f * ny + 0.5f * nz).coerceIn(0f, 1f)
        return (3 - (lit * 3.4f).toInt()).coerceIn(0, 3)
    }

    private val order = IntArray(5)
    private val depth = FloatArray(5)

    private fun drawBox(c: Canvas, v: FloatArray, shaders: Array<BitmapShader>, persp: Boolean, snapAll: Boolean, partial: Boolean, holes: Int, spikeCorner: Int, spikeAmount: Float) {
        var n = 0
        for (f in 0 until 5) if (facing(v, f)) { order[n] = f; depth[n] = faceDepth(v, f); n++ }
        // Far faces first.
        for (i in 1 until n) {
            var j = i
            while (j > 0 && depth[j] > depth[j - 1]) {
                val td = depth[j]; depth[j] = depth[j - 1]; depth[j - 1] = td
                val to = order[j]; order[j] = order[j - 1]; order[j - 1] = to
                j--
            }
        }
        for (oi in 0 until n) {
            val f = order[oi]
            val i0 = CUBE_FACES[f * 4]
            val i1 = CUBE_FACES[f * 4 + 1]
            val i2 = CUBE_FACES[f * 4 + 2]
            val i3 = CUBE_FACES[f * 4 + 3]
            setQuad(
                v[i0 * 3], v[i0 * 3 + 1], v[i0 * 3 + 2], v[i1 * 3], v[i1 * 3 + 1], v[i1 * 3 + 2],
                v[i2 * 3], v[i2 * 3 + 1], v[i2 * 3 + 2], v[i3 * 3], v[i3 * 3 + 1], v[i3 * 3 + 2]
            )
            if (spikeCorner >= 0) {
                for (k in 0 until 4) {
                    if (CUBE_FACES[f * 4 + k] == spikeCorner) {
                        quad[k * 3] += spikeAmount
                        quad[k * 3 + 1] += spikeAmount * 1.6f
                    }
                }
            }
            val shader = shaders[faceLevel(v, f)]
            if (partial) {
                // Only the corners whose tracking failed snap: draw the quad corner by corner.
                partialQuad(c, shader, f)
            } else {
                // [holes] counts from the nearest face, so the gap is always on a side in view.
                texQuad(c, shader, 1f, persp, snapAll, halfOnly = n - 1 - oi == holes)
            }
        }
    }

    /** A quad where corners 0 and 2 of every face are snapped and the others are precise. */
    private fun partialQuad(c: Canvas, shader: BitmapShader, f: Int) {
        var k = 0
        for (corner in 0 until 4) {
            val ci = CUBE_FACES[f * 4 + corner]
            val snap = ci == 2 || ci == 4 || ci == 7
            if (!project(quad[corner * 3], quad[corner * 3 + 1], quad[corner * 3 + 2], 0, snap)) return
            verts[k * 2] = px[0]
            verts[k * 2 + 1] = py[0]
            k++
        }
        // Corner order 0 1 2 3 → texture corners.
        texs[0] = 0f; texs[1] = 0f
        texs[2] = TEX.toFloat(); texs[3] = 0f
        texs[4] = TEX.toFloat(); texs[5] = TEX.toFloat()
        texs[6] = 0f; texs[7] = TEX.toFloat()
        idx[0] = 0; idx[1] = 1; idx[2] = 2; idx[3] = 0; idx[4] = 2; idx[5] = 3
        texPaint.shader = shader
        texPaint.alpha = 255
        c.drawVertices(Canvas.VertexMode.TRIANGLES, 8, verts, 0, texs, 0, null, 0, idx, 0, 6, texPaint)
    }

    // ------------------------------------------------------------------------------------------------
    // The frame.
    // ------------------------------------------------------------------------------------------------

    private var skyShader: Shader? = null
    private var skyKey = 0L
    private val pillar = FloatArray(8 * 3)
    private val far = FloatArray(8 * 3)
    private val tile = 4f

    /** Pool-of-light colours for the vertex-coloured floor, by tile corner. */
    private fun lampColor(x: Float, z: Float): Int {
        // The lamp sits on a floor vertex, where linear shading across big triangles shows the most.
        val d = sqrt((x + 2f) * (x + 2f) + z * z)
        val k = (1f - d / 4.6f).coerceIn(0f, 1f)
        return MiniScene.mix(0xFF16313A.toInt(), 0xFFFFD58A.toInt(), k * k)
    }

    fun draw(c: Canvas, w: Float, h: Float, t: Float, f: Fx = fx) {
        buildTextures()
        camera(w, h, t)
        // Sky and horizon glow.
        val key = (w.toLong() shl 32) or h.toLong()
        if (skyShader == null || skyKey != key) {
            skyKey = key
            skyShader = LinearGradient(
                0f, 0f, 0f, h * 0.55f,
                intArrayOf(MiniScene.SKY_TOP, MiniScene.SKY_MID, MiniScene.SKY_LOW), floatArrayOf(0f, 0.6f, 1f),
                Shader.TileMode.CLAMP
            )
        }
        flat.shader = skyShader
        c.drawRect(0f, 0f, w, h, flat)
        flat.shader = null
        // Dark ground from the horizon down, so the floor never ends against the sky.
        val hl = sqrt(fx0 * fx0 + fz0 * fz0)
        val hvz = (fx0 * fx0 + fz0 * fz0) / hl
        val hvy = (fx0 * ux + fz0 * uz) / hl
        val horizonY = cy - hvy / hvz * focal
        flat.color = 0xFF16222B.toInt()
        c.drawRect(0f, horizonY, w, h, flat)

        // Far beacon on the horizon: a thin stone tower.
        box(far, 0.4f, 0f, -14f, 0.35f, 4.2f, 0.3f)
        drawBox(c, far, stoneShaders!!, true, f.snap || f.snapFar, false, -1, -1, 0f)

        // Floor: 3 × 3 large tiles (the larger a polygon, the more affine mapping bends it), far to near.
        for (row in 0 until 3) {
            val z0 = -8f + row * tile
            for (col in 0 until 3) {
                val x0 = -6f + col * tile
                setQuad(x0, 0f, z0, x0 + tile, 0f, z0, x0 + tile, 0f, z0 + tile, x0, 0f, z0 + tile)
                if (f.gouraud) {
                    quadCol[0] = lampColor(x0, z0)
                    quadCol[1] = lampColor(x0 + tile, z0)
                    quadCol[2] = lampColor(x0 + tile, z0 + tile)
                    quadCol[3] = lampColor(x0, z0 + tile)
                    texQuad(c, null, 1f, f.colorPerspective, f.snap, quadCol)
                } else {
                    texQuad(c, floorShader, 2f, f.perspective, f.snap)
                }
            }
        }
        // A painted marking on the floor; with z-fighting it blinks in and out against the tile below.
        val showMark = !f.zFight || sin(t * 23f) + 0.4f * sin(t * 61f) > 0f
        if (showMark) {
            setQuad(-1.6f, 0f, 0.6f, -0.3f, 0f, 0.6f, -0.3f, 0f, 2.6f, -1.6f, 0f, 2.6f)
            quadCol[0] = 0xFFFFC94D.toInt(); quadCol[1] = 0xFFFFC94D.toInt()
            quadCol[2] = 0xFFFFB02E.toInt(); quadCol[3] = 0xFFFFB02E.toInt()
            texQuad(c, null, 1f, true, f.snap, quadCol, 235)
        }

        // Crate.
        box(crate, 0.4f, 0f, 0f, 0.85f, 1.7f, t * 0.55f)
        val hole = if (f.holes) {
            val s = floor(t * 7f).toInt()
            if (EmuKit.hash(s) < 0.75f) (s % 2) else -1
        } else -1
        val spiking = f.spike && (t % 2.4f) in 1.1f..1.55f
        drawBox(c, crate, crateShaders!!, f.perspective, f.snap, f.snapSome, hole, if (spiking) 6 else -1, if (spiking) 1.6f else 0f)

        // Pillar and glass, sorted by the scene: the glass stands behind the pillar.
        box(pillar, -2.4f, 0f, 1.9f, 0.4f, 2.6f, 0.2f)
        if (!f.glassOnTop) drawGlass(c, f.snap)
        drawBox(c, pillar, stoneShaders!!, f.perspective, f.snap, false, -1, -1, 0f)
        if (f.glassOnTop) drawGlass(c, f.snap)

        // Gem: an octahedron bobbing above the floor, moved by game code.
        val gx = 2.3f
        val gy = 1.45f + 0.18f * sin(t * 1.7f)
        val gz = 0.9f
        drawGem(c, gx, gy, gz, t * 1.3f, f.snap || f.snapGem)

        if (f.focusX >= 0f) {
            EmuKit.stroke.color = EmuKit.alpha(f.focusColor, 0.55f + 0.35f * sin(t * 4f))
            EmuKit.stroke.strokeWidth = h * 0.008f
            c.drawCircle(f.focusX * w, f.focusY * h, h * 0.17f, EmuKit.stroke)
        }
    }

    private fun drawGlass(c: Canvas, snap: Boolean) {
        setQuad(-3.6f, 0.1f, 0.6f, -1.2f, 0.1f, 0.6f, -1.2f, 2.0f, 0.6f, -3.6f, 2.0f, 0.6f)
        quadCol[0] = 0xFF7FE3F0.toInt(); quadCol[1] = 0xFF7FE3F0.toInt()
        quadCol[2] = 0xFFC8F6FF.toInt(); quadCol[3] = 0xFFC8F6FF.toInt()
        texQuad(c, null, 1f, true, snap, quadCol, 120)
    }

    private val gemColors = intArrayOf(0xFF4FE3C1.toInt(), 0xFF2AA88F.toInt(), 0xFF8FF5DD.toInt(), 0xFF1F7F6E.toInt())

    private fun drawGem(c: Canvas, gx: Float, gy: Float, gz: Float, turn: Float, snap: Boolean) {
        val r = 0.42f
        val hgt = 0.62f
        // Four ring points and two tips.
        for (k in 0 until 4) {
            val a = turn + k * 1.5708f
            if (!project(gx + cos(a) * r, gy, gz + sin(a) * r, k + 1, snap)) return
        }
        if (!project(gx, gy + hgt, gz, 0, snap)) return
        if (!project(gx, gy - hgt, gz, 5, snap)) return
        for (k in 0 until 4) {
            val a = k + 1
            val b = (k + 1) % 4 + 1
            for (tip in 0..5 step 5) {
                EmuKit.path.reset()
                EmuKit.path.moveTo(px[tip], py[tip])
                EmuKit.path.lineTo(px[a], py[a])
                EmuKit.path.lineTo(px[b], py[b])
                EmuKit.path.close()
                flat.color = if (tip == 0) gemColors[k] else MiniScene.mix(gemColors[k], 0xFF0B1A22.toInt(), 0.35f)
                c.drawPath(EmuKit.path, flat)
            }
        }
    }

    /** Where a world point lands on screen, as fractions of the picture (for highlight rings). */
    fun screenOf(w: Float, h: Float, t: Float, x: Float, y: Float, z: Float, out: FloatArray) {
        camera(w, h, t)
        if (project(x, y, z, 63, false)) {
            out[0] = px[63] / w
            out[1] = py[63] / h
        } else {
            out[0] = -1f; out[1] = -1f
        }
    }
}
