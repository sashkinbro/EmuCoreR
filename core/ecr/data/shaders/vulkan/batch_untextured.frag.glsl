// Pre-baked Vulkan source template for the UNTEXTURED slice of
// GPU_HW_ShaderGen::GenerateBatchFragmentShader (texture_mode ==
// GPUTextureMode::Disabled). The textured slice is several times
// larger and will land in subsequent patches, one or two texture
// filter values at a time; this template only emits SPIR-V valid for
// pipelines whose lookup_mode is Disabled (the renderer's untextured
// path - solid-shaded polygons, no VRAM sampling).
//
// Structural axes for the untextured batch FS:
//
//   - Input interpolation qualifier on v_col0. None / centroid /
//     sample, matching the batch VS pair this FS is bound with. (3
//     variants.)
//   - Dual-source color output. With dual-source-blend hardware the
//     transparency=TransparentAndOpaque or =OnlyTransparent render
//     modes also write a second colour value at location 0 index 1
//     that drives SRC1_COLOR / SRC1_ALPHA in the blend equation. The
//     output declaration count is structural - the pipeline blend
//     state references location-0-index-1 or it does not. (2 variants.)
//
//   - With or without the depth (NO_DEPTH). (2 variants.)
//
// Total untextured structural blobs: 3 x 2 x 2 = 12.
//
// NO_DEPTH: for the time in which nothing needs the depth buffer, so
// most games all the time. A shader that writes the depth can't be
// drawn as early and in as few steps by tiled GPUs.
//
// PGXP_DEPTH used to be an axis (writes gl_FragDepth or omits
// it) but has been collapsed to a runtime branch on the u_pgxp_depth
// cbuffer scalar - without NO_DEPTH gl_FragDepth is always written, with the
// expression chosen at runtime. Brings the untextured cube into
// parity with the other 4 FS templates after their parallel
// collapses.
//
// Per-call and per-session knobs that DO NOT affect SPIR-V structure
// collapse into specialisation constants on every blob:
//
//   constant_id =   0  RESOLUTION_SCALE             (uint)
//   constant_id = 103  DITHERING                    (bool)
//   constant_id = 104  INTERLACING                  (bool)
//   constant_id = 105  DITHERING_SCALED             (bool)
//   constant_id = 106  TRUE_COLOR                   (bool)
//
// TRANSPARENCY used to live as 3 spec consts at constant_id =
// 100/101/102 (TRANSPARENCY, TRANSPARENCY_ONLY_OPAQUE,
// TRANSPARENCY_ONLY_TRANSPARENT) encoding the 4-value
// BatchRenderMode enum. They have been collapsed to a runtime
// branch on the u_render_mode cbuffer scalar (offset 60 - the
// former u_pad2 slot). The C++ side re-uploads the UBO between
// two-pass DrawIndexed calls so each draw sees its matching
// u_render_mode value (see gpu_hw.cpp FlushRender). Mirrors the
// prior cbuffer-routing arc (DITHERING / INTERLACING / UV_LIMITS
// / PGXP_DEPTH).
//
// Bindings: pipeline layout m_batch_pipeline_layout. The dynamic UBO
// at set=0 binding=0 supplies the BatchUBOData fields read here
// (u_src_alpha_factor, u_dst_alpha_factor, u_interlaced_displayed_field,
// u_set_mask_while_drawing, u_render_mode). u_texture_window_* are
// present in the UBO but unused in the untextured path.

#version 450 core

// ---- Specialisation constants --------------------------------------
layout(constant_id =   0) const uint RESOLUTION_SCALE              = 1u;
layout(constant_id = 103) const bool DITHERING                     = false;
layout(constant_id = 104) const bool INTERLACING                   = false;
layout(constant_id = 105) const bool DITHERING_SCALED              = false;
layout(constant_id = 106) const bool TRUE_COLOR                    = false;

// ---- Interpolation qualifier macros (structural) -------------------
#if defined(INTERP_SAMPLE)
#  define INTERP sample
#elif defined(INTERP_CENTROID)
#  define INTERP centroid
#else
#  define INTERP
#endif

// ---- Batch UBO -----------------------------------------------------
// Layout matches WriteBatchUniformBuffer in the shadergen. Field order
// is significant: the C++ side packs in this exact order. u_pgxp_depth
// at offset 52 is read at runtime to decide the gl_FragDepth write
// expression; the explicit layout(offset=52) skips past the spec-
// const-handled fields between offset 32 and 51 (u_resolution_scale,
// u_true_color, u_scaled_dithering, u_dithering, u_interlacing).
layout(std140, set = 0, binding = 0) uniform BatchUBOData {
  uvec2 u_texture_window_and;
  uvec2 u_texture_window_or;
  float u_src_alpha_factor;
  float u_dst_alpha_factor;
  uint  u_interlaced_displayed_field;
  bool  u_set_mask_while_drawing;
  layout(offset = 52) uint u_pgxp_depth;
  layout(offset = 60) uint u_render_mode;
  layout(offset = 68) uint u_pgxp_interpolation;
};

