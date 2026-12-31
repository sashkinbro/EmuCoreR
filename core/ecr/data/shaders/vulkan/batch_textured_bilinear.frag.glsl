// Pre-baked Vulkan source template for the BILINEAR FILTER FAMILY
// slice of GPU_HW_ShaderGen::GenerateBatchFragmentShader
// (texture_mode != Disabled AND m_texture_filter == Bilinear or
// BilinearBinAlpha). The two BinAlpha variants share a single
// template with a BINALPHA specialisation constant gating the
// alpha-quantisation step at the end of FilteredSampleFromVRAM; the
// SPIR-V structure is otherwise identical.
//
// Two SPIR-V-structural axes (UV limits is implicit for all non-
// Nearest filters - ShouldUseUVLimits() in gpu_hw.cpp forces
// m_using_uv_limits true when the filter is non-Nearest, so we never
// need a non-UV variant on this template; PGXP_DEPTH was an
// axis but has been collapsed to a runtime branch on u_pgxp_depth):
//
//   - Input interpolation qualifier (none / centroid / sample). 3.
//   - Dual-source output (1 vs 2 outputs). 2.
//
// 3 x 2 = 6 blobs.
//
// New per-call specialisation constant relative to textured Nearest:
//
//   id = 110 BINALPHA  (bool, m_texture_filter == BilinearBinAlpha)
//
// All other spec constants are the same set as the textured Nearest
// slice (ids 0, 100-109).
//
// Bindings: same as textured Nearest - pipeline layout
// m_batch_pipeline_layout, BatchUBOData at set=0 binding=0, upscaled
// m_vram_read_texture sampler at set=0 binding=1.

#version 450 core

// ---- Specialisation constants --------------------------------------
layout(constant_id =   0) const uint RESOLUTION_SCALE              = 1u;
layout(constant_id = 103) const bool DITHERING                     = false;
layout(constant_id = 104) const bool INTERLACING                   = false;
layout(constant_id = 105) const bool DITHERING_SCALED              = false;
layout(constant_id = 106) const bool TRUE_COLOR                    = false;
layout(constant_id = 107) const bool PALETTE_4_BIT                 = false;
layout(constant_id = 108) const bool PALETTE_8_BIT                 = false;
layout(constant_id = 110) const bool BINALPHA                      = false;
#if defined(CACHED_PAGES)
// The pages are of a texture pack, and larger by u_page_scale. The check of a uniform for it costs time without a pack too.
layout(constant_id = 113) const bool LARGER_PAGES                  = false;
#endif

// ---- Interpolation qualifier macros --------------------------------
#if defined(INTERP_SAMPLE)
#  define INTERP sample
#elif defined(INTERP_CENTROID)
#  define INTERP centroid
#else
#  define INTERP
#endif

// ---- Batch UBO -----------------------------------------------------
// See batch_textured_nearest.frag.glsl for the offset-based layout
// explanation; same shape, minus u_uv_limits (filter templates always
// use UV limits via the settings-layer coupling, so they read
// v_uv_limits directly without a runtime gate).
layout(std140, set = 0, binding = 0) uniform BatchUBOData {
  uvec2 u_texture_window_and;
  uvec2 u_texture_window_or;
  float u_src_alpha_factor;
  float u_dst_alpha_factor;
  uint  u_interlaced_displayed_field;
  bool  u_set_mask_while_drawing;
  layout(offset = 52) uint u_pgxp_depth;
  layout(offset = 60) uint u_render_mode;
  // How many times larger than the page the one of a texture pack is that binding 1 has, only for LARGER_PAGES.
  // Offset 64 matches the C++ BatchUBOData tail.
  layout(offset = 64) uint u_page_scale;
  layout(offset = 68) uint u_pgxp_interpolation;
};

// ---- VRAM atlas sampler --------------------------------------------
#if defined(CACHED_PAGES)
layout(set = 0, binding = 1) uniform sampler2DArray samp0;
#else
layout(set = 0, binding = 1) uniform sampler2D samp0;
#endif

