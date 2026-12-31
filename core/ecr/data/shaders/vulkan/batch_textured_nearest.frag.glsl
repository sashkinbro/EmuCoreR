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
//   - Decoded page or VRAM as the texture (CACHED_PAGES). 2.
//   - With or without the depth (NO_DEPTH). 2.
//
// 3 x 2 x 2 x 2 = 24 blobs.
//
// NO_DEPTH: for the time in which nothing needs the depth buffer, so
// most games all the time. A shader that writes the depth can't be
// drawn as early and in as few steps by tiled GPUs.
//
// UV_LIMITS used to be an axis (without / with v_uv_limits flat
// input) but has been collapsed to a runtime branch on the
// u_uv_limits cbuffer scalar - v_uv_limits is now always declared
// (the batch VS always emits it when textured, see the matching VS
// collapse) and consumed iff u_uv_limits != 0 at runtime.
// PGXP_DEPTH used to be an axis (writes gl_FragDepth or omits
// it) but has also been collapsed to a runtime branch on the
// u_pgxp_depth cbuffer scalar - without NO_DEPTH gl_FragDepth is
// always written, with the expression chosen at runtime.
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
#if defined(CACHED_PAGES)
// The pages are of a texture pack, and larger by u_page_scale. The check of a uniform for it costs time without a pack too.
layout(constant_id = 113) const bool LARGER_PAGES                  = false;
// Every primitive has a texture, none has a vertex colour, none has a texture window. Most batches are like that.
layout(constant_id = 114) const bool ONLY_TEXTURED                 = false;
layout(constant_id = 115) const bool ONLY_RAW                      = false;
layout(constant_id = 116) const bool NO_WINDOW                     = false;
#else
const bool ONLY_RAW = false;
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

// 8 bits a channel, more where a texel was brightened, to what is written: 5 or 8 bits.
vec3 FinishColor(vec3 color)
{
  if (DITHERING)
    color += GetDitherOffset();
  return TRUE_COLOR ? clamp(color, 0.0, 255.0) : clamp(floor(color * 0.125), 0.0, 31.0);
}

