// Pre-baked Vulkan source template for the TEXTURED + NEAREST-FILTER
// slice of GPU_HW_ShaderGen::GenerateBatchFragmentShader (texture_mode
// != GPUTextureMode::Disabled AND m_texture_filter ==
// GPUTextureFilter::Nearest). Subsequent patches add equivalent
// templates for Bilinear / BilinearBinAlpha, JINC2 / JINC2BinAlpha,
// and xBR / xBRBinAlpha; the remaining "is m_texture_filter Nearest"
// gate in GetBatchFragmentShader on the C++ side picks this template
// for nearest-only sessions.
//
// Two SPIR-V-structural axes for this template:
//
//   - Input interpolation qualifier (none / centroid / sample). 3.
//   - Dual-source output (1 vs 2 outputs). 2.
//
// 3 x 2 = 6 blobs.
//
// UV_LIMITS used to be an axis (without / with v_uv_limits flat
// input) but has been collapsed to a runtime branch on the
// u_uv_limits cbuffer scalar - v_uv_limits is now always declared
// (the batch VS always emits it when textured, see the matching VS
// collapse) and consumed iff u_uv_limits != 0 at runtime.
// PGXP_DEPTH used to be an axis (writes gl_FragDepth or omits
// it) but has also been collapsed to a runtime branch on the
// u_pgxp_depth cbuffer scalar - gl_FragDepth is always written, with
// the expression chosen at runtime.
//
// Per-call specialisation constants (collapse onto each blob):
//
//   id =   0  RESOLUTION_SCALE              (uint, per-session)
//   id = 103  DITHERING                     (bool)
//   id = 104  INTERLACING                   (bool)
//   id = 105  DITHERING_SCALED              (bool, per-session)
//   id = 106  TRUE_COLOR                    (bool, per-session)
//   id = 107  PALETTE_4_BIT                 (bool, derived from
//                                            texture_mode actual mode)
//   id = 108  PALETTE_8_BIT                 (bool, derived from
//                                            texture_mode actual mode)
//   id = 109  RAW_TEXTURE                   (bool, RawTextureBit set
//                                            in texture_mode)
//
// PALETTE is derived inside the shader as PALETTE_4_BIT ||
// PALETTE_8_BIT; only at most one of the two is true for any draw.
// The texture_mode encoding is described in src/core/gpu/gpu_types.h.
//
// Bindings: pipeline layout m_batch_pipeline_layout. UBO at set=0
// binding=0 supplies BatchUBOData (texture window + transparency +
// interlacing). Combined-image-sampler at set=0 binding=1 is the
// upscaled m_vram_read_texture, single-sample (texture sampling
// always reads the non-multisampled shadow VRAM regardless of
// m_multisamples).

#version 450 core

// ---- Specialisation constants --------------------------------------
layout(constant_id =   0) const uint RESOLUTION_SCALE              = 1u;
layout(constant_id = 103) const bool DITHERING                     = false;
layout(constant_id = 104) const bool INTERLACING                   = false;
layout(constant_id = 105) const bool DITHERING_SCALED              = false;
layout(constant_id = 106) const bool TRUE_COLOR                    = false;
layout(constant_id = 107) const bool PALETTE_4_BIT                 = false;
layout(constant_id = 108) const bool PALETTE_8_BIT                 = false;
layout(constant_id = 109) const bool RAW_TEXTURE                   = false;
// Cached page textures may be stored as A1R5G5B5 instead of RGBA8. The
// hardware format keeps the exact 5551 word, so the shader rebuilds the
// RGBA8 encoding the rest of the pipeline expects with the same 5-bit
// expansions the CPU decoder uses.
layout(constant_id = 111) const bool CACHED_PAGE_RGB5A1            = false;

// ---- Interpolation qualifier macros --------------------------------
#if defined(INTERP_SAMPLE)
#  define INTERP sample
#elif defined(INTERP_CENTROID)
#  define INTERP centroid
#else
#  define INTERP
#endif