// ---- Inputs from the batch VS --------------------------------------
// UV limits always present on filter shaders (ShouldUseUVLimits forces
// it true for non-Nearest filters).
layout(location = 0) in VertexData {
  INTERP vec4  v_col0;
  INTERP       vec2  v_tex0;
  flat         uvec4 v_texpage;
  flat         vec4  v_uv_limits;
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
#if defined(CACHED_PAGES)
  // that of the primitive
  uvec2 window_and = uvec2(v_texpage.z & 0xFFFFu, v_texpage.z >> 16);
  uvec2 window_or = uvec2(v_texpage.w & 0xFFFFu, v_texpage.w >> 16);
  return (coords & window_and) | window_or;
#else
  return (coords & u_texture_window_and) | u_texture_window_or;
#endif
}

uvec2 ApplyUpscaledTextureWindow(uvec2 coords)
{
  uvec2 native_coords = coords / RESOLUTION_SCALE;
  uvec2 coords_offset = coords % RESOLUTION_SCALE;
  return (ApplyTextureWindow(native_coords) * RESOLUTION_SCALE) + coords_offset;
}

uvec2 FloatToIntegerCoords(vec2 coords)
{
  return uvec2(floor(coords));
}

uint RGBA8ToRGBA5551(vec4 v)
{
  uint r = uint(roundEven(v.r * 31.0));
  uint g = uint(roundEven(v.g * 31.0));
  uint b = uint(roundEven(v.b * 31.0));
  uint a = (v.a != 0.0) ? 1u : 0u;
  return r | (g << 5) | (b << 10) | (a << 15);
}

// ---- VRAM atlas sample (per-texel, no filtering) -------------------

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
#if !defined(CACHED_PAGES)
vec4 LoadVRAMTexel(uvec2 icoord)
{
  vec4 texel = texelFetch(samp0, ivec2(icoord), 0);
  // A set mask bit can be a half too, see o_col0. The filters need a whole one.
  texel.a = (texel.a != 0.0) ? 1.0 : 0.0;
  return texel;
}
#endif

vec4 SampleFromVRAM(uvec4 texpage, vec2 coords)
{
#if defined(CACHED_PAGES)
  // Binding 1 holds decoded 256x256 pages, one in each layer, and texpage.x is the layer of this primitive. One texel
  // is one read here, while with a palette VRAM takes two. The texels are the same ones that VRAM would give.
  if (LARGER_PAGES)
  {
    // The page of a texture pack: each texel of the game is a square of them, and the window is of those of the game.
    float scale = float(u_page_scale);
    vec2 texel = floor(coords);
    vec2 page_texel = floor((texel + vec2(0.5, 0.5)) * (1.0 / scale));
    uvec2 square = ApplyTextureWindow(uvec2(page_texel)) * u_page_scale;
    return texelFetch(samp0, ivec3(square + uvec2(texel - page_texel * scale), texpage.x), 0);
  }

  uvec2 icoord = FloatToIntegerCoords(coords);
  if (!(PALETTE_4_BIT || PALETTE_8_BIT))
    icoord /= RESOLUTION_SCALE;
  return texelFetch(samp0, ivec3(ApplyTextureWindow(icoord), texpage.x), 0);
#else
  const vec2 rcp_vram_size = vec2(1.0) / vec2(uvec2(1024u, 512u) * RESOLUTION_SCALE);
  bool palette = PALETTE_4_BIT || PALETTE_8_BIT;

  if (palette)
  {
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
    else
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
    uvec2 icoord = ApplyUpscaledTextureWindow(FloatToIntegerCoords(coords));
    uvec2 direct_icoord = uvec2(texpage.x + icoord.x, texpage.y + icoord.y);
    return LoadVRAMTexel(direct_icoord);
  }
#endif
}

