// Pre-baked Vulkan source template for
// GPU_HW_ShaderGen::GenerateBatchVertexShader.
//
// Batch VS is the first of the two batch shaders, and its state space
// has TWO structurally distinct axes that SPIR-V decorations cannot
// be specialised across:
//
//   - Vertex attribute layout. 2 input attributes (untextured) or 5
//     (textured: pos, col, texcoord, texpage, uv_limits). UV_LIMITS
//     used to be a third attribute-layout variant gating a_uv_limits;
//     it is now routed via the FS-side u_uv_limits cbuffer scalar so
//     the VS unconditionally emits a_uv_limits + v_uv_limits when
//     textured. The 'in <type> <name>' declarations are part of the
//     SPIR-V module interface, not a spec-constant-controlled knob.
//
//   - Output interpolation qualifier. The fragment shader pairs with
//     these and the qualifiers compile to OpMemberDecorate Sample /
//     Centroid in the output VertexData block. There are three
//     mutually exclusive states (no qualifier, centroid, sample),
//     selected per session by UsingMSAA() and UsingPerSampleShading().
//
// Total structural variant count: 2 (attribute layouts) x 3
// (interpolation) = 6. Body-level knobs that do
// not affect decorations (RESOLUTION_SCALE) are handled as
// specialisation constants on every blob. Depth is supplied per vertex.
//
// This file is the SINGLE GLSL source. The regen tool compiles it
// six times with different -D combinations to produce the
// matching .inc blobs; the manifest of variants lives in
// tools/regen_vulkan_spirv.py. The C++ side picks one of the 6 at
// pipeline-create time via the helper in embedded_shaders.cpp.
//
// Spec constants (every blob):
//   constant_id = 0  RESOLUTION_SCALE (uint, common-knob convention).
//                    Drives the 1x-resolution vertex-offset gate, the
//                    upscaled texcoord scaling, and the texpage
//                    base-coordinate scaling.
//
// Bindings: vertex inputs only. The fragment shader uses the batch UBO;
// the vertex shader reads the interpolation flags from the same batch UBO.

#version 450 core

// ---- Specialisation constants (body-level knobs) -------------------
layout(constant_id = 0) const uint RESOLUTION_SCALE = 1u;
layout(constant_id = 112) const bool DECODED_PAGES = false;

// ---- Interpolation qualifier macros --------------------------------
#if defined(INTERP_SAMPLE)
#  define INTERP sample
#elif defined(INTERP_CENTROID)
#  define INTERP centroid
#else
#  define INTERP
#endif

layout(std140, set = 0, binding = 0) uniform BatchUBOData {
  layout(offset = 68) uint u_pgxp_interpolation;
};

// ---- Vertex inputs (attribute layout axis) -------------------------
layout(location = 0) in vec4 a_pos;
layout(location = 1) in vec4 a_col0;
#if defined(TEXTURED)
layout(location = 2) in uint a_texcoord;
layout(location = 3) in uint a_texpage;
// a_uv_limits emitted unconditionally when TEXTURED. UV_LIMITS used
// to gate this declaration, matching a separate attribute layout
// variant; routed via the FS-side u_uv_limits cbuffer scalar now,
// so the VS just always passes the value through to v_uv_limits and
// the FS decides at runtime whether to consume it. BatchVertex
// always carries the uv_limits field (gpu_hw.h:47), so the C++
// input layout always has a valid offset to bind ATTR4 to - the
// values are zero when ComputePolygonUVLimits didn't run and the
// FS short-circuits on u_uv_limits in that case.
layout(location = 4) in vec4 a_uv_limits;
#endif

// ---- Vertex outputs (interpolation axis) -------------
layout(location = 0) out VertexData {
  INTERP vec4 v_col0;
#if defined(TEXTURED)
  INTERP vec2 v_tex0;
  flat uvec4 v_texpage;
  flat vec4 v_uv_limits;
#endif
};

// --------------------------------------------------------------------