// ---- Texture-window helpers ----------------------------------------
uvec2 ApplyTextureWindow(uvec2 coords)
{
#if defined(CACHED_PAGES)
  if (NO_WINDOW)
    return coords & 255u;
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
  // 1x-resolution-scale: round to nearest texel (the +0.5 vertex offset
  // from the batch VS aligned us on a texel centre). A console adds a half
  // and cuts the rest off, so halves always go up: a texture drawn twice as
  // large has columns of the same width. A bit more than a half keeps the
  // precision of the interpolation out of that. >1x: floor, since
  // the vertex offset is pre-applied CPU-side and we want the bottom-
  // left of the upscaled cell.
#if defined(INTERP_SAMPLE) || defined(INTERP_CENTROID)
  return uvec2(floor(coords)); // no offset in the VS with several samples in a pixel
#else
  return uvec2((RESOLUTION_SCALE == 1u) ? floor(coords + (0.5 + 1.0 / 128.0)) : floor(coords));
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
#if !defined(CACHED_PAGES)
vec4 LoadVRAMTexel(uvec2 icoord)
{
  return texelFetch(samp0, ivec2(icoord), 0);
}
#endif

vec4 SampleFromVRAM(uvec4 texpage, vec2 coords)
{
  bool palette = PALETTE_4_BIT || PALETTE_8_BIT;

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

// 0 to 255 in each channel.
vec3 GetTexelColor(vec4 texel)
{
  return trunc(texel.rgb * 255.0 + 0.25); // they are whole but for rounding errors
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
bool IsUntextured() { return !ONLY_TEXTURED && (v_texpage.y & 0x100u) != 0u; }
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
  vec3 vertcol = trunc((v_col0.rgb * color_scale) * 255.0 + COLOR_ROUNDING);

  // INTERLACING field discard (fixYCoord is identity on Vulkan).
  if (INTERLACING)
  {
    if ((uint(gl_FragCoord.y) & 1u) == u_interlaced_displayed_field)
      discard;
  }

  vec2 coords = v_tex0 * (((u_pgxp_interpolation & 1u) != 0u) ? 1.0 : affine_scale);
#if defined(CACHED_PAGES)
  if (LARGER_PAGES)
    coords *= float(u_page_scale) / float(RESOLUTION_SCALE);
  else
#endif
  if (PALETTE_4_BIT || PALETTE_8_BIT)
    coords /= float(RESOLUTION_SCALE);

  // UV-clamping path. Pre-UV_LIMITS-routing this was gated by the
  // compile-time UV_LIMITS macro. Now u_uv_limits is a runtime
  // cbuffer scalar - 1 when PGXP is on (under any filter) OR the
  // texture filter is non-Nearest (which can't happen in this
  // Nearest template, so for this FS u_uv_limits is effectively
  // "is PGXP on"). When u_uv_limits is 0, the clamping path is
  // skipped and v_uv_limits contents (potentially zero, since
  // ComputePolygonUVLimits didn't run on the vertex) are not read.
  bool untextured = IsUntextured();
  vec4 texcol;
  if (untextured)
  {
    texcol = vec4(0.0, 0.0, 0.0, 1.0); // blended if the primitive is
  }
  else if (u_uv_limits != 0u)
  {
    // Extend the UV range to all pixels of a larger texel, so 1-pixel-high polygon-based framebuffer effects
    // (e.g. MegaMan Legends 2 haze) are not downsampled.
    float texel_size = GetTexelSize();
    vec4 uv_limits = v_uv_limits * texel_size;
    uv_limits.zw += texel_size - 1.0;
    texcol = SampleFromVRAM(v_texpage, clamp(coords, uv_limits.xy, uv_limits.zw));
  }
  else
  {
    texcol = SampleFromVRAM(v_texpage, coords);
  }

  // Transparent-texel discard: VRAM rgba 0000h is the "no draw" sentinel.
  if (all(equal(texcol, vec4(0.0, 0.0, 0.0, 0.0))))
    discard;

  bool semitransparent = (texcol.a >= 0.5);

  // The passes for one kind of texels only.
  if (u_render_mode == (semitransparent ? 2u : 3u))
    discard;

  // 1.0 is 128 in the vertex colour. 5 bits of the texel make 8 bits less one for the output with 5 bits.
  // Without a texture it is the vertex colour alone.
  vec3 color = untextured ? vec3(128.0) : GetTexelColor(texcol);
  if (!TRUE_COLOR)
    color = floor(color * 0.125);
  if (!ONLY_RAW)
    color = FinishColor(floor((color * vertcol) * (TRUE_COLOR ? 1.0 / 128.0 : 1.0 / 16.0)));

  // Mask bit: textured polygons mask if either u_set_mask_while_drawing
  // is set or the texel was semitransparent.
  float oalpha = (u_set_mask_while_drawing || (semitransparent && !untextured)) ? 1.0 : 0.0;

  // Premultiplied colour, and the factor of the background.
  float dst_alpha_factor = 0.0;
  if (u_render_mode != 0u && semitransparent) // the first part is the same for the whole draw
  {
    color *= GetSourceFactor();
    if (!TRUE_COLOR)
      color = floor(color);
    dst_alpha_factor = GetBackgroundFactor();
  }
  color /= TRUE_COLOR ? 255.0 : 31.0;

#if defined(DUAL_SOURCE)
  o_col0 = vec4(color, oalpha);
  o_col1 = vec4(0.0, 0.0, 0.0, dst_alpha_factor);
#else
  // With both kinds of texels in one draw the alpha is also the factor of the background, see
  // GPU_HW::BlendsWithMaskBit(). A half is stored as 128, and everything but 0 is a mask bit that is set.
  bool half_background = u_render_mode == 1u && semitransparent && dst_alpha_factor < 1.0;
  o_col0 = vec4(color, half_background ? 0.5005 : oalpha);
#endif

#if !defined(NO_DEPTH)
  // See the untextured shader for the two uses.
  gl_FragDepth = (u_pgxp_depth != 0u) ? gl_FragCoord.z : (oalpha * gl_FragCoord.z);
#endif
}