// ---- Batch UBO -----------------------------------------------------
// First six fields mirror the C++ BatchUBOData declaration head
// (gpu_hw.h:111) verbatim. The std140 offsets are 0..31. The trailing
// C++ struct fields between offset 32 and 51 (u_resolution_scale,
// u_true_color, u_scaled_dithering, u_dithering, u_interlacing) are
// handled on the Vulkan path via specialisation constants on every
// pipeline blob and so are not redeclared here. u_pgxp_depth at
// offset 52 and u_uv_limits at offset 56 are read at runtime; the
// explicit layout(offset = N) is the GL_ARB_enhanced_layouts core-
// since-4.40 way to skip past the spec-const-handled fields without
// redeclaring them.
layout(std140, set = 0, binding = 0) uniform BatchUBOData {
  uvec2 u_texture_window_and;
  uvec2 u_texture_window_or;
  float u_src_alpha_factor;
  float u_dst_alpha_factor;
  uint  u_interlaced_displayed_field;
  bool  u_set_mask_while_drawing;
  layout(offset = 52) uint u_pgxp_depth;
  layout(offset = 56) uint u_uv_limits;
  layout(offset = 60) uint u_render_mode;
  // Non-zero when binding 1 is a composited texture page replacement (see
  // SampleFromVRAM). Offset 64 matches the C++ BatchUBOData tail.
  layout(offset = 64) uint u_replacement_enabled;
  layout(offset = 68) uint u_pgxp_interpolation;
};

// ---- VRAM atlas sampler --------------------------------------------
layout(set = 0, binding = 1) uniform sampler2D samp0;

// ---- Inputs from the batch VS --------------------------------------
// v_uv_limits is always declared - the batch VS always emits it when
// textured (post-UV_LIMITS-collapse, see batch.vert.glsl). Whether to
// consume it for clamping is a runtime branch on u_uv_limits below.
layout(location = 0) in VertexData {
  INTERP vec4 v_col0;
  INTERP       vec2 v_tex0;
  flat         uvec4 v_texpage;
  flat         vec4 v_uv_limits;
};

// ---- Outputs -------------------------------------------------------
layout(location = 0, index = 0) out vec4 o_col0;
#if defined(DUAL_SOURCE)
layout(location = 0, index = 1) out vec4 o_col1;
#endif

// ---- Dithering matrix ----------------------------------------------
const int s_dither_values[16] = int[16](
  -4,  0, -3,  1,
   2, -2,  3, -1,
  -3,  1, -4,  0,
   3, -1,  2, -2
);

uvec3 ApplyDithering(uvec2 coord, uvec3 icol)
{
  uvec2 fc = DITHERING_SCALED
             ? (coord                      & uvec2(3u, 3u))
             : ((coord / RESOLUTION_SCALE) & uvec2(3u, 3u));
  int offset = s_dither_values[fc.y * 4u + fc.x];
  if (TRUE_COLOR)
    return uvec3(clamp(ivec3(icol) + ivec3(offset, offset, offset), 0, 255));
  else
    return uvec3(clamp((ivec3(icol) + ivec3(offset, offset, offset)) >> 3, 0, 31));
}

// ---- Texture-window helpers ----------------------------------------
uvec2 ApplyTextureWindow(uvec2 coords)
{
  uint x = (coords.x & u_texture_window_and.x) | u_texture_window_or.x;
  uint y = (coords.y & u_texture_window_and.y) | u_texture_window_or.y;
  return uvec2(x, y);
}

uvec2 ApplyUpscaledTextureWindow(uvec2 coords)
{
  uvec2 native_coords = coords / RESOLUTION_SCALE;
  uvec2 coords_offset = coords % RESOLUTION_SCALE;
  return (ApplyTextureWindow(native_coords) * RESOLUTION_SCALE) + coords_offset;
}