// ---- Inputs from the batch VS --------------------------------------
layout(location = 0) in VertexData {
  INTERP vec4 v_col0;
};

// ---- Outputs (DUAL_SOURCE axis) ------------------------------------
layout(location = 0, index = 0) out vec4 o_col0;
#if defined(DUAL_SOURCE)
layout(location = 0, index = 1) out vec4 o_col1;
#endif

// PGXP_DEPTH axis collapsed: gl_FragDepth is now always written, with
// a runtime branch on u_pgxp_depth at the write site below choosing
// between v_pos.z pass-through (PGXP mode) and oalpha * v_pos.z (mask-
// bit encoding for legacy non-PGXP depth use).

// ---- Dithering ------------------------------------------------------
// The console's 4x4 matrix, the same as DITHER_MATRIX in core/types.h: the bits of x ^ y and y, interleaved.
//   -4  0 -3  1
//    2 -2  3 -1
//   -3  1 -4  0
//    3 -1  2 -2
// Colours are whole numbers in floats up to the end: they stay exact, and mobile GPUs are faster with them.
float GetDitherOffset()
{
  uvec2 at = uvec2(gl_FragCoord.xy);
  if (!DITHERING_SCALED)
    at /= RESOLUTION_SCALE;
  uint t = at.x ^ at.y;
  return float(((t & 1u) << 2) | ((at.y & 1u) << 1) | ((t >> 1) & 1u)) - 4.0;
}

// 8 bits a channel to what is written: 5 or 8 bits.
vec3 FinishColor(vec3 color)
{
  if (DITHERING)
    color += GetDitherOffset();
  return TRUE_COLOR ? clamp(color, 0.0, 255.0) : clamp(floor(color * 0.125), 0.0, 31.0);
}

// The colour of a vertex is a whole number after the interpolation too, but the division leaves it a bit above or
// below, and each driver differently. Without this a colour could come out one less than it is.
const float COLOR_ROUNDING = 1.0 / 128.0;

void main()
{
  float affine_scale = 1.0 / v_col0.a;
  float color_scale = ((u_pgxp_interpolation & 2u) != 0u) ? 1.0 : affine_scale;
  vec3 vertcol = trunc((v_col0.rgb * color_scale) * 255.0 + COLOR_ROUNDING);

  // INTERLACING discard (untextured can still hit a field-strobed draw).
  // fixYCoord on Vulkan is the identity function so we use gl_FragCoord.y
  // directly.
  if (INTERLACING)
  {
    if ((uint(gl_FragCoord.y) & 1u) == u_interlaced_displayed_field)
      discard;
  }

  // Untextured fragment: all pixels are semitransparent by convention, and the colour is that of the vertices.
  vec3 color = FinishColor(vertcol);

  // Mask bit: untextured polygons clear the mask bit unless the
  // 'set mask while drawing' command bit is set.
  float oalpha = float(u_set_mask_while_drawing);

  // Premultiply alpha so the colour output can carry the mask in alpha.
  float dst_alpha_factor = 0.0;
  if (u_render_mode != 0u)
  {
    color *= u_src_alpha_factor;
    if (!TRUE_COLOR)
      color = floor(color);
    dst_alpha_factor = u_dst_alpha_factor;
  }
  color /= TRUE_COLOR ? 255.0 : 31.0;

  // Output. With dual-source blending o_col1 carries the destination
  // alpha factor; without, only o_col0 is written. The matching
  // pipeline blend state references SRC1_* or it does not, set by
  // GetBatchPipeline on the C++ side.
  o_col0 = vec4(color, oalpha);
#if defined(DUAL_SOURCE)
  o_col1 = vec4(0.0, 0.0, 0.0, dst_alpha_factor);
#endif

  // Untextured + transparency-only-opaque should never produce
  // visible pixels - the original discards them after the colour
  // output. This branch should be unreachable for untextured (the
  // shadergen documents it as "We shouldn't be rendering opaque
  // geometry only when untextured"), but the original code did not
  // assert this so we mirror its silence rather than redirect.

#if !defined(NO_DEPTH)
  // gl_FragDepth: always written (PGXP_DEPTH was a compile-time
  // axis pre-routing). u_pgxp_depth != 0 picks gl_FragCoord.z
  // pass-through (the rasterizer-interpolated VS depth IS the
  // PGXP-replayed depth in this mode); u_pgxp_depth == 0 picks
  // oalpha * gl_FragCoord.z to encode the PSX mask bit into the
  // depth buffer for the legacy non-PGXP path.
  gl_FragDepth = (u_pgxp_depth != 0u) ? gl_FragCoord.z : (oalpha * gl_FragCoord.z);
#endif
}