// ---- Bilinear-filter four-tap weighted sample ----------------------
// Body lifted from gpu_hw_shadergen.cpp::WriteBatchTextureFilter for
// Bilinear / BilinearBinAlpha. BINALPHA collapses the two enum values
// into a single template (originally a #if BINALPHA preprocessor gate
// on the ialpha quantisation step).
void FilteredSampleFromVRAM(uvec4 texpage, vec2 coords, vec4 uv_limits,
                            out vec4 texcol, out float ialpha)
{
  // Coordinates of the four texels we interpolate between, clamped to
  // the polygon's UV bounds.
  vec2 texel_top_left = fract(coords) - vec2(0.5, 0.5);
  vec2 texel_offset   = sign(texel_top_left);
  vec4 fcoords        = max(coords.xyxy + vec4(0.0, 0.0, texel_offset.x, texel_offset.y),
                            vec4(0.0, 0.0, 0.0, 0.0));

  vec4 s00 = SampleFromVRAM(texpage, clamp(fcoords.xy, uv_limits.xy, uv_limits.zw));
  vec4 s10 = SampleFromVRAM(texpage, clamp(fcoords.zy, uv_limits.xy, uv_limits.zw));
  vec4 s01 = SampleFromVRAM(texpage, clamp(fcoords.xw, uv_limits.xy, uv_limits.zw));
  vec4 s11 = SampleFromVRAM(texpage, clamp(fcoords.zw, uv_limits.xy, uv_limits.zw));

  // Per-corner alpha: 1 if the texel is non-transparent, 0 if it is the
  // VRAM "0000h" sentinel.
  float a00 = (any(notEqual(s00, vec4(0.0)))) ? 1.0 : 0.0;
  float a10 = (any(notEqual(s10, vec4(0.0)))) ? 1.0 : 0.0;
  float a01 = (any(notEqual(s01, vec4(0.0)))) ? 1.0 : 0.0;
  float a11 = (any(notEqual(s11, vec4(0.0)))) ? 1.0 : 0.0;

  // Bilinear weights.
  vec2 weights = abs(texel_top_left);
  texcol = mix(mix(s00, s10, weights.x), mix(s01, s11, weights.x), weights.y);
  ialpha = mix(mix(a00, a10, weights.x), mix(a01, a11, weights.x), weights.y);

  // Compensate for partially transparent sampling.
  if (ialpha > 0.0)
    texcol.rgb /= vec3(ialpha, ialpha, ialpha);

  if (BINALPHA)
    ialpha = (ialpha >= 0.5) ? 1.0 : 0.0;
}

// --------------------------------------------------------------------

// The colour of a vertex is a whole number after the interpolation too, but the division leaves it a bit above or
// below, and each driver differently. Without this a colour could come out one less than it is.
const float COLOR_ROUNDING = 1.0 / 128.0;

// How many units the coordinates of SampleFromVRAM() have for a texel of the game.
float GetTexelSize()
{
#if defined(CACHED_PAGES)
  if (LARGER_PAGES)
    return float(u_page_scale);
#endif
  // Palette textures index the VRAM atlas with native-resolution coords; direct-16bpp textures use upscaled coords.
  return (PALETTE_4_BIT || PALETTE_8_BIT) ? 1.0 : float(RESOLUTION_SCALE);
}

// A batch with decoded pages can have primitives of several kinds. Each has the layer of its page, its factors of the
// source and the background (in quarters and halves), whether it has no texture at all, and its texture window.
#if defined(CACHED_PAGES)
bool IsUntextured() { return (v_texpage.y & 0x100u) != 0u; }
float GetSourceFactor() { return float(v_texpage.y & 15u) * 0.25; }
float GetBackgroundFactor() { return float((v_texpage.y >> 4) & 15u) * 0.5; }
#else
bool IsUntextured() { return false; }
float GetSourceFactor() { return (u_render_mode != 0u) ? u_src_alpha_factor : 1.0; }
float GetBackgroundFactor() { return (u_render_mode != 0u) ? u_dst_alpha_factor : 0.0; }
#endif