uvec2 FloatToIntegerCoords(vec2 coords)
{
  // 1x-resolution-scale: round to nearest texel (the +0.5 vertex offset
  // from the batch VS aligned us on a texel centre). >1x: floor, since
  // the vertex offset is pre-applied CPU-side and we want the bottom-
  // left of the upscaled cell.
#if defined(INTERP_SAMPLE) || defined(INTERP_CENTROID)
  return uvec2(floor(coords)); // no offset in the VS with several samples in a pixel
#else
  return uvec2((RESOLUTION_SCALE == 1u) ? roundEven(coords) : floor(coords));
#endif
}

uint RGBA8ToRGBA5551(vec4 v)
{
  uint r = uint(roundEven(v.r * 31.0));
  uint g = uint(roundEven(v.g * 31.0));
  uint b = uint(roundEven(v.b * 31.0));
  uint a = (v.a != 0.0) ? 1u : 0u;
  return r | (g << 5) | (b << 10) | (a << 15);
}

// ---- VRAM atlas sample ---------------------------------------------

// Loads a VRAM texel using exact integer coordinates (texelFetch) at every
// resolution scale.  Using normalised UV coordinates (texture()) risks
// landing exactly on a texel boundary where the chosen texel is
// implementation-defined; on Adreno/Mali/PowerVR this can silently pick the
// neighbouring texel and corrupt 4-bit palette lookups (scrambled font
// glyphs) at ANY scale.  texelFetch avoids the ambiguity entirely: the
// coordinates are computed as integers by the caller so no rounding ever
// occurs.  At >1x the upscaled VRAM atlas is also addressed with integer
// coordinates (texpage + index * RESOLUTION_SCALE), so texelFetch is equally
// correct there.
vec4 LoadVRAMTexel(uvec2 icoord)
{
  return texelFetch(samp0, ivec2(icoord), 0);
}

vec4 SampleFromVRAM(uvec4 texpage, vec2 coords)
{
  const vec2  rcp_vram_size = vec2(1.0) / vec2(uvec2(1024u, 512u) * RESOLUTION_SCALE);

  bool palette = PALETTE_4_BIT || PALETTE_8_BIT;

#if defined(CACHED_PAGES)
  // Hardware texture page cache: binding 1 holds the decoded 256x256 page for
  // this batch's (page, palette, format) key, so sampling is a plain hardware
  // texture read instead of a per-fragment VRAM fetch plus palette decode.
  // Coordinates are page-local texels; the texture window is applied here and
  // the hardware page wraps within its 256 texels.
  uvec2 icoord;
  if (palette)
    icoord = ApplyTextureWindow(FloatToIntegerCoords(coords));
  else
    icoord = ApplyTextureWindow(FloatToIntegerCoords(coords) / RESOLUTION_SCALE);

  vec4 page_texel = texture(samp0, (vec2(icoord & 0xFFu) + vec2(0.5, 0.5)) / vec2(256.0, 256.0));
  if (CACHED_PAGE_RGB5A1)
  {
    uvec3 rgb5 = uvec3(roundEven(page_texel.rgb * 31.0));
    uvec3 rgb8 = (rgb5 << 3) | (rgb5 >> 2);
    return vec4(vec3(rgb8) / 255.0, page_texel.a >= 0.5 ? 1.0 : 0.0);
  }
  return page_texel;
#else
  // Texture replacement: when enabled, binding 1 holds a pre-composited RGBA
  // page (256x256 expanded texels for every mode, possibly upscaled) instead of
  // the VRAM atlas. Map the page-local texel coordinates 1:1 onto it; the
  // replacement already contains final pixels, so no palette lookup is applied
  // here (the texture window is still honoured).
  if (u_replacement_enabled != 0u)
  {
    // Coordinates are page-relative (the page base is added by the VRAM
    // paths); the composited image is 256x256 expanded texels for all modes.
    vec2 native_coords;
    if (PALETTE_4_BIT || PALETTE_8_BIT)
      native_coords = vec2(ApplyTextureWindow(FloatToIntegerCoords(coords)));
    else
      native_coords = vec2(ApplyUpscaledTextureWindow(FloatToIntegerCoords(coords))) / float(RESOLUTION_SCALE);

    return texture(samp0, (native_coords + vec2(0.5, 0.5)) / vec2(256.0, 256.0));
  }

  if (palette)
  {
    // 4-bit and 8-bit paletted: address is 4 or 2 native-texel-wide
    // packed cells in the VRAM atlas; the per-subpixel index pulls the
    // 4- or 8-bit palette entry from that cell.
    uvec2 icoord = ApplyTextureWindow(FloatToIntegerCoords(coords));
    uvec2 index_coord = icoord;
    if (PALETTE_4_BIT)
      index_coord.x /= 4u;
    else  // PALETTE_8_BIT
      index_coord.x /= 2u;

    uvec2 vicoord = uvec2(texpage.x + index_coord.x * RESOLUTION_SCALE,
                          texpage.y + index_coord.y * RESOLUTION_SCALE);

    vec4 texel       = LoadVRAMTexel(vicoord);
    uint vram_value  = RGBA8ToRGBA5551(texel);

    uint palette_index;
    if (PALETTE_4_BIT)
    {
      uint subpixel = icoord.x & 3u;
      palette_index = (vram_value >> (subpixel * 4u)) & 0x0Fu;
    }
    else  // PALETTE_8_BIT
    {
      uint subpixel = icoord.x & 1u;
      palette_index = (vram_value >> (subpixel * 8u)) & 0xFFu;
    }

    uvec2 palette_icoord = uvec2(texpage.z + (palette_index * RESOLUTION_SCALE),
                                 texpage.w);
    return LoadVRAMTexel(palette_icoord);
  }
  else
  {
    // Direct 16bpp - render-to-texture effects, upscaled VRAM coords.
    uvec2 icoord = ApplyUpscaledTextureWindow(FloatToIntegerCoords(coords));
    uvec2 direct_icoord = uvec2(texpage.x + icoord.x, texpage.y + icoord.y);
    return LoadVRAMTexel(direct_icoord);
  }
#endif
}