void main()
{
  // 1x-resolution sub-pixel offset matches the shadergen original;
  // the >1x case has the offset pre-applied in CPU-side vertex prep,
  // so the shader uses 0 there. With several samples in a pixel half of
  // a pixel more would blend every edge, so it is the same there.
#if defined(INTERP_SAMPLE) || defined(INTERP_CENTROID)
  const float vertex_offset = 0.0;
#else
  float vertex_offset = (RESOLUTION_SCALE == 1u) ? 0.5 : 0.0;
#endif

  // PSX VRAM addressing is 0..1023 horizontally, mapped to NDC -1..+1.
  float pos_x = ((a_pos.x + vertex_offset) /  512.0) - 1.0;
  float pos_y = ((a_pos.y + vertex_offset) / -256.0) + 1.0;

  // Vulkan flips Y vs GL; shadergen does this unconditionally
  // under #if API_VULKAN. We are Vulkan-only here so it is also
  // unconditional.
  pos_y = -pos_y;

  // Z carries normalized depth independently of the perspective weight W.
  // W may be 1 for affine textures while Z still participates in occlusion.
  float pos_z = a_pos.z;
  float pos_w = a_pos.w;

  gl_Position = vec4(pos_x * pos_w, pos_y * pos_w, pos_z * pos_w, pos_w);

  // Alpha carries smooth-interpolated W for affine attribute reconstruction.
  v_col0 = vec4(a_col0.rgb * (((u_pgxp_interpolation & 2u) != 0u) ? 1.0 : pos_w), pos_w);

#if defined(TEXTURED)
  // Texture coordinates are packed into a single uint per vertex
  // (lower 16 bits = U, upper 16 bits = V) and scaled by the upscale
  // factor to address into the upscaled VRAM atlas.
  v_tex0 = vec2(float((a_texcoord & 0xFFFFu) * RESOLUTION_SCALE),
                float((a_texcoord >> 16)     * RESOLUTION_SCALE));
  v_tex0 *= ((u_pgxp_interpolation & 1u) != 0u) ? 1.0 : pos_w;

  // For a decoded page a_texpage is the layer of the array that has it, and how the primitive is drawn, see
  // GPU_HW::BatchVertex::PackPagePrimitive(). Otherwise it is similarly packed:
  //   bits  0..3   page base X  (in 64-texel native units)
  //   bit   4      page base Y  (256-texel native unit, 0 or 1)
  //   bits 16..21  CLUT X       (in 16-texel native units)
  //   bits 22..30  CLUT Y       (native rows)
  v_texpage.x = ( a_texpage        & 15u ) * 64u  * RESOLUTION_SCALE;
  v_texpage.y = ((a_texpage >>  4) &  1u ) * 256u * RESOLUTION_SCALE;
  v_texpage.z = ((a_texpage >> 16) & 63u ) * 16u  * RESOLUTION_SCALE;
  v_texpage.w = ((a_texpage >> 22) & 511u)        * RESOLUTION_SCALE;
  if (DECODED_PAGES)
  {
    uint mode = (a_texpage >> 8) & 7u;
    uint src_factor = (mode == 0u) ? 2u : ((mode == 3u) ? 1u : 4u);
    uint dst_factor = (mode == 4u) ? 0u : ((mode == 0u) ? 1u : 2u);
    uvec2 window_mask = uvec2((a_texpage >> 12) & 31u, (a_texpage >> 17) & 31u);
    uvec2 window_offset = uvec2((a_texpage >> 22) & 31u, a_texpage >> 27) & window_mask;
    uvec2 window_and = 255u - (window_mask * 8u);
    uvec2 window_or = window_offset * 8u;
    v_texpage = uvec4(a_texpage & 255u, src_factor | (dst_factor << 4) | (((a_texpage >> 11) & 1u) << 8),
                      window_and.x | (window_and.y << 16), window_or.x | (window_or.y << 16));
  }

  // UV limits are sent normalised; expand to 0..255 PSX-native here.
  // Always written when textured (UV_LIMITS guard dropped at the
  // collapse commit); the FS-side u_uv_limits gates whether to
  // consume the value.
  v_uv_limits = a_uv_limits * vec4(255.0, 255.0, 255.0, 255.0);
#endif
}