void main()
{
  float affine_scale = 1.0 / v_col0.a;
  float color_scale = ((u_pgxp_interpolation & 2u) != 0u) ? 1.0 : affine_scale;
  uvec3 vertcol = uvec3((v_col0.rgb * color_scale) * 255.0 + COLOR_ROUNDING);

  if (INTERLACING)
  {
    if ((uint(gl_FragCoord.y) & 1u) == u_interlaced_displayed_field)
      discard;
  }

  // Texture coords. Palette textures index the VRAM atlas with native-
  // resolution coords; direct-16bpp textures use upscaled coords. The
  // UV-limits extension (direct only) compensates for upscaling.
  vec2 coords = v_tex0 * (((u_pgxp_interpolation & 1u) != 0u) ? 1.0 : affine_scale);
#if defined(CACHED_PAGES)
  if (LARGER_PAGES)
    coords *= float(u_page_scale) / float(RESOLUTION_SCALE);
  else
#endif
  if (PALETTE_4_BIT || PALETTE_8_BIT)
    coords /= float(RESOLUTION_SCALE);
#if !defined(INTERP_SAMPLE) && !defined(INTERP_CENTROID)
  // The offset of the vertices at 1x puts the center of a pixel on the edge of its texel. For the filter that would be
  // half a texel off, and the picture blurred.
  if (RESOLUTION_SCALE == 1u)
    coords += vec2(0.5, 0.5);
#endif

  float texel_size = GetTexelSize();
  vec4 uv_limits = v_uv_limits * texel_size;
  uv_limits.zw += texel_size - 1.0;

  vec4 texcol;
  float ialpha;
  bool untextured = IsUntextured();
  if (untextured)
  {
    texcol = vec4(0.0, 0.0, 0.0, 1.0); // blended if the primitive is
    ialpha = 1.0;
  }
  else
  {
    FilteredSampleFromVRAM(v_texpage, coords, uv_limits, texcol, ialpha);
  }
  if (ialpha < 0.5)
    discard;

  bool semitransparent = (texcol.a >= 0.5);

  uvec3 icolor;
  if (!TRUE_COLOR)
  {
    icolor = (untextured ? uvec3(16u, 16u, 16u) : (uvec3(texcol.rgb * vec3(255.0, 255.0, 255.0)) >> 3));
    icolor = (icolor * vertcol) >> 4;
    if (DITHERING)
      icolor = ApplyDithering(uvec2(gl_FragCoord.xy), icolor);
    else
      icolor = min(icolor >> 3, uvec3(31u, 31u, 31u));
  }
  else
  {
    icolor = (untextured ? uvec3(128u, 128u, 128u) : uvec3(texcol.rgb * vec3(255.0, 255.0, 255.0)));
    icolor = (icolor * vertcol) >> 7;
    if (DITHERING)
      icolor = ApplyDithering(uvec2(gl_FragCoord.xy), icolor);
    else
      icolor = min(icolor, uvec3(255u, 255u, 255u));
  }

  float oalpha = (u_set_mask_while_drawing || (semitransparent && !untextured)) ? 1.0 : 0.0;

  float premultiply_alpha = ialpha * (semitransparent ? GetSourceFactor() : 1.0);

  vec3 color = TRUE_COLOR
               ? ((vec3(icolor) * premultiply_alpha) / vec3(255.0, 255.0, 255.0))
               : (floor(vec3(icolor) * premultiply_alpha) /  vec3(31.0,  31.0,  31.0));

  // The passes for one kind of texels only.
  if (u_render_mode == (semitransparent ? 2u : 3u))
    discard;

  float dst_alpha_factor = semitransparent ? GetBackgroundFactor() : 0.0;
#if defined(DUAL_SOURCE)
  o_col0 = vec4(color, oalpha);
  o_col1 = vec4(0.0, 0.0, 0.0, (dst_alpha_factor != 0.0) ? (dst_alpha_factor / ialpha) : (1.0 - ialpha));
#else
  // With both kinds of texels in one draw the alpha is also the factor of the background, see
  // GPU_HW::BlendsWithMaskBit(). A half is stored as 128, and everything but 0 is a mask bit that is set.
  bool half_background = u_render_mode == 1u && semitransparent && dst_alpha_factor < 1.0;
  o_col0 = vec4(color, half_background ? 0.5005 : oalpha);
#endif

  gl_FragDepth = (u_pgxp_depth != 0u) ? gl_FragCoord.z : (oalpha * gl_FragCoord.z);
}