// --------------------------------------------------------------------

void main()
{
  float affine_scale = 1.0 / v_col0.a;
  float color_scale = ((u_pgxp_interpolation & 2u) != 0u) ? 1.0 : affine_scale;
  uvec3 vertcol = uvec3((v_col0.rgb * color_scale) * vec3(255.0, 255.0, 255.0));

  // INTERLACING field discard (fixYCoord is identity on Vulkan).
  if (INTERLACING)
  {
    if ((uint(gl_FragCoord.y) & 1u) == u_interlaced_displayed_field)
      discard;
  }

  // Texture coords. Palette textures index the VRAM atlas with native-
  // resolution coords; direct-16bpp textures use upscaled coords.
  bool palette = PALETTE_4_BIT || PALETTE_8_BIT;
  vec2 coords = v_tex0 * (((u_pgxp_interpolation & 1u) != 0u) ? 1.0 : affine_scale);
  if (palette)
    coords /= float(RESOLUTION_SCALE);

  // UV-clamping path. Pre-UV_LIMITS-routing this was gated by the
  // compile-time UV_LIMITS macro. Now u_uv_limits is a runtime
  // cbuffer scalar - 1 when PGXP is on (under any filter) OR the
  // texture filter is non-Nearest (which can't happen in this
  // Nearest template, so for this FS u_uv_limits is effectively
  // "is PGXP on"). When u_uv_limits is 0, the clamping path is
  // skipped and v_uv_limits contents (potentially zero, since
  // ComputePolygonUVLimits didn't run on the vertex) are not read.
  vec4 texcol;
  if (u_uv_limits != 0u)
  {
    vec4 uv_limits = v_uv_limits;
    if (!palette)
    {
      // Direct-16bpp: extend the UV range to all upscaled pixels so 1-
      // pixel-high polygon-based framebuffer effects (e.g. MegaMan Legends
      // 2 haze) are not downsampled.
      uv_limits = uv_limits * float(RESOLUTION_SCALE);
      uv_limits.zw += float(RESOLUTION_SCALE - 1u);
    }
    texcol = SampleFromVRAM(v_texpage, clamp(coords, uv_limits.xy, uv_limits.zw));
  }
  else
  {
    texcol = SampleFromVRAM(v_texpage, coords);
  }

  // Transparent-texel discard: VRAM rgba 0000h is the "no draw" sentinel.
  if (all(equal(texcol, vec4(0.0, 0.0, 0.0, 0.0))))
    discard;
  float ialpha = 1.0;

  bool semitransparent = (texcol.a >= 0.5);

  uvec3 icolor;
  if (!TRUE_COLOR)
  {
    icolor = uvec3(texcol.rgb * vec3(255.0, 255.0, 255.0)) >> 3;
    if (!RAW_TEXTURE)
    {
      icolor = (icolor * vertcol) >> 4;
      if (DITHERING)
        icolor = ApplyDithering(uvec2(gl_FragCoord.xy), icolor);
      else
        icolor = min(icolor >> 3, uvec3(31u, 31u, 31u));
    }
  }
  else
  {
    icolor = uvec3(texcol.rgb * vec3(255.0, 255.0, 255.0));
    if (!RAW_TEXTURE)
    {
      icolor = (icolor * vertcol) >> 7;
      if (DITHERING)
        icolor = ApplyDithering(uvec2(gl_FragCoord.xy), icolor);
      else
        icolor = min(icolor, uvec3(255u, 255u, 255u));
    }
  }

  // Mask bit: textured polygons mask if either u_set_mask_while_drawing
  // is set or the texel was semitransparent.
  float oalpha = u_set_mask_while_drawing ? 1.0 : (semitransparent ? 1.0 : 0.0);

  // Premultiplied colour.
  float premultiply_alpha = (u_render_mode != 0u)
                            ? (ialpha * (semitransparent ? u_src_alpha_factor : 1.0))
                            : ialpha;

  vec3 color = TRUE_COLOR
               ? ((vec3(icolor) * premultiply_alpha) / vec3(255.0, 255.0, 255.0))
               : (floor(vec3(icolor) * premultiply_alpha) /  vec3(31.0,  31.0,  31.0));

  // Output. Textured path differs from untextured in that the
  // (u_render_mode != 0u) branch is the "TEXTURED && (u_render_mode != 0u)" branch in
  // the shadergen, which also drives the per-texel discard logic for
  // (u_render_mode == 2u) / (u_render_mode == 3u).
  if ((u_render_mode != 0u))
  {
    if (semitransparent)
    {
#if defined(DUAL_SOURCE)
      o_col0 = vec4(color, oalpha);
      o_col1 = vec4(0.0, 0.0, 0.0, u_dst_alpha_factor / ialpha);
#else
      // With both kinds of texels in one draw the alpha is also the factor of the background, see
      // GPU_HW::BlendsWithMaskBit(). A half is stored as 128, and everything but 0 is a mask bit that is set.
      o_col0 = vec4(color, (u_render_mode == 1u && u_dst_alpha_factor < 1.0) ? 0.5005 : oalpha);
#endif
      if ((u_render_mode == 2u))
        discard;
    }
    else
    {
      o_col0 = vec4(color, oalpha);
#if defined(DUAL_SOURCE)
      o_col1 = vec4(0.0, 0.0, 0.0, 1.0 - ialpha);
#endif
      if ((u_render_mode == 3u))
        discard;
    }
  }
  else
  {
    o_col0 = vec4(color, oalpha);
#if defined(DUAL_SOURCE)
    o_col1 = vec4(0.0, 0.0, 0.0, 1.0 - ialpha);
#endif
  }

  // gl_FragDepth: always written now. See untextured FS comment for
  // the routing notes - same shape across all 5 FS templates after
  // the PGXP_DEPTH collapse.
  gl_FragDepth = (u_pgxp_depth != 0u) ? gl_FragCoord.z : (oalpha * gl_FragCoord.z);
}
