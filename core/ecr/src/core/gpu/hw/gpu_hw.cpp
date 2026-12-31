#include "core/gpu/hw/gpu_hw.h"
#include "common/io/state_wrapper.h"
#include "common/util/log.h"
#include "core/cpu/cpu_core.h"
#include "core/cpu/pgxp.h"
#include "core/gpu/sw/gpu_sw_backend.h"
#include "core/gpu/texture_replacements.h"
#include "core/system/debug_stats.h"
#include "core/system/settings.h"
#include "core/system/system.h"
#include <algorithm>
#include <arm_neon.h>
#include <cmath>
#include <cstring>
#include <tuple>
Log_SetChannel(GPU_HW);
#define IS_POW2(value) (((value) & ((value) - 1)) == 0)

template<typename T>
ALWAYS_INLINE static constexpr std::tuple<T, T> MinMax(T v1, T v2)
{
  if (v1 > v2)
    return std::tie(v2, v1);
  return std::tie(v1, v2);
}


ALWAYS_INLINE static bool ShouldUseUVLimits()
{
  // UV limits only exist to bound perspective-corrected texture coordinates.
  // Geometry correction alone leaves UVs affine (valid_w is driven by texture
  // correction), and clamping those to the polygon's raw coordinate range
  // samples the wrong palette entries when a polygon's UVs wrap or span a page
  // boundary - characters end up with another texture's CLUT. Texture
  // filtering still needs the limits so it cannot bleed outside the texture.
  return (g_settings.gpu_pgxp_enable && g_settings.gpu_pgxp_texture_correction) ||
         g_settings.gpu_texture_filter != GPUTextureFilter::Nearest;
}

ALWAYS_INLINE static uint32_t GetPGXPInterpolationFlags()
{
  return g_settings.gpu_pgxp_enable ? ((g_settings.gpu_pgxp_texture_correction ? 1u : 0u) |
                                       (g_settings.gpu_pgxp_color_correction ? 2u : 0u)) : 0u;
}

GPU_HW::GPU_HW(uint32_t page_array_layers)
  : GPU(), m_page_layers(page_array_layers, GPUTexturePageLayers::MAX_ARRAYS, NEUTRAL_LAYER + 1u)
{
  m_vram_ptr = m_vram_shadow.data();
}

GPU_HW::~GPU_HW()
{
  if (m_sw_renderer)
  {
    m_sw_renderer->Shutdown();
    m_sw_renderer.reset();
  }
}

GPUTextureFilter GPU_HW::GetTextureFilter() const
{
  const GPUTextureFilter filter = g_settings.gpu_texture_filter;
  return (m_supports_dual_source_blend || !TextureFilterRequiresDualSourceBlend(filter)) ?
           filter :
           GPUTextureFilter::BilinearBinAlpha;
}

bool GPU_HW::Initialize(HostDisplay* host_display)
{
  if (!GPU::Initialize(host_display))
    return false;

  // Texture packs are matched with the CPU-side copy of VRAM.
  g_texture_replacements.SetVRAM(m_vram_shadow.data());

  m_resolution_scale = CalculateResolutionScale();
  UpdateReplacementScaleLimit();
  m_multisamples = std::min(g_settings.gpu_multisamples, m_max_multisamples);
  m_render_api = host_display->GetRenderAPI();
  m_per_sample_shading = g_settings.gpu_per_sample_shading && m_supports_per_sample_shading;
  m_true_color = g_settings.UsingTrueColor();
  m_scaled_dithering = g_settings.UsingScaledDithering() && !m_true_color;
  m_texture_filtering = GetTextureFilter();
  m_using_uv_limits = ShouldUseUVLimits();
  m_chroma_smoothing = g_settings.gpu_24bit_chroma_smoothing;
  m_downsample_mode = GetDownsampleMode(m_resolution_scale);
  m_shader_precompile_mode = g_settings.gpu_shader_precompile_mode;

  if (m_multisamples != g_settings.gpu_multisamples)
  {
    g_host_interface->AddFormattedOSDMessage(
      20.0f, g_host_interface->TranslateString("OSDMessage", "%ux MSAA is not supported, using %ux instead."),
      g_settings.gpu_multisamples, m_multisamples);
  }
  if (!m_per_sample_shading && g_settings.gpu_per_sample_shading)
  {
    g_host_interface->AddOSDMessage(
      g_host_interface->TranslateStdString("OSDMessage", "SSAA is not supported, using MSAA instead."), 20.0f);
  }
  if (!m_supports_adaptive_downsampling && g_settings.gpu_resolution_scale > 1 &&
      g_settings.gpu_downsample_mode == GPUDownsampleMode::Adaptive)
  {
    g_host_interface->AddOSDMessage(
      g_host_interface->TranslateStdString(
        "OSDMessage", "Adaptive downsampling is not supported with the current renderer, using box filter instead."),
      20.0f);
  }

  m_pgxp_depth_buffer = g_settings.UsingPGXPDepthBuffer();

  // Seed the per-session cbuffer fields. m_batch_ubo_dirty defaults
  // to true so the first FlushRender uploads these; subsequent
  // sessions update them in UpdateHWSettings below.
  m_batch_ubo_data.u_resolution_scale = m_resolution_scale;
  m_batch_ubo_data.u_true_color = m_true_color ? 1u : 0u;
  m_batch_ubo_data.u_scaled_dithering = m_scaled_dithering ? 1u : 0u;
  m_batch_ubo_data.u_pgxp_depth = m_pgxp_depth_buffer ? 1u : 0u;
  m_batch_ubo_data.u_uv_limits = m_using_uv_limits ? 1u : 0u;
  m_batch_ubo_data.u_pgxp_interpolation = GetPGXPInterpolationFlags();

  UpdateSoftwareRenderer(false);

  return true;
}

void GPU_HW::Reset(bool clear_vram)
{
  g_texture_replacements.InvalidatePendingVRAMWriteReplacements(0, 0, VRAM_WIDTH, VRAM_HEIGHT);
  GPU::Reset(clear_vram);
  // SoftReset may have completed a partial upload before the framebuffer is
  // cleared. Its deferred replacement must not survive this reset either.
  g_texture_replacements.InvalidatePendingVRAMWriteReplacements(0, 0, VRAM_WIDTH, VRAM_HEIGHT);

  m_batch_current_vertex_ptr = m_batch_start_vertex_ptr;

  m_vram_shadow.fill(0);
  m_vram_shadow_dirty_pages = clear_vram ? 0u : UINT32_C(0xFFFFFFFF);
  BumpVRAMPageRevisions(0, VRAM_WIDTH, 0, VRAM_HEIGHT);
  if (m_sw_renderer)
    m_sw_renderer->Reset(clear_vram);

  m_batch = {};
  m_batch_ubo_data = {};
  m_batch_page_array = GPUTexturePageLayers::NO_ARRAY;

  // Re-seed the per-session cbuffer fields that the line above just
  // zeroed. These three settings live in the batch UBO but are owned
  // by Initialize / UpdateHWSettings, not by the per-draw SetDrawMode
  // path - if they stay at zero, the next FlushRender uploads
  // u_resolution_scale = 0, and every shader expression involving
  // RESOLUTION_SCALE (which the cbuffer-refactor patch macro-aliased
  // to u_resolution_scale) divides by zero. Concretely, RCP_VRAM_SIZE
  // = float2(1.0) / float2(uint2(1024, 512) * 0u) = INF, every
  // textured fragment samples at (INF, INF), every palette lookup
  // hits palette index 0 (transparent), every text glyph is
  // discarded. Untextured polygons render fine because their FS
  // never touches RESOLUTION_SCALE.
  //
  // The original Reset's zero-init was safe pre-refactor because all
  // batch UBO fields were per-draw-owned (texture window, alpha
  // factors, interlace field, mask bit) and got refilled before the
  // next FlushRender. The per-session fields break that invariant,
  // so we restore them explicitly here.
  m_batch_ubo_data.u_resolution_scale = m_resolution_scale;
  m_batch_ubo_data.u_true_color = m_true_color ? 1u : 0u;
  m_batch_ubo_data.u_scaled_dithering = m_scaled_dithering ? 1u : 0u;
  m_batch_ubo_data.u_pgxp_depth = m_pgxp_depth_buffer ? 1u : 0u;
  m_batch_ubo_data.u_uv_limits = m_using_uv_limits ? 1u : 0u;
  m_batch_ubo_data.u_pgxp_interpolation = GetPGXPInterpolationFlags();

  m_batch_ubo_dirty = true;
  InvalidateMaskDepth();

  SetFullVRAMDirtyRectangle();
}

bool GPU_HW::DoState(StateWrapper& sw, HostDisplayTexture** host_texture, bool update_display)
{
  if (sw.IsReading())
    m_batch_current_vertex_ptr = m_batch_start_vertex_ptr;
  if (!GPU::DoState(sw, host_texture, false))
    return false;

  if (host_texture)
  {
    if (m_sw_renderer && sw.IsWriting())
    {
      m_sw_renderer->Sync(false);
      std::memcpy(m_vram_shadow.data(), m_sw_renderer->GetVRAM(), VRAM_WIDTH * VRAM_HEIGHT * sizeof(uint16_t));
    }
    sw.DoBytes(m_vram_shadow.data(), VRAM_WIDTH * VRAM_HEIGHT * sizeof(uint16_t));
    sw.Do(&m_vram_shadow_dirty_pages);
    m_texture_page_cache.DoState(sw);
    if (sw.HasError())
      return false;
    if (m_sw_renderer && sw.IsReading())
      std::memcpy(m_sw_renderer->GetVRAM(), m_vram_shadow.data(), VRAM_WIDTH * VRAM_HEIGHT * sizeof(uint16_t));
  }

  if (host_texture && !g_texture_replacements.DoMemoryState(sw))
    return false;

  // invalidate the whole VRAM read texture when loading state
  if (sw.IsReading())
  {
    m_batch_current_vertex_ptr = m_batch_start_vertex_ptr;
    if (!host_texture)
      m_vram_shadow_dirty_pages = 0; // all of it was just uploaded
    BumpVRAMPageRevisions(0, VRAM_WIDTH, 0, VRAM_HEIGHT);
    SetFullVRAMDirtyRectangle();
    InvalidateMaskDepth();
    if (update_display)
      UpdateDisplay();
  }

  return true;
}

void GPU_HW::UpdateHWSettings(bool* framebuffer_changed, bool* shaders_changed,
                              bool* only_dim_changed, bool* downsample_changed,
                              bool* shader_source_changed, bool* display_only_source_changed)
{
  const uint32_t resolution_scale = CalculateResolutionScale();
  const uint32_t multisamples = std::min(m_max_multisamples, g_settings.gpu_multisamples);
  const bool per_sample_shading = g_settings.gpu_per_sample_shading && m_supports_per_sample_shading;
  const GPUDownsampleMode downsample_mode = GetDownsampleMode(resolution_scale);
  const bool use_uv_limits = ShouldUseUVLimits();
  const GPUTextureFilter texture_filter = GetTextureFilter();

  *framebuffer_changed =
    (m_resolution_scale != resolution_scale || m_multisamples != multisamples ||
     // Downsample mode only changes framebuffer dimensions when Adaptive is
     // involved (Adaptive uses VRAM_WIDTH * res_scale for the display
     // texture and creates an additional weight texture; Disabled and Box
     // both use GPU_MAX_DISPLAY_WIDTH * res_scale and only differ in
     // whether the downsample texture / framebuffer chain exists at all).
     // The backend's UpdateSettings handler picks up the Disabled <-> Box
     // and other non-Adaptive downsample transitions via the dedicated
     // downsample_changed out-parameter below, which does NOT trigger the
     // full ReadVRAM -> CreateFramebuffer -> UpdateVRAM round-trip.
     (m_downsample_mode != downsample_mode &&
      (m_downsample_mode == GPUDownsampleMode::Adaptive || downsample_mode == GPUDownsampleMode::Adaptive)));

  // Split the shader-affecting setting comparison into "cache-
  // dimensioned settings changed" and "non-dimensioned settings
  // changed". A change confined to dimensioned settings can be
  // served by a backend that keeps a per-(filter, true_color,
  // scaled_dithering) sub-cube of batch pipelines populated across
  // toggles - the previous sub-cube's PSOs are still valid and
  // reachable, so DestroyPipelines can be skipped and
  // CompilePipelines just lazy-populates the new sub-cube on top of
  // whatever was already there. Any non-dimensioned change
  // (resolution scale, MSAA, per-sample shading, UV limits, chroma
  // smoothing, PGXP depth, precompile mode)
  // flips per-session spec constants or structural SPIR-V blob
  // choice applied to EVERY sub-cube and therefore requires a full
  // flush.
  //
  // Downsample mode is intentionally NOT in either diff list - it
  // does not affect the batch matrix at all (no spec const, no
  // structural SPIR-V choice). Downsample mode transitions are
  // surfaced separately via downsample_changed and serviced by the
  // backend without touching the batch pipeline cache.
  //
  // GPUTextureFilter, m_true_color and m_scaled_dithering are the
  // three settings the Vulkan backend currently dimensions over.
  // The set may extend to other 2-value spec consts in the future
  // without changing this API.
  const bool true_color = g_settings.UsingTrueColor();
  const bool scaled_dithering = g_settings.UsingScaledDithering() && !true_color;
  const bool filter_diff           = (m_texture_filtering != texture_filter);
  const bool true_color_diff       = (m_true_color != true_color);
  const bool scaled_dithering_diff = (m_scaled_dithering != scaled_dithering);
  const bool dim_diff              = filter_diff || true_color_diff || scaled_dithering_diff;
  const bool non_dim_diff =
    (m_resolution_scale != resolution_scale || m_multisamples != multisamples ||
     m_per_sample_shading != per_sample_shading ||
     m_chroma_smoothing != g_settings.gpu_24bit_chroma_smoothing ||
     m_pgxp_depth_buffer != g_settings.UsingPGXPDepthBuffer() ||
     m_shader_precompile_mode != g_settings.gpu_shader_precompile_mode);
  *shaders_changed = dim_diff || non_dim_diff;
  if (only_dim_changed)
    *only_dim_changed = dim_diff && !non_dim_diff;
  if (downsample_changed)
    *downsample_changed = (m_downsample_mode != downsample_mode);

  // shader_source_changed: the narrower "GLSL source string
  // actually changed" signal. Set true only when a setting that the
  // shader generator bakes into the emitted source has flipped.
  // Excludes the three per-session settings routed through the batch
  // UBO by 7b575a3 (resolution_scale, true_color, scaled_dithering) -
  // toggling those is a single 4-byte cbuffer write on the next
  // FlushRender and costs zero shader compilation on OpenGL, which
  // gates its CompilePrograms round trip on this signal so a
  // cbuffer-only flip becomes a no-op for shader state. Vulkan
  // dimensions its batch pipeline cache over (filter, true_color,
  // scaled_dithering) via spec consts and gates on the broader
  // shaders_changed above instead - those three settings flip
  // shaders_changed without flipping shader_source_changed, and
  // Vulkan's only_dim_changed branch handles them via the dim cache
  // lazy-populate path.
  //
  // Even on OpenGL, where the three cbuffer-routed settings cost zero,
  // only_dim_changed inside shader_source_changed still picks out the
  // filter-only case (the backend has its own filter dim cache) so a
  // filter toggle preserves the previous filter's sub-cube of batch
  // programs instead of throwing it away.
  //
  // chroma_smoothing stays in here because it does change the display
  // FS source string on OpenGL (GenerateDisplayFragmentShader).
  // shader_precompile_mode stays in here because flipping from
  // Disabled to Enabled is the request to walk the whole matrix
  // synchronously now - the work is in CompilePipelines, not in
  // shader source, so the existing destroy-and-rebuild path is the
  // right hook even though no source actually changed.
  if (shader_source_changed)
  {
    *shader_source_changed =
      (m_texture_filtering != texture_filter) ||
      (m_multisamples != multisamples) ||
      (m_per_sample_shading != per_sample_shading) ||
      (m_chroma_smoothing != g_settings.gpu_24bit_chroma_smoothing) ||
      (m_pgxp_depth_buffer != g_settings.UsingPGXPDepthBuffer()) ||
      (m_shader_precompile_mode != g_settings.gpu_shader_precompile_mode);
  }

  // display_only_source_changed: true when shader_source_changed
  // fired SOLELY because chroma_smoothing flipped, and every other
  // shader-source-affecting setting stayed put. chroma_smoothing
  // is the one setting in the shader_source_changed set that
  // never reaches the batch matrix or the VRAM ops PSOs - it's a
  // DefineMacro in GenerateDisplayFragmentShader only, see
  // gpu_hw_shadergen.cpp:1056. Splitting it out lets a backend
  // service a chroma toggle by invalidating just the 6-slot
  // display PSO cache and letting it lazy-fault on the next
  // UpdateDisplay, instead of throwing away the 1164-PSO batch
  // matrix and 12-or-so non-batch VRAM ops PSOs that don't care.
  //
  // The non-batch / batch split here is asymmetric on purpose:
  // multisamples / per_sample_shading also affect non-batch PSOs
  // (VRAM fill / copy / write / update depth) so a
  // 'non-batch source changed' signal
  // wouldn't carve out a clean partial-rebuild path the way
  // chroma_smoothing does. shader_precompile_mode is similarly
  // excluded here - a precompile mode flip is a request to walk
  // the matrix synchronously NOW, which the full
  // DestroyPipelines + CompilePipelines path handles correctly
  // and a display-only clear obviously does not.
  if (display_only_source_changed)
  {
    const bool chroma_diff = (m_chroma_smoothing != g_settings.gpu_24bit_chroma_smoothing);
    const bool other_source_diff =
      (m_texture_filtering != texture_filter) ||
      (m_multisamples != multisamples) ||
      (m_per_sample_shading != per_sample_shading) ||
      (m_pgxp_depth_buffer != g_settings.UsingPGXPDepthBuffer()) ||
      (m_shader_precompile_mode != g_settings.gpu_shader_precompile_mode);
    *display_only_source_changed = chroma_diff && !other_source_diff;
  }

  m_resolution_scale = resolution_scale;
  UpdateReplacementScaleLimit();
  m_multisamples = multisamples;
  m_per_sample_shading = per_sample_shading;
  m_true_color = true_color;
  m_scaled_dithering = scaled_dithering;
  m_texture_filtering = texture_filter;
  m_using_uv_limits = use_uv_limits;
  m_chroma_smoothing = g_settings.gpu_24bit_chroma_smoothing;
  m_downsample_mode = downsample_mode;
  m_shader_precompile_mode = g_settings.gpu_shader_precompile_mode;

  // Push per-session cbuffer fields into the batch UBO. These three
  // settings used to drive shader recompiles on every flip; they now
  // ride the existing per-session UBO upload that already runs on
  // m_batch_ubo_dirty. Setting the flag here ensures the next
  // FlushRender picks up the new values before any draw uses them.
  // Toggling these settings is effectively free at the shader cache
  // level on OpenGL, and on Vulkan it
  // reduces redundant spec const churn.
  m_batch_ubo_data.u_resolution_scale = m_resolution_scale;
  m_batch_ubo_data.u_true_color = m_true_color ? 1u : 0u;
  m_batch_ubo_data.u_scaled_dithering = m_scaled_dithering ? 1u : 0u;
  m_batch_ubo_data.u_uv_limits = m_using_uv_limits ? 1u : 0u;
  m_batch_ubo_data.u_pgxp_interpolation = GetPGXPInterpolationFlags();
  m_batch_ubo_dirty = true;

  if (m_pgxp_depth_buffer != g_settings.UsingPGXPDepthBuffer())
  {
    m_pgxp_depth_buffer = g_settings.UsingPGXPDepthBuffer();
    m_batch.use_depth_buffer = false;
    InvalidateMaskDepth();
    if (m_pgxp_depth_buffer)
      ClearDepthBuffer();
    // The VS reads u_pgxp_depth from the batch UBO to select between
    // a_pos.z and a_pos.w as the depth source. The dirty bit is
    // already set in the bulk push above (line 336), so this update
    // rides the existing upload at the next FlushRender. The FS
    // still recompiles on this flip because PGXP_DEPTH gates
    // SV_Depth in the FS entry-point signature - shader_source_changed
    // upstream of this block has already triggered the rebuild path,
    // and the new shadergen state will pick up the fresh
    // m_pgxp_depth value when it generates the new FS source.
    m_batch_ubo_data.u_pgxp_depth = m_pgxp_depth_buffer ? 1u : 0u;
  }

  UpdateSoftwareRenderer(true);
}

static uint32_t PreviousPow2(uint32_t value)
{
  value |= (value >> 1);
  value |= (value >> 2);
  value |= (value >> 4);
  value |= (value >> 8);
  value |= (value >> 16);
  return value - (value >> 1);
}

uint32_t GPU_HW::CalculateResolutionScale() const
{
  uint32_t scale;
  if (g_settings.gpu_resolution_scale != 0)
    scale = std::clamp<uint32_t>(g_settings.gpu_resolution_scale, 1, m_max_resolution_scale);
  else
  {
    // Auto scaling. When the system is starting and all borders crop is enabled, the registers are zero, and
    // display_height therefore is also zero. Use the default size from the region in this case.
    const int32_t height = (m_crtc_state.display_height != 0) ?
                         static_cast<int32_t>(m_crtc_state.display_height) :
                         (m_console_is_pal ? (PAL_VERTICAL_ACTIVE_END - PAL_VERTICAL_ACTIVE_START) :
                                             (NTSC_VERTICAL_ACTIVE_END - NTSC_VERTICAL_ACTIVE_START));
    const int32_t preferred_scale =
      static_cast<int32_t>(std::ceil(static_cast<float>(m_host_display->GetWindowHeight()) / height));
    scale = static_cast<uint32_t>(std::clamp<int32_t>(preferred_scale, 1, m_max_resolution_scale));
  }
  if (g_settings.gpu_downsample_mode == GPUDownsampleMode::Adaptive && m_supports_adaptive_downsampling && scale > 1 &&
      !(IS_POW2(scale)))
    return PreviousPow2(scale);
  return scale;
}

GPUDownsampleMode GPU_HW::GetDownsampleMode(uint32_t resolution_scale) const
{
  if (resolution_scale == 1)
    return GPUDownsampleMode::Disabled;

  if (g_settings.gpu_downsample_mode == GPUDownsampleMode::Adaptive)
    return m_supports_adaptive_downsampling ? GPUDownsampleMode::Adaptive : GPUDownsampleMode::Box;

  return g_settings.gpu_downsample_mode;
}


uint32_t GPU_HW::GetFlippedQuadTexcoordOffset(const BatchVertex* vertices, const uint16_t* texcoords)
{
  // Taken from beetle-psx gpu_polygon.cpp
  // For X/Y flipped 2D sprites, PSX games rely on a very specific rasterization behavior. If U or V is decreasing in X
  // or Y, and we use the provided U/V as is, we will sample the wrong texel as interpolation covers an entire pixel,
  // while PSX samples its interpolation essentially in the top-left corner and splats that interpolant across the
  // entire pixel. While we could emulate this reasonably well in native resolution by shifting our vertex coords by
  // 0.5, this breaks in upscaling scenarios, because we have several samples per native sample and we need NN rules to
  // hit the same UV every time. One approach here is to use interpolate at offset or similar tricks to generalize the
  // PSX interpolation patterns, but the problem is that vertices sharing an edge will no longer see the same UV (due to
  // different plane derivatives), we end up sampling outside the intended boundary and artifacts are inevitable, so the
  // only case where we can apply this fixup is for "sprites" or similar which should not share edges, which leads to
  // this unfortunate code below.

  // It might be faster to do more direct checking here, but the code below handles primitives in any order and
  // orientation, and is far more SIMD-friendly if needed.
  const int32_t u[3] = {texcoords[0] & 0xFF, texcoords[1] & 0xFF, texcoords[2] & 0xFF};
  const int32_t v[3] = {texcoords[0] >> 8, texcoords[1] >> 8, texcoords[2] >> 8};
  const float abx = vertices[1].x - vertices[0].x;
  const float aby = vertices[1].y - vertices[0].y;
  const float bcx = vertices[2].x - vertices[1].x;
  const float bcy = vertices[2].y - vertices[1].y;
  const float cax = vertices[0].x - vertices[2].x;
  const float cay = vertices[0].y - vertices[2].y;

  // Compute static derivatives, just assume W is uniform across the primitive and that the plane equation remains the
  // same across the quad. (which it is, there is no Z.. yet).
  const float dudx = -aby * static_cast<float>(u[2]) - bcy * static_cast<float>(u[0]) -
                     cay * static_cast<float>(u[1]);
  const float dvdx = -aby * static_cast<float>(v[2]) - bcy * static_cast<float>(v[0]) -
                     cay * static_cast<float>(v[1]);
  const float dudy = +abx * static_cast<float>(u[2]) + bcx * static_cast<float>(u[0]) +
                     cax * static_cast<float>(u[1]);
  const float dvdy = +abx * static_cast<float>(v[2]) + bcx * static_cast<float>(v[0]) +
                     cax * static_cast<float>(v[1]);
  const float area = bcx * cay - bcy * cax;

  // Detect and reject any triangles with 0 size texture area
  const int32_t texArea = (u[1] - u[0]) * (v[2] - v[0]) -
                      (u[2] - u[0]) * (v[1] - v[0]);

  // Leverage PGXP to further avoid 3D polygons that just happen to align this way after projection
  const bool is_3d = (vertices[0].w != vertices[1].w || vertices[0].w != vertices[2].w);

  // Shouldn't matter as degenerate primitives will be culled anyways.
  if (area == 0.0f || texArea == 0 || is_3d)
    return 0;

  // Use floats here as it'll be faster than integer divides.
  const float rcp_area = 1.0f / area;
  const float dudx_area = dudx * rcp_area;
  const float dudy_area = dudy * rcp_area;
  const float dvdx_area = dvdx * rcp_area;
  const float dvdy_area = dvdy * rcp_area;
  const bool neg_dudx = dudx_area < 0.0f;
  const bool neg_dudy = dudy_area < 0.0f;
  const bool neg_dvdx = dvdx_area < 0.0f;
  const bool neg_dvdy = dvdy_area < 0.0f;
  const bool zero_dudx = dudx_area == 0.0f;
  const bool zero_dudy = dudy_area == 0.0f;
  const bool zero_dvdx = dvdx_area == 0.0f;
  const bool zero_dvdy = dvdy_area == 0.0f;

  // If we have negative dU or dV in any direction, increment the U or V to work properly with nearest-neighbor in
  // this impl. If we don't have 1:1 pixel correspondence, this creates a slight "shift" in the sprite, but we
  // guarantee that we don't sample garbage at least. Overall, this is kinda hacky because there can be legitimate,
  // rare cases where 3D meshes hit this scenario, and a single texel offset can pop in, but this is way better than
  // having borked 2D overall.
  //
  // TODO: If perf becomes an issue, we can probably SIMD the 8 comparisons above,
  // create an 8-bit code, and use a LUT to get the offsets.
  // Case 1: U is decreasing in X, but no change in Y.
  // Case 2: U is decreasing in Y, but no change in X.
  // Case 3: V is decreasing in X, but no change in Y.
  // Case 4: V is decreasing in Y, but no change in X.
  uint32_t offset = 0;
  if ((neg_dudx && zero_dudy) || (neg_dudy && zero_dudx))
    offset |= UINT32_C(1);
  if ((neg_dvdx && zero_dvdy) || (neg_dvdy && zero_dvdx))
    offset |= UINT32_C(1) << 16;
  return offset;
}

void GPU_HW::SetBatchDepthBuffer(bool enabled)
{
  if (GetBatchVertexCount() > 0)
  {
    FlushRender();
    EnsureVertexBufferSpaceForCurrentCommand();
  }
  m_batch.use_depth_buffer = enabled;
}

void GPU_HW::CheckForDepthClear(const BatchVertex* vertices, uint32_t num_vertices)
{
  float average_z;
  if (num_vertices == 3)
    average_z = std::min((vertices[0].w + vertices[1].w + vertices[2].w) / 3.0f, 1.0f);
  else
    average_z = std::min((vertices[0].w + vertices[1].w + vertices[2].w + vertices[3].w) / 4.0f, 1.0f);

  if ((average_z - m_last_depth_z) >= g_settings.gpu_pgxp_depth_clear_threshold)
  {
    if (GetBatchVertexCount() > 0)
    {
      FlushRender();
      EnsureVertexBufferSpaceForCurrentCommand();
    }

    ClearDepthBuffer();
  }

  m_last_depth_z = average_z;
}

uint32_t GPU_HW::GetAdaptiveDownsamplingMipLevels() const
{
  uint32_t levels = 0;
  uint32_t current_width = VRAM_WIDTH * m_resolution_scale;
  while (current_width >= VRAM_WIDTH)
  {
    levels++;
    current_width /= 2;
  }

  return levels;
}

GPU_HW::SmoothingUBOData GPU_HW::GetSmoothingUBO(uint32_t level, uint32_t left, uint32_t top, uint32_t width, uint32_t height, uint32_t tex_width,
                                                 uint32_t tex_height) const
{
  const float rcp_width = 1.0f / static_cast<float>(tex_width >> level);
  const float rcp_height = 1.0f / static_cast<float>(tex_height >> level);

  SmoothingUBOData data;
  data.min_uv[0] = static_cast<float>(left >> level) * rcp_width;
  data.min_uv[1] = static_cast<float>(top >> level) * rcp_height;
  data.max_uv[0] = static_cast<float>((left + width) >> level) * rcp_width;
  data.max_uv[1] = static_cast<float>((top + height) >> level) * rcp_height;
  data.rcp_size[0] = rcp_width;
  data.rcp_size[1] = rcp_height;

  return data;
}

void GPU_HW::DrawLine(float x0, float y0, uint32_t col0, float x1, float y1, uint32_t col1, float depth,
                      uint32_t texpage)
{
  const float dx = x1 - x0;
  const float dy = y1 - y0;
  std::array<BatchVertex, 4> output;
  if (dx == 0.0f && dy == 0.0f)
  {
    // Degenerate, render a point.
    output[0].Set(x0, y0, depth, 1.0f, col0, texpage, 0, 0);
    output[1].Set(x0 + 1.0f, y0, depth, 1.0f, col0, texpage, 0, 0);
    output[2].Set(x1, y1 + 1.0f, depth, 1.0f, col0, texpage, 0, 0);
    output[3].Set(x1 + 1.0f, y1 + 1.0f, depth, 1.0f, col0, texpage, 0, 0);
  }
  else
  {
    const float abs_dx = std::fabs(dx);
    const float abs_dy = std::fabs(dy);
    float fill_dx, fill_dy;
    float dxdk, dydk;
    float pad_x0 = 0.0f;
    float pad_x1 = 0.0f;
    float pad_y0 = 0.0f;
    float pad_y1 = 0.0f;

    // Check for vertical or horizontal major lines.
    // When expanding to a rect, do so in the appropriate direction.
    // FIXME: This scheme seems to kinda work, but it seems very hard to find a method
    // that looks perfect on every game.
    // Vagrant Story speech bubbles are a very good test case here!
    if (abs_dx > abs_dy)
    {
      fill_dx = 0.0f;
      fill_dy = 1.0f;
      dxdk = 1.0f;
      dydk = dy / abs_dx;

      if (dx > 0.0f)
      {
        // Right
        pad_x1 = 1.0f;
        pad_y1 = dydk;
      }
      else
      {
        // Left
        pad_x0 = 1.0f;
        pad_y0 = -dydk;
      }
    }
    else
    {
      fill_dx = 1.0f;
      fill_dy = 0.0f;
      dydk = 1.0f;
      dxdk = dx / abs_dy;

      if (dy > 0.0f)
      {
        // Down
        pad_y1 = 1.0f;
        pad_x1 = dxdk;
      }
      else
      {
        // Up
        pad_y0 = 1.0f;
        pad_x0 = -dxdk;
      }
    }

    const float ox0 = x0 + pad_x0;
    const float oy0 = y0 + pad_y0;
    const float ox1 = x1 + pad_x1;
    const float oy1 = y1 + pad_y1;

    output[0].Set(ox0, oy0, depth, 1.0f, col0, texpage, 0, 0);
    output[1].Set(ox0 + fill_dx, oy0 + fill_dy, depth, 1.0f, col0, texpage, 0, 0);
    output[2].Set(ox1, oy1, depth, 1.0f, col1, texpage, 0, 0);
    output[3].Set(ox1 + fill_dx, oy1 + fill_dy, depth, 1.0f, col1, texpage, 0, 0);
  }

  AddVertex(output[0]);
  AddVertex(output[1]);
  AddVertex(output[2]);
  AddVertex(output[3]);
  AddVertex(output[2]);
  AddVertex(output[1]);
}

void GPU_HW::WrapPolygonVertices(BatchVertex* vertices, std::array<int32_t, 2>* native_positions, uint32_t num_vertices)
{
  // The GPU has 11 bits for a position. The host has more, so all of the vertices have to be moved.
  for (uint32_t axis = 0; axis < 2; axis++)
  {
    const int32_t shift = native_positions[0][axis] - TruncateGPUVertexPosition(native_positions[0][axis]);
    bool same = true;
    for (uint32_t i = 1; i < num_vertices; i++)
      same &= (native_positions[i][axis] - TruncateGPUVertexPosition(native_positions[i][axis])) == shift;

    if (!same || shift == 0)
      continue;

    for (uint32_t i = 0; i < num_vertices; i++)
    {
      native_positions[i][axis] -= shift;
      (axis == 0 ? vertices[i].x : vertices[i].y) -= static_cast<float>(shift);
    }
  }
}

void GPU_HW::LoadVertices()
{
  if (m_GPUSTAT.check_mask_before_draw)
    m_current_depth++;

  const uint32_t* words = m_draw_words;
  const GPURenderCommand rc{m_render_command.bits};
  const bool untextured = !rc.IsTexturingEnabled();
  uint32_t texpage;
  if (m_batch_page_array != GPUTexturePageLayers::NO_ARRAY || untextured)
  {
    // Also in a batch that has no textures yet, see MixWithBatch().
    const GPUTransparencyMode transparency_mode =
      rc.transparency_enable ? m_draw_mode.mode_reg.transparency_mode : GPUTransparencyMode::Disabled;
    texpage = untextured ? BatchVertex::PackUntexturedPrimitive(transparency_mode) :
                           BatchVertex::PackPagePrimitive(m_found_page.layer, transparency_mode,
                                                          m_draw_mode.texture_window_value);
  }
  else
  {
    texpage = static_cast<uint32_t>(m_draw_mode.mode_reg.bits) | (static_cast<uint32_t>(m_draw_mode.palette_reg) << 16);
  }
  // A raw texture is one with a vertex colour that changes nothing.
  static constexpr uint32_t NEUTRAL_COLOR = 0x808080;
  const bool raw_texture = !untextured && rc.raw_texture_enable;
  uint8_t page_features =
    untextured ? (rc.transparency_enable ? BATCH_HAS_UNTEXTURED : BATCH_HAS_MODULATED) :
                 static_cast<uint8_t>(((m_draw_mode.texture_window_value & TEXTURE_WINDOW_MASK_BITS) ? BATCH_HAS_WINDOW : 0u) |
                                      (raw_texture ? 0u : BATCH_HAS_MODULATED));
  // Without the limits a sample can be outside of the primitive.
  const bool may_move_window = (page_features & BATCH_HAS_WINDOW) && m_batch_page_array != GPUTexturePageLayers::NO_ARRAY &&
                               (m_using_uv_limits || !IsUsingMultisampling());
  const auto move_window = [&](uint32_t min_u, uint32_t max_u, uint32_t min_v, uint32_t max_v) {
    uint32_t offset = 0;
    if (may_move_window && GetTextureWindowOffset(min_u, max_u, min_v, max_v, &offset))
    {
      texpage &= BatchVertex::PAGE_PRIMITIVE_WITHOUT_WINDOW;
      page_features &= static_cast<uint8_t>(~BATCH_HAS_WINDOW);
    }
    return offset;
  };
  const float depth = m_pgxp_depth_buffer ? 1.f : GetCurrentNormalizedVertexDepth();

  switch (rc.primitive)
  {
    case GPUPrimitive::Polygon:
    {
      // The vertices are copied in halves of 16 bytes, so they are written in these as well. The CPU has to wait when it
      // reads something that it has just written in smaller pieces.
      uint16_t native_texcoords[4];
      uint32_t colors[4];
      const bool shaded = rc.shading_enable;
      const bool textured = rc.texture_enable;
      const bool pgxp = (m_draw_precise_vertices != nullptr);

      const uint32_t num_vertices = rc.quad_polygon ? 4 : 3;
      const float32x2_t depth_and_one = vset_lane_f32(1.0f, vdup_n_f32(depth), 1);
      std::array<BatchVertex, 4> vertices;
      std::array<std::array<int32_t, 2>, 4> native_vertex_positions;
      uint64_t all_texcoords = 0;
      bool valid_geometry_depth = true;
      bool out_of_range = false;
      colors[0] = rc.color_for_first_vertex;
      for (uint32_t i = 0; i < num_vertices; i++)
      {
        if (i > 0)
          colors[i] = shaded ? (*(words++) & UINT32_C(0x00FFFFFF)) : colors[0];
        const GPUVertexPosition vp{*(words++)};
        const uint16_t texcoord = textured ? static_cast<uint16_t>(*(words++)) : 0;
        const int32_t native_x = m_drawing_offset.x + vp.x;
        const int32_t native_y = m_drawing_offset.y + vp.y;
        native_vertex_positions[i][0] = native_x;
        native_vertex_positions[i][1] = native_y;
        out_of_range |= native_x != TruncateGPUVertexPosition(native_x) || native_y != TruncateGPUVertexPosition(native_y);
        native_texcoords[i] = texcoord;
        all_texcoords |= static_cast<uint64_t>(texcoord) << (i * 16);

        if (pgxp)
        {
          const PreciseVertex& precise = m_draw_precise_vertices[i];
          const float32x4_t position = vld1q_f32(&precise.x); // and w, has_depth
          vst1q_f32(&vertices[i].x, vsetq_lane_f32(depth, vcopyq_laneq_f32(position, 3, position, 2), 2));
          valid_geometry_depth &= (precise.has_depth != 0);
        }
        else
        {
          const int32x2_t native = vset_lane_s32(native_y, vdup_n_s32(native_x), 1);
          vst1q_f32(&vertices[i].x, vcombine_f32(vcvt_f32_s32(native), depth_and_one));
        }
      }
      if (pgxp)
      {
        const bool use_depth = m_pgxp_depth_buffer && valid_geometry_depth &&
                               ((m_batch.transparency_mode == GPUTransparencyMode::Disabled) ||
                                g_settings.gpu_pgxp_transparent_depth);
        if (m_batch.use_depth_buffer != use_depth)
          SetBatchDepthBuffer(use_depth);
        if (use_depth)
          CheckForDepthClear(vertices.data(), num_vertices);

        const bool disable_2d = !valid_geometry_depth && g_settings.gpu_pgxp_disable_2d;
        const bool keep_w = valid_geometry_depth &&
                            (g_settings.gpu_pgxp_texture_correction || g_settings.gpu_pgxp_color_correction);
        if (disable_2d || m_pgxp_depth_buffer || !keep_w)
        {
          for (uint32_t i = 0; i < num_vertices; i++)
          {
            float32x4_t position = vld1q_f32(&vertices[i].x);
            if (disable_2d)
            {
              position = vsetq_lane_f32(static_cast<float>(native_vertex_positions[i][0]), position, 0);
              position = vsetq_lane_f32(static_cast<float>(native_vertex_positions[i][1]), position, 1);
            }

            // Depth and interpolation are independent: an affine-textured
            // polygon can still occlude another polygon using its tracked Z.
            if (m_pgxp_depth_buffer)
              position = vsetq_lane_f32(valid_geometry_depth ? std::min(vgetq_lane_f32(position, 3), 1.f) : 1.f, position, 2);
            if (!keep_w)
              position = vsetq_lane_f32(1.f, position, 3);
            vst1q_f32(&vertices[i].x, position);
          }
        }
      }

      if (out_of_range)
        WrapPolygonVertices(vertices.data(), native_vertex_positions.data(), num_vertices);

      uint32_t texcoord_offset = (rc.quad_polygon && (m_resolution_scale > 1 || IsUsingMultisampling())) ?
                                         GetFlippedQuadTexcoordOffset(vertices.data(), native_texcoords) :
                                         0;

      // the fourth one of a triangle is the first again
      if (!rc.quad_polygon)
        all_texcoords |= all_texcoords << 48;
      const uint8x8_t texcoord_bytes = vcreate_u8(all_texcoords);
      const uint8x8_t all_u = vuzp1_u8(texcoord_bytes, texcoord_bytes);
      const uint8x8_t all_v = vuzp2_u8(texcoord_bytes, texcoord_bytes);
      const uint32_t min_u = vminv_u8(all_u), max_u = vmaxv_u8(all_u);
      const uint32_t min_v = vminv_u8(all_v), max_v = vmaxv_u8(all_v);

      const uint32_t flip_u = texcoord_offset & 0xFFFFu, flip_v = texcoord_offset >> 16;
      const uint32_t window_offset = move_window(min_u + flip_u, max_u + flip_u, min_v + flip_v, max_v + flip_v);
      texcoord_offset += window_offset;

      uint32_t uv_limits = 0xFFFF0000u;
      if (m_using_uv_limits && textured)
      {
        const uint32_t offset_v = ((texcoord_offset + min_u + (min_v << 16)) >> 16) - min_v; // the lower half can be negative
        const uint32_t offset_u = texcoord_offset - (offset_v << 16);
        uv_limits = BatchVertex::PackUVLimits(min_u + offset_u, max_u + offset_u - static_cast<uint32_t>(min_u != max_u),
                                              min_v + offset_v, max_v + offset_v - static_cast<uint32_t>(min_v != max_v));
      }

      for (uint32_t i = 0; i < num_vertices; i++)
      {
        const uint32_t texcoord =
          ((native_texcoords[i] & 0xFFu) | (static_cast<uint32_t>(native_texcoords[i] >> 8) << 16)) + texcoord_offset;
        const uint32_t color = raw_texture ? NEUTRAL_COLOR : colors[i];
        vst1q_u32(&vertices[i].color, vcombine_u32(vcreate_u32(color | (static_cast<uint64_t>(texpage) << 32)),
                                                   vcreate_u32(texcoord | (static_cast<uint64_t>(uv_limits) << 32))));
      }

      if (!IsDrawingAreaIsValid())
        return;

      PixelBounds bounds;
      if (pgxp)
      {
        float32x2_t least = vld1_f32(&vertices[0].x), most = least;
        for (uint32_t i = 1; i < num_vertices; i++)
        {
          const float32x2_t position = vld1_f32(&vertices[i].x);
          least = vmin_f32(least, position);
          most = vmax_f32(most, position);
        }
        bounds = PixelBounds::Make(vcvtm_s32_f32(least), vcvtp_s32_f32(most));
      }
      else
      {
        int32x2_t least = vld1_s32(native_vertex_positions[0].data()), most = least;
        for (uint32_t i = 1; i < num_vertices; i++)
        {
          const int32x2_t position = vld1_s32(native_vertex_positions[i].data());
          least = vmin_s32(least, position);
          most = vmax_s32(most, position);
        }
        bounds = PixelBounds::Make(least, most);
      }
      if (m_batch_area_differs)
        CheckDrawingArea(bounds);

      if (textured)
      {
        // the last ones belong to the edges that are not drawn
        CheckTexelsOverwritten(min_u, std::max(max_u, min_u + 1u) - 1u, min_v, std::max(max_v, min_v + 1u) - 1u);
      }

      // Cull polygons which are too large.
      const auto [min_x_12, max_x_12] = MinMax(native_vertex_positions[1][0], native_vertex_positions[2][0]);
      const auto [min_y_12, max_y_12] = MinMax(native_vertex_positions[1][1], native_vertex_positions[2][1]);
      const int32_t min_x = std::min(min_x_12, native_vertex_positions[0][0]);
      const int32_t max_x = std::max(max_x_12, native_vertex_positions[0][0]);
      const int32_t min_y = std::min(min_y_12, native_vertex_positions[0][1]);
      const int32_t max_y = std::max(max_y_12, native_vertex_positions[0][1]);

      if (NeedsTwoPassRendering())
      {
        const TwoPassShape triangles[2] = {TwoPassShape::Triangle(vertices[0], vertices[1], vertices[2]),
                                           rc.quad_polygon ? TwoPassShape::Triangle(vertices[2], vertices[1], vertices[3]) :
                                                             TwoPassShape()};
        BreakTwoPassBatchOnOverlap(triangles, rc.quad_polygon ? 2u : 1u);
      }

      AddToBatch(bounds, page_features); // now that nothing can end the batch
      const bool first_drawn = (max_x - min_x) < MAX_PRIMITIVE_WIDTH && (max_y - min_y) < MAX_PRIMITIVE_HEIGHT;
      if (first_drawn)
      {
        const uint32_t clip_left = static_cast<uint32_t>(std::clamp<int32_t>(min_x, m_drawing_area.left, m_drawing_area.right));
        const uint32_t clip_right = static_cast<uint32_t>(std::clamp<int32_t>(max_x, m_drawing_area.left, m_drawing_area.right)) + 1u;
        const uint32_t clip_top = static_cast<uint32_t>(std::clamp<int32_t>(min_y, m_drawing_area.top, m_drawing_area.bottom));
        const uint32_t clip_bottom =
          static_cast<uint32_t>(std::clamp<int32_t>(max_y, m_drawing_area.top, m_drawing_area.bottom)) + 1u;

        IncludeBatchDrawnRectangle(min_x, max_x, min_y, max_y);
        MarkVRAMShadowDirty(clip_left, clip_right, clip_top, clip_bottom);
        OnVRAMDrawnRectangle(clip_left, clip_right, clip_top, clip_bottom);

        std::memcpy(m_batch_current_vertex_ptr, vertices.data(), sizeof(BatchVertex) * 3);
        m_batch_current_vertex_ptr += 3;
      }

      // quads
      if (rc.quad_polygon)
      {
        const int32_t min_x_123 = std::min(min_x_12, native_vertex_positions[3][0]);
        const int32_t max_x_123 = std::max(max_x_12, native_vertex_positions[3][0]);
        const int32_t min_y_123 = std::min(min_y_12, native_vertex_positions[3][1]);
        const int32_t max_y_123 = std::max(max_y_12, native_vertex_positions[3][1]);

        // Cull polygons which are too large.
        if ((max_x_123 - min_x_123) < MAX_PRIMITIVE_WIDTH && (max_y_123 - min_y_123) < MAX_PRIMITIVE_HEIGHT)
        {
          // The halves of a sprite have the same bounds.
          if (!first_drawn || min_x_123 < min_x || max_x_123 > max_x || min_y_123 < min_y || max_y_123 > max_y)
          {
            const uint32_t clip_left =
              static_cast<uint32_t>(std::clamp<int32_t>(min_x_123, m_drawing_area.left, m_drawing_area.right));
            const uint32_t clip_right =
              static_cast<uint32_t>(std::clamp<int32_t>(max_x_123, m_drawing_area.left, m_drawing_area.right)) + 1u;
            const uint32_t clip_top =
              static_cast<uint32_t>(std::clamp<int32_t>(min_y_123, m_drawing_area.top, m_drawing_area.bottom));
            const uint32_t clip_bottom =
              static_cast<uint32_t>(std::clamp<int32_t>(max_y_123, m_drawing_area.top, m_drawing_area.bottom)) + 1u;

            IncludeBatchDrawnRectangle(min_x_123, max_x_123, min_y_123, max_y_123);
            MarkVRAMShadowDirty(clip_left, clip_right, clip_top, clip_bottom);
            OnVRAMDrawnRectangle(clip_left, clip_right, clip_top, clip_bottom);
          }

          AddVertex(vertices[2]);
          AddVertex(vertices[1]);
          AddVertex(vertices[3]);
        }
      }

      if (m_sw_renderer)
      {
        GPUBackendDrawPolygonCommand* cmd = m_sw_renderer->NewDrawPolygonCommand(num_vertices);
        FillDrawCommand(cmd, rc);

        for (uint32_t i = 0; i < num_vertices; i++)
        {
          GPUBackendDrawPolygonCommand::Vertex* vert = &cmd->vertices[i];
          vert->x = native_vertex_positions[i][0];
          vert->y = native_vertex_positions[i][1];
          vert->texcoord = native_texcoords[i];
          vert->color = colors[i];
        }

        m_sw_renderer->PushCommand(cmd);
      }
    }
    break;

    case GPUPrimitive::Rectangle:
    {
      const uint32_t color = raw_texture ? NEUTRAL_COLOR : static_cast<uint32_t>(rc.color_for_first_vertex);
      const GPUVertexPosition vp{*(words++)};
      const int32_t pos_x = TruncateGPUVertexPosition(m_drawing_offset.x + vp.x);
      const int32_t pos_y = TruncateGPUVertexPosition(m_drawing_offset.y + vp.y);

      const auto [texcoord_x, texcoord_y] = UnpackTexcoord(rc.texture_enable ? static_cast<uint16_t>(*(words++)) : 0);
      uint16_t orig_tex_left = static_cast<uint16_t>(texcoord_x);
      uint16_t orig_tex_top = static_cast<uint16_t>(texcoord_y);
      int32_t rectangle_width;
      int32_t rectangle_height;
      switch (rc.rectangle_size)
      {
        case GPUDrawRectangleSize::R1x1:
          rectangle_width = 1;
          rectangle_height = 1;
          break;
        case GPUDrawRectangleSize::R8x8:
          rectangle_width = 8;
          rectangle_height = 8;
          break;
        case GPUDrawRectangleSize::R16x16:
          rectangle_width = 16;
          rectangle_height = 16;
          break;
        default:
        {
          const uint32_t width_and_height = *(words++);
          rectangle_width = static_cast<int32_t>(width_and_height & VRAM_WIDTH_MASK);
          rectangle_height = static_cast<int32_t>((width_and_height >> 16) & VRAM_HEIGHT_MASK);

          if (rectangle_width >= MAX_PRIMITIVE_WIDTH || rectangle_height >= MAX_PRIMITIVE_HEIGHT)
            return;
        }
        break;
      }

      if (!IsDrawingAreaIsValid())
        return;

      // we can split the rectangle up into potentially 8 quads
      if (m_batch.use_depth_buffer)
        SetBatchDepthBuffer(false);

      if (rectangle_width > 0 && rectangle_height > 0)
      {
        const uint32_t window_offset =
          move_window(orig_tex_left, orig_tex_left + static_cast<uint32_t>(rectangle_width) - 1u, orig_tex_top,
                      orig_tex_top + static_cast<uint32_t>(rectangle_height) - 1u);
        const uint32_t moved = window_offset + orig_tex_left + (static_cast<uint32_t>(orig_tex_top) << 16);
        orig_tex_left = static_cast<uint16_t>(moved);
        orig_tex_top = static_cast<uint16_t>(moved >> 16);
      }

      const PixelBounds bounds = PixelBounds::Make(pos_x, pos_y, pos_x + rectangle_width, pos_y + rectangle_height);
      if (m_batch_area_differs)
        CheckDrawingArea(bounds);

      if (rc.texture_enable && rectangle_width > 0 && rectangle_height > 0)
      {
        CheckTexelsOverwritten(texcoord_x, texcoord_x + static_cast<uint32_t>(rectangle_width) - 1u, texcoord_y,
                               texcoord_y + static_cast<uint32_t>(rectangle_height) - 1u);
      }
      if (NeedsTwoPassRendering())
      {
        const TwoPassShape rect =
          TwoPassShape::Rectangle(static_cast<float>(pos_x), static_cast<float>(pos_y),
                                  static_cast<float>(pos_x + rectangle_width), static_cast<float>(pos_y + rectangle_height));
        BreakTwoPassBatchOnOverlap(&rect, 1u);
      }
      AddToBatch(bounds, page_features);

      // Split the rectangle into multiple quads if it's greater than 256x256, as the texture page should repeat.
      uint16_t tex_top = orig_tex_top;
      for (int32_t y_offset = 0; y_offset < rectangle_height;)
      {
        const int32_t quad_height = std::min<int32_t>(rectangle_height - y_offset, TEXTURE_PAGE_WIDTH - tex_top);
        const float quad_start_y = static_cast<float>(pos_y + y_offset);
        const float quad_end_y = quad_start_y + static_cast<float>(quad_height);
        const uint16_t tex_bottom = tex_top + static_cast<uint16_t>(quad_height);

        uint16_t tex_left = orig_tex_left;
        for (int32_t x_offset = 0; x_offset < rectangle_width;)
        {
          const int32_t quad_width = std::min<int32_t>(rectangle_width - x_offset, TEXTURE_PAGE_HEIGHT - tex_left);
          const float quad_start_x = static_cast<float>(pos_x + x_offset);
          const float quad_end_x = quad_start_x + static_cast<float>(quad_width);
          const uint16_t tex_right = tex_left + static_cast<uint16_t>(quad_width);
          const uint32_t uv_limits = BatchVertex::PackUVLimits(tex_left, tex_right - 1, tex_top, tex_bottom - 1);

          AddNewVertex(quad_start_x, quad_start_y, depth, 1.0f, color, texpage, tex_left, tex_top, uv_limits);
          AddNewVertex(quad_end_x, quad_start_y, depth, 1.0f, color, texpage, tex_right, tex_top, uv_limits);
          AddNewVertex(quad_start_x, quad_end_y, depth, 1.0f, color, texpage, tex_left, tex_bottom, uv_limits);

          AddNewVertex(quad_start_x, quad_end_y, depth, 1.0f, color, texpage, tex_left, tex_bottom, uv_limits);
          AddNewVertex(quad_end_x, quad_start_y, depth, 1.0f, color, texpage, tex_right, tex_top, uv_limits);
          AddNewVertex(quad_end_x, quad_end_y, depth, 1.0f, color, texpage, tex_right, tex_bottom, uv_limits);

          x_offset += quad_width;
          tex_left = 0;
        }

        y_offset += quad_height;
        tex_top = 0;
      }

      const uint32_t clip_left = static_cast<uint32_t>(std::clamp<int32_t>(pos_x, m_drawing_area.left, m_drawing_area.right));
      const uint32_t clip_right =
        static_cast<uint32_t>(std::clamp<int32_t>(pos_x + rectangle_width, m_drawing_area.left, m_drawing_area.right)) + 1u;
      const uint32_t clip_top = static_cast<uint32_t>(std::clamp<int32_t>(pos_y, m_drawing_area.top, m_drawing_area.bottom));
      const uint32_t clip_bottom =
        static_cast<uint32_t>(std::clamp<int32_t>(pos_y + rectangle_height, m_drawing_area.top, m_drawing_area.bottom)) + 1u;

      IncludeBatchDrawnRectangle(pos_x, pos_x + rectangle_width, pos_y, pos_y + rectangle_height);
      MarkVRAMShadowDirty(clip_left, clip_right, clip_top, clip_bottom);
      OnVRAMDrawnRectangle(clip_left, clip_right, clip_top, clip_bottom);

      if (m_sw_renderer)
      {
        GPUBackendDrawRectangleCommand* cmd = m_sw_renderer->NewDrawRectangleCommand();
        FillDrawCommand(cmd, rc);
        cmd->color = color;
        cmd->x = pos_x;
        cmd->y = pos_y;
        cmd->width = static_cast<uint16_t>(rectangle_width);
        cmd->height = static_cast<uint16_t>(rectangle_height);
        cmd->texcoord = (static_cast<uint16_t>(texcoord_y) << 8) | static_cast<uint16_t>(texcoord_x);
        m_sw_renderer->PushCommand(cmd);
      }
    }
    break;

    case GPUPrimitive::Line:
    {
      if (m_batch.use_depth_buffer)
        SetBatchDepthBuffer(false);

      if (!rc.polyline)
      {
        uint32_t start_color, end_color;
        GPUVertexPosition start_pos, end_pos;
        if (rc.shading_enable)
        {
          start_color = rc.color_for_first_vertex;
          start_pos.bits = *(words++);
          end_color = *(words++) & UINT32_C(0x00FFFFFF);
          end_pos.bits = *(words++);
        }
        else
        {
          start_color = end_color = rc.color_for_first_vertex;
          start_pos.bits = *(words++);
          end_pos.bits = *(words++);
        }

        if (!IsDrawingAreaIsValid())
          return;

        int32_t start_x = start_pos.x + m_drawing_offset.x;
        int32_t start_y = start_pos.y + m_drawing_offset.y;
        int32_t end_x = end_pos.x + m_drawing_offset.x;
        int32_t end_y = end_pos.y + m_drawing_offset.y;
        const auto [min_x, max_x] = MinMax(start_x, end_x);
        const auto [min_y, max_y] = MinMax(start_y, end_y);
        if ((max_x - min_x) >= MAX_PRIMITIVE_WIDTH || (max_y - min_y) >= MAX_PRIMITIVE_HEIGHT)
          return;

        const uint32_t clip_left = static_cast<uint32_t>(std::clamp<int32_t>(min_x, m_drawing_area.left, m_drawing_area.right));
        const uint32_t clip_right = static_cast<uint32_t>(std::clamp<int32_t>(max_x, m_drawing_area.left, m_drawing_area.right)) + 1u;
        const uint32_t clip_top = static_cast<uint32_t>(std::clamp<int32_t>(min_y, m_drawing_area.top, m_drawing_area.bottom));
        const uint32_t clip_bottom =
          static_cast<uint32_t>(std::clamp<int32_t>(max_y, m_drawing_area.top, m_drawing_area.bottom)) + 1u;

        // with what DrawLine() adds at the ends and to the width
        const PixelBounds bounds = PixelBounds::Make(min_x - 1, min_y - 1, max_x + 2, max_y + 2);
        if (m_batch_area_differs)
          CheckDrawingArea(bounds);
        AddToBatch(bounds, page_features);

        m_batch_drawn_rect.Include(clip_left, clip_right, clip_top, clip_bottom);
        MarkVRAMShadowDirty(clip_left, clip_right, clip_top, clip_bottom);
        OnVRAMDrawnRectangle(clip_left, clip_right, clip_top, clip_bottom);

        // TODO: Should we do a PGXP lookup here? Most lines are 2D.
        DrawLine(static_cast<float>(start_x), static_cast<float>(start_y), start_color, static_cast<float>(end_x),
                 static_cast<float>(end_y), end_color, depth, texpage);

        if (m_sw_renderer)
        {
          GPUBackendDrawLineCommand* cmd = m_sw_renderer->NewDrawLineCommand(2);
          FillDrawCommand(cmd, rc);
          cmd->vertices[0].Set(start_x, start_y, start_color);
          cmd->vertices[1].Set(end_x, end_y, end_color);
          m_sw_renderer->PushCommand(cmd);
        }
      }
      else
      {
        // Multiply by two because we don't use line strips.
        const uint32_t num_vertices = GetPolyLineVertexCount(m_draw_num_words);

        if (!IsDrawingAreaIsValid())
          return;

        const bool shaded = rc.shading_enable;

        const GPUVertexPosition start_vp{*(words++)};
        int32_t start_x = start_vp.x + m_drawing_offset.x;
        int32_t start_y = start_vp.y + m_drawing_offset.y;
        uint32_t start_color = rc.color_for_first_vertex;

        GPUBackendDrawLineCommand* cmd;
        if (m_sw_renderer)
        {
          cmd = m_sw_renderer->NewDrawLineCommand(num_vertices);
          FillDrawCommand(cmd, rc);
          cmd->vertices[0].Set(start_x, start_y, start_color);
        }
        else
        {
          cmd = nullptr;
        }

        for (uint32_t i = 1; i < num_vertices; i++)
        {
          const uint32_t end_color = shaded ? (*(words++) & UINT32_C(0x00FFFFFF)) : start_color;
          const GPUVertexPosition vp{*(words++)};
          const int32_t end_x = m_drawing_offset.x + vp.x;
          const int32_t end_y = m_drawing_offset.y + vp.y;

          const auto [min_x, max_x] = MinMax(start_x, end_x);
          const auto [min_y, max_y] = MinMax(start_y, end_y);
          if ((max_x - min_x) >= MAX_PRIMITIVE_WIDTH || (max_y - min_y) >= MAX_PRIMITIVE_HEIGHT)
          {
          }
          else
          {
            const uint32_t clip_left = static_cast<uint32_t>(std::clamp<int32_t>(min_x, m_drawing_area.left, m_drawing_area.right));
            const uint32_t clip_right =
              static_cast<uint32_t>(std::clamp<int32_t>(max_x, m_drawing_area.left, m_drawing_area.right)) + 1u;
            const uint32_t clip_top = static_cast<uint32_t>(std::clamp<int32_t>(min_y, m_drawing_area.top, m_drawing_area.bottom));
            const uint32_t clip_bottom =
              static_cast<uint32_t>(std::clamp<int32_t>(max_y, m_drawing_area.top, m_drawing_area.bottom)) + 1u;

            const PixelBounds bounds = PixelBounds::Make(min_x - 1, min_y - 1, max_x + 2, max_y + 2);
            if (m_batch_area_differs)
              CheckDrawingArea(bounds);
            AddToBatch(bounds, page_features);

            m_batch_drawn_rect.Include(clip_left, clip_right, clip_top, clip_bottom);
            MarkVRAMShadowDirty(clip_left, clip_right, clip_top, clip_bottom);
            OnVRAMDrawnRectangle(clip_left, clip_right, clip_top, clip_bottom);

            // TODO: Should we do a PGXP lookup here? Most lines are 2D.
            DrawLine(static_cast<float>(start_x), static_cast<float>(start_y), start_color, static_cast<float>(end_x),
                     static_cast<float>(end_y), end_color, depth, texpage);
          }

          start_x = end_x;
          start_y = end_y;
          start_color = end_color;

          if (cmd)
            cmd->vertices[i].Set(end_x, end_y, end_color);
        }

        if (cmd)
          m_sw_renderer->PushCommand(cmd);
      }
    }
    break;

    default:
      break;
  }
}

void GPU_HW::CalcScissorRect(int* left, int* top, int* right, int* bottom)
{
  const int32_t scale = static_cast<int32_t>(m_resolution_scale);
  *left = vgetq_lane_s32(m_batch_scissor.value, 0) * scale;
  *top = vgetq_lane_s32(m_batch_scissor.value, 1) * scale;
  *right = std::max(-vgetq_lane_s32(m_batch_scissor.value, 2) * scale, *left + 1);
  *bottom = std::max(-vgetq_lane_s32(m_batch_scissor.value, 3) * scale, *top + 1);
}

GPU_HW::VRAMFillUBOData GPU_HW::GetVRAMFillUBOData(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t color) const
{
  // drop precision unless true colour is enabled
  if (!m_true_color)
    color = VRAMRGBA5551ToRGBA8888(VRAMRGBA8888ToRGBA5551(color));

  VRAMFillUBOData uniforms;
  uniforms.u_dst_x = (x % VRAM_WIDTH) * m_resolution_scale;
  uniforms.u_dst_y = (y % VRAM_HEIGHT) * m_resolution_scale;
  uniforms.u_end_x = ((x + width) % VRAM_WIDTH) * m_resolution_scale;
  uniforms.u_end_y = ((y + height) % VRAM_HEIGHT) * m_resolution_scale;
  std::tie(uniforms.u_fill_color[0], uniforms.u_fill_color[1], uniforms.u_fill_color[2], uniforms.u_fill_color[3]) =
    RGBA8ToFloat(color);

  uniforms.u_interlaced_displayed_field = GetActiveLineLSB();
  return uniforms;
}

Common::Rectangle<uint32_t> GPU_HW::GetVRAMTransferBounds(uint32_t x, uint32_t y, uint32_t width, uint32_t height) const
{
  Common::Rectangle<uint32_t> out_rc = Common::Rectangle<uint32_t>::FromExtents(x % VRAM_WIDTH, y % VRAM_HEIGHT, width, height);
  if (out_rc.right > VRAM_WIDTH)
  {
    out_rc.left = 0;
    out_rc.right = VRAM_WIDTH;
  }
  if (out_rc.bottom > VRAM_HEIGHT)
  {
    out_rc.top = 0;
    out_rc.bottom = VRAM_HEIGHT;
  }
  return out_rc;
}

Common::Rectangle<uint32_t> GPU_HW::GetVRAMReadbackBounds(uint32_t x, uint32_t y, uint32_t width, uint32_t height) const
{
  // Waiting for the GPU is what takes the time, not the size. The shadow is kept by pages, so with all of a page there is
  // no wait for the next part of it. Games often read a picture in strips.
  static constexpr uint32_t PAGE_WIDTH = 64, PAGE_HEIGHT = 256;
  const Common::Rectangle<uint32_t> bounds = GetVRAMTransferBounds(x, y, width, height);
  return Common::Rectangle<uint32_t>(bounds.left / PAGE_WIDTH * PAGE_WIDTH, bounds.top / PAGE_HEIGHT * PAGE_HEIGHT,
                                     (bounds.right + PAGE_WIDTH - 1u) / PAGE_WIDTH * PAGE_WIDTH,
                                     (bounds.bottom + PAGE_HEIGHT - 1u) / PAGE_HEIGHT * PAGE_HEIGHT);
}

GPU_HW::VRAMWriteUBOData GPU_HW::GetVRAMWriteUBOData(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t buffer_offset,
                                                     bool set_mask, bool check_mask) const
{
  const VRAMWriteUBOData uniforms = {
    (x % VRAM_WIDTH), (y % VRAM_HEIGHT), ((x + width) % VRAM_WIDTH),  ((y + height) % VRAM_HEIGHT),     width,
    height,           buffer_offset,     (set_mask) ? 0x8000u : 0x00, GetCurrentNormalizedVertexDepth(),
    // Cbuffer-routed RESOLUTION_SCALE - see GenerateVRAMWriteFragmentShader
    // for the alias plumbing. The body uses RESOLUTION_SCALE +
    // VRAM_SIZE which now derive from u_resolution_scale at runtime
    // instead of being baked at shadergen time.
    m_resolution_scale,
    0u /* u_pad0 */};
  return uniforms;
}

bool GPU_HW::UseVRAMCopyShader(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y, uint32_t width, uint32_t height) const
{
  // the plain copy would leave the depth buffer behind
  if (m_mask_depth_valid)
    return true;

  // masking enabled, oversized, or overlapping
  return (m_GPUSTAT.IsMaskingEnabled() || ((src_x % VRAM_WIDTH) + width) > VRAM_WIDTH ||
          ((src_y % VRAM_HEIGHT) + height) > VRAM_HEIGHT || ((dst_x % VRAM_WIDTH) + width) > VRAM_WIDTH ||
          ((dst_y % VRAM_HEIGHT) + height) > VRAM_HEIGHT ||
          Common::Rectangle<uint32_t>::FromExtents(src_x, src_y, width, height)
            .Intersects(Common::Rectangle<uint32_t>::FromExtents(dst_x, dst_y, width, height)));
}

GPU_HW::VRAMCopyUBOData GPU_HW::GetVRAMCopyUBOData(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y, uint32_t width,
                                                   uint32_t height) const
{
  const VRAMCopyUBOData uniforms = {(src_x % VRAM_WIDTH) * m_resolution_scale,
                                    (src_y % VRAM_HEIGHT) * m_resolution_scale,
                                    (dst_x % VRAM_WIDTH) * m_resolution_scale,
                                    (dst_y % VRAM_HEIGHT) * m_resolution_scale,
                                    ((dst_x + width) % VRAM_WIDTH) * m_resolution_scale,
                                    ((dst_y + height) % VRAM_HEIGHT) * m_resolution_scale,
                                    width * m_resolution_scale,
                                    height * m_resolution_scale,
                                    m_GPUSTAT.set_mask_while_drawing ? 1u : 0u,
                                    GetCurrentNormalizedVertexDepth(),
                                    // Cbuffer-routed RESOLUTION_SCALE - the shader's VRAM_SIZE / RCP_VRAM_SIZE
                                    // aliases now derive from this field instead of having m_resolution_scale
                                    // baked compile-time. See GenerateVRAMCopyFragmentShader.
                                    m_resolution_scale,
                                    0u /* u_pad0 */};

  return uniforms;
}

GPU_HW::TwoPassShape GPU_HW::TwoPassShape::Triangle(const BatchVertex& a, const BatchVertex& b, const BatchVertex& c)
{
  TwoPassShape shape;
  shape.left = std::min({a.x, b.x, c.x});
  shape.top = std::min({a.y, b.y, c.y});
  shape.right = std::max({a.x, b.x, c.x});
  shape.bottom = std::max({a.y, b.y, c.y});
  shape.x = {a.x, b.x, c.x, a.x};
  shape.y = {a.y, b.y, c.y, a.y};
  shape.num_points = 3;
  return shape;
}

GPU_HW::TwoPassShape GPU_HW::TwoPassShape::Rectangle(float left, float top, float right, float bottom)
{
  return TwoPassShape{left, top, right, bottom, {left, right, left, right}, {top, top, bottom, bottom}, 4};
}

/// Whether all of the other shape is on the outer side of one edge of this triangle.
bool GPU_HW::TwoPassShape::HasEdgeBefore(const TwoPassShape& rhs, float tolerance) const
{
  if (num_points != 3)
    return false; // the sides of a rectangle are those of its bounds

  for (uint32_t i = 0; i < 3; i++)
  {
    const float edge_x = x[i + 1] - x[i], edge_y = y[i + 1] - y[i];
    const uint32_t opposite = (i + 2) % 3;
    const float inside = (edge_x * (y[opposite] - y[i])) - (edge_y * (x[opposite] - x[i]));
    if (inside == 0.0f)
      return true; // without an area nothing is drawn

    const float limit = tolerance * (std::abs(edge_x) + std::abs(edge_y));
    bool outside = true;
    for (uint32_t j = 0; j < rhs.num_points; j++)
    {
      const float side = (edge_x * (rhs.y[j] - y[i])) - (edge_y * (rhs.x[j] - x[i]));
      outside &= ((inside > 0.0f) ? side : -side) <= limit;
    }
    if (outside)
      return true;
  }
  return false;
}

bool GPU_HW::TwoPassShape::Overlaps(const TwoPassShape& rhs, float tolerance) const
{
  return left < rhs.right && right > rhs.left && top < rhs.bottom && bottom > rhs.top && !HasEdgeBefore(rhs, tolerance) &&
         !rhs.HasEdgeBefore(*this, tolerance);
}

void GPU_HW::CheckDrawingArea(const PixelBounds& primitive)
{
  const PixelBounds area =
    PixelBounds::Make(static_cast<int32_t>(m_drawing_area.left), static_cast<int32_t>(m_drawing_area.top),
                      static_cast<int32_t>(m_drawing_area.right) + 1, static_cast<int32_t>(m_drawing_area.bottom) + 1);
  if (GetBatchVertexCount() > 0)
  {
    // Games give each letter or window an area of its own. For what lies inside of its area any larger one does as well.
    const bool inside = area.Contains(primitive);
    if (inside && m_batch_scissor.Contains(primitive))
      return;

    const bool batch_inside = m_batch_scissor.Contains(m_batch_bounds);
    if (inside && batch_inside)
    {
      m_batch_scissor.Include(area);
      return;
    }

    if (!batch_inside || !area.Contains(m_batch_bounds))
    {
      FlushRender();
      EnsureVertexBufferSpaceForCurrentCommand();
    }
  }

  m_batch_scissor = area;
  m_batch_area_differs = false;
}

void GPU_HW::BreakTwoPassBatchOnOverlap(const TwoPassShape* shapes, uint32_t num_shapes)
{
  // Whole positions are compared exactly. The precise ones of a shared vertex are the same, but their products get rounded.
  const float tolerance = g_settings.gpu_pgxp_enable ? (1.0f / 256.0f) : 0.0f;
  bool overlaps = false;
  for (uint32_t i = 0; i < m_num_two_pass_shapes && !overlaps; i++)
  {
    for (uint32_t j = 0; j < num_shapes; j++)
      overlaps |= m_two_pass_shapes[i].Overlaps(shapes[j], tolerance);
  }
  if (overlaps)
  {
    FlushRender();
    EnsureVertexBufferSpaceForCurrentCommand();
  }

  for (uint32_t j = 0; j < num_shapes; j++)
  {
    if (m_num_two_pass_shapes < m_two_pass_shapes.size())
    {
      m_two_pass_shapes[m_num_two_pass_shapes++] = shapes[j];
      continue;
    }

    // no place for more: a rectangle around the last ones
    TwoPassShape& last = m_two_pass_shapes.back();
    last = TwoPassShape::Rectangle(std::min(last.left, shapes[j].left), std::min(last.top, shapes[j].top),
                                   std::max(last.right, shapes[j].right), std::max(last.bottom, shapes[j].bottom));
  }
}

void GPU_HW::IncludeBatchDrawnRectangle(int32_t left, int32_t right, int32_t top, int32_t bottom)
{
  const int32_t area_left = static_cast<int32_t>(m_drawing_area.left), area_top = static_cast<int32_t>(m_drawing_area.top);
  const int32_t area_right = static_cast<int32_t>(m_drawing_area.right) + 1;
  const int32_t area_bottom = static_cast<int32_t>(m_drawing_area.bottom) + 1;
  left = std::max(left, area_left);
  right = std::min(right, area_right);
  top = std::max(top, area_top);
  bottom = std::min(bottom, area_bottom);
  if (left < right && top < bottom)
  {
    m_batch_drawn_rect.Include(static_cast<uint32_t>(left), static_cast<uint32_t>(right), static_cast<uint32_t>(top),
                               static_cast<uint32_t>(bottom));
  }
}

void GPU_HW::IncludeVRAMDirtyRectangle(const Common::Rectangle<uint32_t>& rect, VRAMDirtyKind kind)
{
  m_vram_dirty_rects[static_cast<uint8_t>(kind)].Include(rect);

  // NOTE: this helper is only used by CPU/GPU VRAM transfers (FillVRAM,
  // UpdateVRAM, CopyVRAM), not by rasterized draws - those add to
  // m_batch_drawn_rect and notify the page cache through
  // OnVRAMDrawnRectangle() at the primitive site. Marking transfer rectangles
  // as "drawn" here would permanently exclude every CPU-uploaded texture page
  // from the page cache.

  CheckTexturePageOverwritten(rect);
}

void GPU_HW::CheckTexturePageOverwritten(const Common::Rectangle<uint32_t>& rect)
{
  // the vram area can include the texture page, but the game can leave it as-is. in this case, set it as dirty so the
  // shadow texture is updated
  if (!m_draw_mode.IsTexturePageChanged() &&
      (m_draw_mode.mode_reg.GetTexturePageRectangle().Intersects(rect) ||
       (m_draw_mode.mode_reg.IsUsingPalette() && m_draw_mode.GetTexturePaletteRectangle().Intersects(rect))))
  {
    m_draw_mode.SetTexturePageChanged();
  }
}

void GPU_HW::CheckTexelsOverwritten(uint32_t min_u, uint32_t max_u, uint32_t min_v, uint32_t max_v)
{
  // Nothing was drawn to the page and the palette of a decoded page, or it wouldn't have been found for this primitive.
  if (m_batch_page_array != GPUTexturePageLayers::NO_ARRAY)
    return;

  const Common::Rectangle<uint32_t> page = m_draw_mode.mode_reg.GetTexturePageRectangle();
  const Common::Rectangle<uint32_t> palette =
    m_draw_mode.mode_reg.IsUsingPalette() ? m_draw_mode.GetTexturePaletteRectangle() : Common::Rectangle<uint32_t>();
  if ((GetDirtyVRAMReadRects(page, palette) & ~m_batch_vram_read_rects) == 0 && !page.Intersects(m_batch_drawn_rect) &&
      !palette.Intersects(m_batch_drawn_rect))
  {
    return;
  }

  // The page often only shares its area with the frame buffer, so what counts is the texels themselves.
  Common::Rectangle<uint32_t> texels = page;
  const GPUTextureWindow& window = m_draw_mode.texture_window;
  if (window.and_x == 0xFF && window.and_y == 0xFF && window.or_x == 0 && window.or_y == 0 && max_u < TEXTURE_PAGE_WIDTH &&
      max_v < TEXTURE_PAGE_HEIGHT)
  {
    const uint32_t texels_shift = 8u - static_cast<uint32_t>(__builtin_ctz(page.GetWidth()));
    texels.Set(page.left + (min_u >> texels_shift), page.top + min_v, page.left + (max_u >> texels_shift) + 1u,
               page.top + max_v + 1u);
  }

  const bool waiting = texels.Intersects(m_batch_drawn_rect) || palette.Intersects(m_batch_drawn_rect);
  const uint8_t needed = GetDirtyVRAMReadRects(texels, palette);
  if (!waiting && (needed & ~m_batch_vram_read_rects) == 0)
    return;

  FlushRender();
  m_batch_vram_read_rects |= needed;
  EnsureVertexBufferSpaceForCurrentCommand();
  DEBUG_COUNT(OwnTexelCopies);
}

uint8_t GPU_HW::GetDirtyVRAMReadRects(const Common::Rectangle<uint32_t>& page,
                                      const Common::Rectangle<uint32_t>& palette) const
{
  uint8_t rects = 0;
  for (uint8_t i = 0; i < NUM_VRAM_DIRTY_KINDS; i++)
  {
    const Common::Rectangle<uint32_t>& dirty = m_vram_dirty_rects[i];
    if (page.Intersects(dirty) || palette.Intersects(dirty))
      rects |= static_cast<uint8_t>(1u << i);
  }

  // What waits in the batch becomes a drawn rectangle when the batch goes out.
  if (page.Intersects(m_batch_drawn_rect) || palette.Intersects(m_batch_drawn_rect))
    rects |= static_cast<uint8_t>(1u << static_cast<uint8_t>(VRAMDirtyKind::Drawn));
  return rects;
}

void GPU_HW::UpdateVRAMReadTexture(uint8_t rects)
{
  for (uint8_t i = 0; i < NUM_VRAM_DIRTY_KINDS; i++)
  {
    Common::Rectangle<uint32_t>& dirty = m_vram_dirty_rects[i];
    if (!(rects & (1u << i)) || !dirty.Valid())
      continue;

    // Precise vertices can be drawn up to a pixel past what the game asked for.
    if (i == static_cast<uint8_t>(VRAMDirtyKind::Drawn))
    {
      dirty.right = std::min<uint32_t>(dirty.right + 1u, VRAM_WIDTH);
      dirty.bottom = std::min<uint32_t>(dirty.bottom + 1u, VRAM_HEIGHT);
    }

    CopyToVRAMReadTexture(dirty);
    dirty = Common::Rectangle<uint32_t>();
  }
}

void GPU_HW::UpdateVRAMReadTextureForCopy(const Common::Rectangle<uint32_t>& src_bounds)
{
  UpdateVRAMReadTexture(GetDirtyVRAMReadRects(src_bounds, Common::Rectangle<uint32_t>()));
}

void GPU_HW::UpdateVRAMReadTextureForBatch()
{
  if (m_batch_vram_read_rects == 0 || m_batch.texture_mode == GPUTextureMode::Disabled)
    return;

  UpdateVRAMReadTexture(m_batch_vram_read_rects);
  m_batch_vram_read_rects = 0;
}

void GPU_HW::MarkVRAMShadowDirty(uint32_t left, uint32_t right, uint32_t top, uint32_t bottom)
{
  if (right <= left || bottom <= top)
    return;

  g_texture_replacements.InvalidatePendingVRAMWriteReplacements(left, top, right - left, bottom - top);
  m_vram_shadow_dirty_pages |= GetVRAMPageMask(left, right, top, bottom);
}

bool GPU_HW::IsVRAMShadowCurrent(const Common::Rectangle<uint32_t>& rect) const
{
  return (m_vram_shadow_dirty_pages & GetVRAMPageMask(rect.left, rect.right, rect.top, rect.bottom)) == 0;
}

static uint32_t GetCoveredVRAMPages(const Common::Rectangle<uint32_t>& rect)
{
  uint32_t pages = 0;
  for (uint32_t page = 0; page < 32u; page++)
  {
    const uint32_t x = (page % 16u) * 64u, y = (page / 16u) * 256u;
    if (rect.left <= x && rect.right >= x + 64u && rect.top <= y && rect.bottom >= y + 256u)
      pages |= 1u << page;
  }
  return pages;
}

void GPU_HW::OnVRAMShadowRead(const Common::Rectangle<uint32_t>& rect)
{
  m_vram_shadow_dirty_pages &= ~GetCoveredVRAMPages(rect);
  BumpVRAMPageRevisions(rect.left, rect.right, rect.top, rect.bottom);
}

void GPU_HW::OnVRAMShadowWritten(uint32_t x, uint32_t y, uint32_t width, uint32_t height, bool every_pixel)
{
  if (every_pixel)
    m_vram_shadow_dirty_pages &= ~GetCoveredVRAMPages(Common::Rectangle<uint32_t>::FromExtents(x, y, width, height));
}

void GPU_HW::UpdateVRAMShadow(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* data, bool set_mask,
                              bool check_mask)
{
  if (m_sw_renderer)
    return;

  GPU::UpdateVRAM(x, y, width, height, data, set_mask, check_mask);
  OnVRAMShadowWritten(x, y, width, height, !check_mask);
}

uint32_t GPU_HW::GetRequiredVerticesForCurrentCommand() const
{
  uint32_t required_vertices;
  switch (m_render_command.primitive)
  {
    case GPUPrimitive::Polygon:
      required_vertices = m_render_command.quad_polygon ? 6 : 3;
      break;
    case GPUPrimitive::Rectangle:
      required_vertices = MAX_VERTICES_FOR_RECTANGLE;
      break;
    case GPUPrimitive::Line:
    default:
      required_vertices = m_render_command.polyline ? (GetPolyLineVertexCount(m_draw_num_words) * 6u) : 6u;
      break;
  }

  return required_vertices;
}

void GPU_HW::EnsureVertexBufferSpaceForCurrentCommand()
{
  const uint32_t required_vertices = GetRequiredVerticesForCurrentCommand();
  if (m_batch_current_vertex_ptr)
  {
    if (GetBatchVertexSpace() >= required_vertices)
      return;

    FlushRender();
  }

  MapBatchVertexPointer(required_vertices);
}

void GPU_HW::ResetBatchVertexDepth()
{
  if (m_pgxp_depth_buffer)
    return;

  FlushRender();
  UpdateDepthBufferFromMaskBit();
  DEBUG_COUNT(MaskDepthUpdates);

  m_current_depth = 1;
  m_mask_depth_valid = true;
}

void GPU_HW::UpdateDisplay()
{
  GPU::UpdateDisplay();

  // Making the depth buffer again takes a pass over all of VRAM, so not between two frames of a game that uses it.
  static constexpr uint32_t FRAMES_TO_KEEP_MASK_DEPTH = 60;
  if (m_mask_depth_valid && ++m_frames_without_mask_checks > FRAMES_TO_KEEP_MASK_DEPTH)
    InvalidateMaskDepth();
}

void GPU_HW::PrepareMaskDepth()
{
  if (m_pgxp_depth_buffer)
    return;

  m_frames_without_mask_checks = 0;
  if (!m_mask_depth_valid || m_current_depth >= MAX_BATCH_VERTEX_COUNTER_IDS)
    ResetBatchVertexDepth();
}

void GPU_HW::InvalidateMaskDepth()
{
  m_mask_depth_valid = false;
  m_current_depth = 1;
}

void GPU_HW::UpdateSoftwareRenderer(bool copy_vram_from_hw)
{
  const bool current_enabled = (m_sw_renderer != nullptr);
  const bool new_enabled = g_settings.gpu_use_software_renderer_for_readbacks;
  if (current_enabled == new_enabled)
    return;

  m_vram_shadow_dirty_pages = UINT32_C(0xFFFFFFFF);

  m_vram_ptr = m_vram_shadow.data();

  if (!new_enabled)
  {
    if (m_sw_renderer)
    {
      m_sw_renderer->Sync(false);
      std::memcpy(m_vram_shadow.data(), m_sw_renderer->GetVRAM(), VRAM_WIDTH * VRAM_HEIGHT * sizeof(uint16_t));
      m_sw_renderer->Shutdown();
    }
    m_sw_renderer.reset();
    return;
  }

  std::unique_ptr<GPU_SW_Backend> sw_renderer = std::make_unique<GPU_SW_Backend>();
  if (!sw_renderer->Initialize(true))
    return;

  // We need to fill in the SW renderer's VRAM with the current state for hot toggles.
  if (copy_vram_from_hw)
  {
    FlushRender();
    ReadVRAM(0, 0, VRAM_WIDTH, VRAM_HEIGHT);
    std::memcpy(sw_renderer->GetVRAM(), m_vram_ptr, sizeof(uint16_t) * VRAM_WIDTH * VRAM_HEIGHT);

    // Sync the drawing area.
    GPUBackendSetDrawingAreaCommand* cmd = sw_renderer->NewSetDrawingAreaCommand();
    cmd->new_area = m_drawing_area;
    sw_renderer->PushCommand(cmd);
  }

  m_sw_renderer = std::move(sw_renderer);
  m_vram_ptr = m_sw_renderer->GetVRAM();
}

void GPU_HW::FillBackendCommandParameters(GPUBackendCommand* cmd) const
{
  cmd->params.bits = 0;
  cmd->params.check_mask_before_draw = m_GPUSTAT.check_mask_before_draw;
  cmd->params.set_mask_while_drawing = m_GPUSTAT.set_mask_while_drawing;
  cmd->params.active_line_lsb = m_crtc_state.active_line_lsb;
  cmd->params.interlaced_rendering = IsInterlacedRenderingEnabled();
}

void GPU_HW::FillDrawCommand(GPUBackendDrawCommand* cmd, GPURenderCommand rc) const
{
  FillBackendCommandParameters(cmd);
  cmd->rc.bits = rc.bits;
  cmd->draw_mode.bits = m_draw_mode.mode_reg.bits;
  cmd->palette.bits = m_draw_mode.palette_reg;
  cmd->window = m_draw_mode.texture_window;
}

void GPU_HW::ReadSoftwareRendererVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
  m_sw_renderer->Sync(false);
}

void GPU_HW::UpdateSoftwareRendererVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* data, bool set_mask,
                                        bool check_mask)
{
  const uint32_t num_words = width * height;
  GPUBackendUpdateVRAMCommand* cmd = m_sw_renderer->NewUpdateVRAMCommand(num_words);
  FillBackendCommandParameters(cmd);
  cmd->params.set_mask_while_drawing = set_mask;
  cmd->params.check_mask_before_draw = check_mask;
  cmd->x = static_cast<uint16_t>(x);
  cmd->y = static_cast<uint16_t>(y);
  cmd->width = static_cast<uint16_t>(width);
  cmd->height = static_cast<uint16_t>(height);
  std::memcpy(cmd->data, data, sizeof(uint16_t) * num_words);
  m_sw_renderer->PushCommand(cmd);
}

void GPU_HW::FillSoftwareRendererVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t color)
{
  GPUBackendFillVRAMCommand* cmd = m_sw_renderer->NewFillVRAMCommand();
  FillBackendCommandParameters(cmd);
  cmd->x = static_cast<uint16_t>(x);
  cmd->y = static_cast<uint16_t>(y);
  cmd->width = static_cast<uint16_t>(width);
  cmd->height = static_cast<uint16_t>(height);
  cmd->color = color;
  m_sw_renderer->PushCommand(cmd);
}

void GPU_HW::CopySoftwareRendererVRAM(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y, uint32_t width, uint32_t height)
{
  GPUBackendCopyVRAMCommand* cmd = m_sw_renderer->NewCopyVRAMCommand();
  FillBackendCommandParameters(cmd);
  cmd->src_x = static_cast<uint16_t>(src_x);
  cmd->src_y = static_cast<uint16_t>(src_y);
  cmd->dst_x = static_cast<uint16_t>(dst_x);
  cmd->dst_y = static_cast<uint16_t>(dst_y);
  cmd->width = static_cast<uint16_t>(width);
  cmd->height = static_cast<uint16_t>(height);
  m_sw_renderer->PushCommand(cmd);
}

void GPU_HW::FillVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t color)
{
  g_texture_replacements.InvalidatePendingVRAMWriteReplacements(x, y, width, height);

  IncludeVRAMDirtyRectangle(GetVRAMTransferBounds(x, y, width, height), VRAMDirtyKind::Written);

  if (!m_sw_renderer)
  {
    GPU::FillVRAM(x, y, width, height, color);
    OnVRAMShadowWritten(x, y, width, height, !IsInterlacedRenderingEnabled());
  }

  OnVRAMWrittenRectangle(x, x + width, y, y + height, !IsInterlacedRenderingEnabled());
}

void GPU_HW::UpdateVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* data, bool set_mask, bool check_mask)
{

  // NOTE: coordinate handling here is bounds-relative (the backend has already
  // mapped the transfer into VRAM by the time it calls this), so the CPU-side
  // shadow sync for texture replacements happens in the backend override which
  // still has the original (possibly wrapping) coordinates.
  IncludeVRAMDirtyRectangle(Common::Rectangle<uint32_t>::FromExtents(x, y, width, height), VRAMDirtyKind::Written);

  // Notify the texture cache of a CPU write. check_mask resolves the write
  // against destination bits whose source is the CPU shadow, which is stale
  // wherever the GPU produced pixels, so only unmasked writes are
  // authoritative for the shadow.
  OnVRAMWrittenRectangle(x, x + width, y, y + height, !check_mask);

  if (check_mask)
  {
    // set new vertex counter since we want this to take into consideration previous masked pixels
    PrepareMaskDepth();
    m_current_depth++;
  }
}

void GPU_HW::CopyVRAM(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y, uint32_t width, uint32_t height)
{

  IncludeVRAMDirtyRectangle(
    Common::Rectangle<uint32_t>::FromExtents(dst_x, dst_y, width, height).Clamped(0, 0, VRAM_WIDTH, VRAM_HEIGHT),
    VRAMDirtyKind::Drawn);

  // Textures that a game moves about stay in the CPU shadow, and with it in the page cache and the texture packs. What the GPU
  // has drawn isn't there, and neither is what a mask check has to look at.
  const bool within_vram = (std::max(src_x, dst_x) + width <= VRAM_WIDTH && std::max(src_y, dst_y) + height <= VRAM_HEIGHT);
  const bool overlaps = (src_x < dst_x + width && dst_x < src_x + width && src_y < dst_y + height && dst_y < src_y + height);
  const bool copy_shadow = within_vram && !overlaps && !m_sw_renderer && !m_GPUSTAT.check_mask_before_draw &&
                           !m_texture_page_cache.IsDrawn(src_x, src_y, src_x + width, src_y + height);
  if (copy_shadow)
  {
    GPU::CopyVRAM(src_x, src_y, dst_x, dst_y, width, height);
    OnVRAMShadowWritten(dst_x, dst_y, width, height, true);
    g_texture_replacements.CopyVRAMWriteRecords(src_x, src_y, dst_x, dst_y, width, height);
  }
  else if (!m_sw_renderer)
  {
    MarkVRAMShadowDirty(dst_x, dst_x + width, dst_y, dst_y + height);
  }
  OnVRAMWrittenRectangle(dst_x, dst_x + width, dst_y, dst_y + height, copy_shadow);

  if (m_GPUSTAT.check_mask_before_draw)
  {
    // set new vertex counter since we want this to take into consideration previous masked pixels
    PrepareMaskDepth();
    m_current_depth++;
  }
}

uint32_t GPU_HW::GetUntexturedCommandArea() const
{
  const GPURenderCommand rc{m_render_command.bits};
  const uint32_t* const words = &m_draw_words[1]; // the first one has the command and the first colour
  if (rc.primitive == GPUPrimitive::Rectangle)
  {
    switch (rc.rectangle_size)
    {
      case GPUDrawRectangleSize::R1x1:
        return 1;
      case GPUDrawRectangleSize::R8x8:
        return 8 * 8;
      case GPUDrawRectangleSize::R16x16:
        return 16 * 16;
      default:
        return (words[1] & VRAM_WIDTH_MASK) * ((words[1] >> 16) & VRAM_HEIGHT_MASK);
    }
  }
  if (rc.primitive != GPUPrimitive::Polygon)
    return 0; // thin lines

  const uint32_t stride = rc.shading_enable ? 2 : 1;
  const auto get_triangle_area = [words, stride](uint32_t first) {
    const GPUVertexPosition a{words[first * stride]}, b{words[(first + 1) * stride]}, c{words[(first + 2) * stride]};
    return static_cast<uint32_t>(std::abs((b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y))) / 2;
  };
  return get_triangle_area(0) + (rc.quad_polygon ? get_triangle_area(1) : 0);
}

void GPU_HW::MixWithBatch(GPUTextureMode* texture_mode, uint32_t* page_array, GPUTransparencyMode* transparency_mode,
                          bool dithering, bool interlacing)
{
  const bool has_page = (*page_array != GPUTexturePageLayers::NO_ARRAY);
  if (has_page)
    *transparency_mode = GetPageTransparencyMode(*transparency_mode, m_supports_dual_source_blend);

  // With the depth of PGXP it matters for the whole batch whether it is transparent.
  if (m_pgxp_depth_buffer || GetBatchVertexCount() == 0 || dithering != m_batch.dithering ||
      interlacing != m_batch.interlacing)
  {
    return;
  }

  const bool untextured = (*texture_mode == GPUTextureMode::Disabled);
  const bool batch_untextured = (m_batch.texture_mode == GPUTextureMode::Disabled);
  const bool batch_has_page = (m_batch_page_array != GPUTexturePageLayers::NO_ARRAY);
  if (!(has_page || untextured) || !(batch_has_page || batch_untextured) || (untextured && batch_untextured) ||
      (has_page && batch_has_page && (*texture_mode != m_batch.texture_mode || *page_array != m_batch_page_array)))
  {
    return;
  }

  // The shader for untextured primitives is much faster, and the GPU can leave out what they cover. With many pixels this is
  // worth more than one draw less.
  const uint32_t max_untextured_area = MAX_MIXED_UNTEXTURED_PIXELS / (m_resolution_scale * m_resolution_scale);
  if (untextured != batch_untextured && (untextured ? m_untextured_command_area : m_batch_untextured_area) > max_untextured_area)
    return;

  GPUTransparencyMode mode = GetPageTransparencyMode(*transparency_mode, m_supports_dual_source_blend);
  const GPUTransparencyMode batch_mode = GetPageTransparencyMode(m_batch.transparency_mode, m_supports_dual_source_blend);
  if (mode == batch_mode)
  {
    // Subtracting takes two passes with a texture and one without. The mask bit isn't the factor without a texture.
    if (untextured != batch_untextured && mode != GPUTransparencyMode::Disabled &&
        (mode == GPUTransparencyMode::BackgroundMinusForeground || !m_supports_dual_source_blend))
    {
      return;
    }
  }
  else
  {
    if (!m_supports_dual_source_blend || mode == GPUTransparencyMode::BackgroundMinusForeground ||
        batch_mode == GPUTransparencyMode::BackgroundMinusForeground)
    {
      return;
    }
    mode = GPUTransparencyMode::BackgroundPlusForeground;
  }

  *transparency_mode = mode;
  SetBatchTransparencyMode(mode);
  if (batch_untextured)
  {
    m_batch.texture_mode = *texture_mode;
    m_batch_page_array = *page_array;
  }
  else if (untextured)
  {
    *texture_mode = m_batch.texture_mode;
    *page_array = m_batch_page_array;
  }
}

void GPU_HW::SetBatchTransparencyMode(GPUTransparencyMode transparency_mode)
{
  if (m_batch.transparency_mode == transparency_mode)
    return;

  m_batch.transparency_mode = transparency_mode;
  if (transparency_mode == GPUTransparencyMode::Disabled)
    return;

  static constexpr float transparent_alpha[4][2] = {{0.5f, 0.5f}, {1.0f, 1.0f}, {1.0f, 1.0f}, {0.25f, 1.0f}};
  const float src_alpha_factor = transparent_alpha[static_cast<uint32_t>(transparency_mode)][0];
  const float dst_alpha_factor = transparent_alpha[static_cast<uint32_t>(transparency_mode)][1];
  m_batch_ubo_dirty |= (m_batch_ubo_data.u_src_alpha_factor != src_alpha_factor ||
                        m_batch_ubo_data.u_dst_alpha_factor != dst_alpha_factor);
  m_batch_ubo_data.u_src_alpha_factor = src_alpha_factor;
  m_batch_ubo_data.u_dst_alpha_factor = dst_alpha_factor;
}

void GPU_HW::DispatchRenderCommand()
{
  const GPURenderCommand rc{m_render_command.bits};

  // before anything of the new batch is set, as it draws what is waiting
  if (m_drawing_area_changed && m_pgxp_depth_buffer)
    FlushRender(); // the depth is cleared for a new area
  if (m_GPUSTAT.check_mask_before_draw)
    PrepareMaskDepth();

  GPUTextureMode texture_mode;
  uint32_t page_array = GPUTexturePageLayers::NO_ARRAY;
  m_untextured_command_area = rc.IsTexturingEnabled() ? 0 : GetUntexturedCommandArea();
  if (rc.IsTexturingEnabled())
  {
    texture_mode = m_draw_mode.mode_reg.texture_mode;
    if (texture_mode == GPUTextureMode::Reserved_Direct16Bit)
      texture_mode = GPUTextureMode::Direct16Bit;

    page_array = FindTexturePage(texture_mode).array;

    // The page can stay the same while untextured primitives draw over it. Textured ones that draw over their own page
    // are looked at one by one in CheckTexelsOverwritten().
    if (m_batch.texture_mode == GPUTextureMode::Disabled)
      CheckTexturePageOverwritten(m_batch_drawn_rect);

    if (page_array != GPUTexturePageLayers::NO_ARRAY)
    {
      // Decoded pages are all the same, whatever number of bits they had.
      if (texture_mode == GPUTextureMode::Palette8Bit)
        texture_mode = GPUTextureMode::Palette4Bit;
    }
    // texture page changed - check that the new page doesn't intersect the drawing area
    else if (m_draw_mode.IsTexturePageChanged())
    {
      const uint8_t needed = GetDirtyVRAMReadRects(
        m_draw_mode.mode_reg.GetTexturePageRectangle(),
        m_draw_mode.mode_reg.IsUsingPalette() ? m_draw_mode.GetTexturePaletteRectangle() : Common::Rectangle<uint32_t>());
      if (needed != 0 || needed != m_batch_vram_read_rects)
      {
        FlushRender();
        m_batch_vram_read_rects = needed;
      }

      // after the flush, which can set it for what it has just drawn
      m_draw_mode.ClearTexturePageChangedFlag();
    }
  }
  else
  {
    texture_mode = GPUTextureMode::Disabled;
  }

  // has any state changed which requires a new batch?
  GPUTransparencyMode transparency_mode =
    rc.transparency_enable ? m_draw_mode.mode_reg.transparency_mode : GPUTransparencyMode::Disabled;
  const bool raw_texture = rc.IsTexturingEnabled() && rc.raw_texture_enable;
  const bool dithering_enable = !m_true_color && !raw_texture && rc.IsDitheringEnabled() && m_GPUSTAT.dither_enable;
  // The display can go to another mode or field between two primitives of a batch.
  const bool interlacing = IsInterlacedRenderingEnabled();
  MixWithBatch(&texture_mode, &page_array, &transparency_mode, dithering_enable, interlacing);
  // The vertices have it in a batch with decoded pages.
  const bool needs_other_window = m_draw_mode.IsTextureWindowChanged() && texture_mode != GPUTextureMode::Disabled &&
                                  page_array == GPUTexturePageLayers::NO_ARRAY;
  if (texture_mode != m_batch.texture_mode || page_array != m_batch_page_array || needs_other_window ||
      transparency_mode != m_batch.transparency_mode ||
      dithering_enable != m_batch.dithering ||
      interlacing != m_batch.interlacing ||
      (interlacing && m_batch_ubo_data.u_interlaced_displayed_field != GetActiveLineLSB()))
  {
    FlushRender();
  }

  // Can we fit these vertices in the current depth buffer range? The depth is the one from PGXP with its buffer. Not later
  // in the command: its primitives have their depth by then.
  if (!m_pgxp_depth_buffer && (m_current_depth + GetRequiredVerticesForCurrentCommand()) > MAX_BATCH_VERTEX_COUNTER_IDS)
    ResetBatchVertexDepth();

  EnsureVertexBufferSpaceForCurrentCommand();

  SetBatchTransparencyMode(transparency_mode);

  const bool check_mask_before_draw = m_GPUSTAT.check_mask_before_draw;
  const bool set_mask_while_drawing = m_GPUSTAT.set_mask_while_drawing;
  if (m_batch.check_mask_before_draw != check_mask_before_draw ||
      m_batch.set_mask_while_drawing != set_mask_while_drawing)
  {
    m_batch.check_mask_before_draw = check_mask_before_draw;
    m_batch.set_mask_while_drawing = set_mask_while_drawing;
    m_batch_ubo_dirty |= (m_batch_ubo_data.u_set_mask_while_drawing != static_cast<uint32_t>(set_mask_while_drawing));
    m_batch_ubo_data.u_set_mask_while_drawing = static_cast<uint32_t>(set_mask_while_drawing);
  }

  m_batch.interlacing = interlacing;
  // u_interlacing gates the discard in the FS body; the value is
  // updated on every SetDrawMode so a display-mode flip mid-frame
  // is picked up by the next FlushRender. The displayed-field LSB
  // is only meaningful when interlacing is on (the FS discard short-
  // circuits on u_interlacing == 0), but pushing it unconditionally
  // when on keeps the existing per-frame field-flip handling -
  // the C++ alternation cost is one branch + one cbuffer compare,
  // negligible compared to the FlushRender that follows.
  const uint32_t new_interlacing = m_batch.interlacing ? 1u : 0u;
  m_batch_ubo_dirty |= (m_batch_ubo_data.u_interlacing != new_interlacing);
  m_batch_ubo_data.u_interlacing = new_interlacing;
  if (m_batch.interlacing)
  {
    const uint32_t displayed_field = GetActiveLineLSB();
    m_batch_ubo_dirty |= (m_batch_ubo_data.u_interlaced_displayed_field != displayed_field);
    m_batch_ubo_data.u_interlaced_displayed_field = displayed_field;
  }

  const uint32_t page_scale = (IsReplacedPageArray(page_array) && UsesLargerPages()) ? m_replaced_page_scale : 0u;
  m_batch_ubo_dirty |= (m_batch_ubo_data.u_page_scale != page_scale);
  m_batch_ubo_data.u_page_scale = page_scale;

  // update state
  m_batch.texture_mode = texture_mode;
  m_batch_page_array = page_array;
  m_batch.dithering = dithering_enable;
  // Push the new dithering bit to the batch UBO so the next
  // FlushRender's shader sees it. Was a compile-time #define
  // baked into the FS source (driving a dim of the batch FS / PSO
  // matrix); now a runtime branch on u_dithering. Toggling this
  // mid-frame - which happens on every PSX GP0(E1).dither_enable
  // write - is a single 4-byte cbuffer write, no shader recompile
  // and no PSO churn.
  const uint32_t new_dithering = dithering_enable ? 1u : 0u;
  m_batch_ubo_dirty |= (m_batch_ubo_data.u_dithering != new_dithering);
  m_batch_ubo_data.u_dithering = new_dithering;

  if (needs_other_window)
  {
    m_draw_mode.ClearTextureWindowChangedFlag();

    m_batch_ubo_data.u_texture_window_and[0] = static_cast<uint32_t>(m_draw_mode.texture_window.and_x);
    m_batch_ubo_data.u_texture_window_and[1] = static_cast<uint32_t>(m_draw_mode.texture_window.and_y);
    m_batch_ubo_data.u_texture_window_or[0] = static_cast<uint32_t>(m_draw_mode.texture_window.or_x);
    m_batch_ubo_data.u_texture_window_or[1] = static_cast<uint32_t>(m_draw_mode.texture_window.or_y);
    m_batch_ubo_dirty = true;
  }

  if (m_drawing_area_changed)
  {
    m_drawing_area_changed = false;
    m_batch_area_differs = true;

    if (m_pgxp_depth_buffer && m_last_depth_z < 1.0f)
      ClearDepthBuffer();

    if (m_sw_renderer)
    {
      GPUBackendSetDrawingAreaCommand* cmd = m_sw_renderer->NewSetDrawingAreaCommand();
      cmd->new_area = m_drawing_area;
      m_sw_renderer->PushCommand(cmd);
    }
  }

  LoadVertices();
}

const GPUTexturePageLayers::Page& GPU_HW::FindTexturePage(GPUTextureMode texture_mode)
{
  static constexpr GPUTexturePageLayers::Page NO_PAGE;

  const GPUTextureMode mode =
    static_cast<GPUTextureMode>(static_cast<uint8_t>(texture_mode) & ~static_cast<uint8_t>(GPUTextureMode::RawTextureBit));
  if (!IsTexturePageCacheEnabled() || !GPUTexturePageCache::IsCacheableTextureMode(mode))
    return NO_PAGE;

  static_assert(GPUDrawModeReg::TEXTURE_PAGE_MASK < 0x100u);
  const uint32_t source = (m_draw_mode.mode_reg.bits & GPUDrawModeReg::TEXTURE_PAGE_MASK) |
                          (static_cast<uint32_t>(mode) << 8) |
                          (static_cast<uint32_t>(m_draw_mode.palette_reg) << 16);
  FoundPage& found = m_found_pages[(source * 0x9E3779B1u) >> 26];
  if (found.source != source || found.changes != GetNumPageChanges())
  {
    LookUpTexturePage(mode);
    found = {source, GetNumPageChanges(), m_found_page};
  }
  else
  {
    m_found_page = found.page;
  }
  return m_found_page;
}

void GPU_HW::LookUpTexturePage(GPUTextureMode mode)
{
  m_found_page = {};

  GPUTexturePageCache::SourceKey key;
  key.page_x = static_cast<uint16_t>(m_draw_mode.texture_page_x);
  key.page_y = static_cast<uint16_t>(m_draw_mode.texture_page_y);
  // 16-bit pages have no palette, and are the same with any.
  if (mode != GPUTextureMode::Direct16Bit)
  {
    key.palette_x = static_cast<uint16_t>(m_draw_mode.texture_palette_x);
    key.palette_y = static_cast<uint16_t>(m_draw_mode.texture_palette_y);
  }
  key.mode = mode;

  const GPUTexturePageCache::LookupResult lookup =
    m_texture_page_cache.Lookup(key, m_vram_shadow.data(), m_page_frame_number);
  if (lookup.slot == GPUTexturePageCache::NO_SLOT)
    return;

  GPUTexturePageLayers::Page& decoded = m_decoded_pages[lookup.slot];
  if (lookup.valid)
  {
    m_found_page = FindReplacedPage(lookup.slot, key) ? m_replaced_pages[lookup.slot].composed->page : decoded;
    return;
  }
  if (m_page_decodes_this_frame >= MAX_PAGE_DECODES_PER_FRAME)
    return;

  const uint64_t completed_fence = GetCompletedTexturePageFence();
  GPUTexturePageLayers::Page page = m_page_layers.Take(completed_fence);
  if (!page.IsValid() && GrowTexturePageArray())
    page = m_page_layers.Take(completed_fence);
  if (!page.IsValid())
  {
    if (!m_page_layers.CanAddArray() || !CreateTexturePageArray(m_page_layers.GetNumArrays(), GPUTexturePageCache::PAGE_TEXELS,
                                m_page_layers.GetLayersPerArray()))
    {
      return;
    }
    m_page_layers.AddArray(m_page_frame_number);
    page = m_page_layers.Take(completed_fence);
  }

  if (!UploadTexturePage(page, key))
  {
    m_page_layers.Release(page, GetTexturePageFence(), m_page_frame_number);
    return;
  }

  // Its content is another one now.
  ReplacedPage& replaced = m_replaced_pages[lookup.slot];
  ReleaseReplacedPage(replaced);
  replaced.state = ReplacedPageState::Unknown;

  if (decoded.IsValid())
  {
    // Before its layer gets the fence of the last draw that has it.
    if (GetBatchVertexCount() > 0)
      FlushRender();
    m_page_layers.Release(decoded, GetTexturePageFence(), m_page_frame_number);
    m_found_pages.fill({});
  }
  decoded = page;
  m_texture_page_cache.MarkDecoded(lookup.slot);
  m_page_decodes_this_frame++;
  m_found_page = FindReplacedPage(lookup.slot, key) ? replaced.composed->page : page;
}

bool GPU_HW::GrowTexturePageArray()
{
  const uint32_t num_layers = m_page_layers.GetGrownArrayLayers();
  if (num_layers == 0)
    return false;

  // A batch that is waiting only has pages that are still in use.
  std::vector<uint32_t> used_layers;
  used_layers.reserve(m_page_layers.GetNumLayers());
  for (const GPUTexturePageLayers::Page& page : m_decoded_pages)
  {
    if (page.IsValid())
      used_layers.push_back(page.layer);
  }
  std::sort(used_layers.begin(), used_layers.end());

  const ReplacedPageArray replaced =
    ReplaceTexturePageArray(0, GPUTexturePageCache::PAGE_TEXELS, num_layers, used_layers);
  if (replaced == ReplacedPageArray::Failed)
    return false;
  if (replaced == ReplacedPageArray::Empty)
    m_texture_page_cache.DiscardDecodedPages();

  m_page_layers.GrowArray(num_layers);
  return true;
}

bool GPU_HW::FindReplacedPage(uint32_t slot, const GPUTexturePageCache::SourceKey& key)
{
  if (m_replaced_page_scale == 0 || m_replaced_pack_number != g_texture_replacements.GetPackNumber())
    return false;

  const auto are_same = [](const std::vector<TextureReplacements::PagePicture>& lhs,
                           const std::vector<TextureReplacements::PagePicture>& rhs) {
    return std::equal(lhs.begin(), lhs.end(), rhs.begin(), rhs.end(), [](const auto& l, const auto& r) { return l.IsSame(r); });
  };

  ReplacedPage& replaced = m_replaced_pages[slot];
  const GPUTexturePageCache::HashCacheKey& content = m_texture_page_cache.GetContent(slot);
  const uint32_t page_words = 64u << static_cast<uint32_t>(key.mode);
  const uint64_t revision =
    GetVRAMRegionRevision(key.page_x, key.page_x + page_words, key.page_y, key.page_y + GPUTexturePageCache::PAGE_TEXELS);
  if (replaced.state == ReplacedPageState::Unknown || replaced.revision != revision)
  {
    // The content is the same as before, but it may be of other uploads now.
    std::vector<TextureReplacements::PagePicture> pictures = g_texture_replacements.FindPagePictures(
      key.mode, key.page_x, key.page_y, key.palette_x, key.palette_y);
    if (replaced.state == ReplacedPageState::Unknown || !are_same(pictures, replaced.pictures))
    {
      ReleaseReplacedPage(replaced);
      replaced.state = pictures.empty() ? ReplacedPageState::None : ReplacedPageState::Waiting;
      replaced.pictures = std::move(pictures);
      if (replaced.state == ReplacedPageState::Waiting)
      {
        const auto it = std::find_if(m_composed_pages.begin(), m_composed_pages.end(), [&](const ComposedPage& composed) {
          return composed.content == content && are_same(composed.pictures, replaced.pictures);
        });
        if (it != m_composed_pages.end())
          UseComposedPage(replaced, *it);
      }
    }
    replaced.revision = revision;
  }

  if (replaced.state != ReplacedPageState::Waiting)
    return replaced.state == ReplacedPageState::Ready;

  if (!g_texture_replacements.LoadPagePictures(replaced.pictures))
    return false;
  if (std::all_of(replaced.pictures.begin(), replaced.pictures.end(),
                  [](const TextureReplacements::PagePicture& picture) { return picture.IsDamaged(); }))
  {
    replaced.state = ReplacedPageState::None;
    return false;
  }

  const uint32_t page_size = GPUTexturePageCache::PAGE_TEXELS * m_replaced_page_scale;
  const uint32_t page_bytes = page_size * page_size * sizeof(uint32_t);
  if (m_replaced_bytes_this_frame + page_bytes > MAX_REPLACED_BYTES_PER_FRAME)
  {
    m_replaced_page_waits_for_turn = true;
    return false;
  }

  const GPUTexturePageLayers::Page page = TakeReplacedLayer();
  if (!page.IsValid())
    return false;

  if (!UploadReplacedPage(page, key, replaced.pictures, m_replaced_page_scale))
  {
    m_replaced_layers.Release({page.array - FIRST_REPLACED_ARRAY, page.layer}, GetTexturePageFence(), m_page_frame_number);
    m_replaced_page_waits_for_turn = true;
    return false;
  }

  // The images aren't needed again for it.
  for (TextureReplacements::PagePicture& picture : replaced.pictures)
    picture.image.reset();
  m_replaced_bytes_this_frame += page_bytes;

  ComposedPage& composed = m_composed_pages.emplace_back();
  composed.content = content;
  composed.pictures = replaced.pictures;
  composed.page = page;
  UseComposedPage(replaced, composed);
  return true;
}

void GPU_HW::UseComposedPage(ReplacedPage& replaced, ComposedPage& composed)
{
  composed.users++;
  replaced.composed = &composed;
  replaced.state = ReplacedPageState::Ready;
}

GPUTexturePageLayers::Page GPU_HW::TakeReplacedLayer()
{
  const uint64_t completed_fence = GetCompletedTexturePageFence();
  GPUTexturePageLayers::Page page = m_replaced_layers.Take(completed_fence);
  if (!page.IsValid() && (m_replaced_arrays_failed || m_replaced_layers.GetNumArrays() >= NUM_ARRAYS_WITH_UNUSED_PAGES) &&
      FreeUnusedComposedPage(completed_fence))
  {
    page = m_replaced_layers.Take(completed_fence);
  }
  if (!page.IsValid() && !m_replaced_arrays_failed && m_replaced_layers.CanAddArray())
  {
    if (CreateTexturePageArray(FIRST_REPLACED_ARRAY + m_replaced_layers.GetNumArrays(),
                               GPUTexturePageCache::PAGE_TEXELS * m_replaced_page_scale,
                               m_replaced_layers.GetLayersPerArray()))
    {
      m_replaced_layers.AddArray(m_page_frame_number);
      page = m_replaced_layers.Take(completed_fence);
    }
    else
    {
      m_replaced_arrays_failed = true;
      if (FreeUnusedComposedPage(completed_fence))
        page = m_replaced_layers.Take(completed_fence);
    }
  }

  if (page.IsValid())
    page.array += FIRST_REPLACED_ARRAY;
  else
    m_replaced_layers_short = true;
  return page;
}

void GPU_HW::ReleaseReplacedPage(ReplacedPage& replaced)
{
  if (!replaced.composed)
    return;

  ComposedPage& composed = *std::exchange(replaced.composed, nullptr);
  m_found_pages.fill({});
  if (--composed.users > 0)
    return;

  // Before it gets the fence of the last draw that has it.
  if (GetBatchVertexCount() > 0)
    FlushRender();
  composed.fence = GetTexturePageFence();
  composed.last_used_frame = m_page_frame_number;
}

bool GPU_HW::FreeUnusedComposedPage(uint64_t completed_fence)
{
  auto oldest = m_composed_pages.end();
  for (auto it = m_composed_pages.begin(); it != m_composed_pages.end(); ++it)
  {
    if (it->users == 0 && it->fence <= completed_fence &&
        (oldest == m_composed_pages.end() || it->last_used_frame < oldest->last_used_frame))
    {
      oldest = it;
    }
  }
  if (oldest == m_composed_pages.end())
    return false;

  m_replaced_layers.Release({oldest->page.array - FIRST_REPLACED_ARRAY, oldest->page.layer}, oldest->fence,
                            oldest->last_used_frame);
  m_composed_pages.erase(oldest);
  return true;
}

void GPU_HW::FreeReplacedLayers()
{
  // What the last frames didn't draw goes first. The layers can be used again when the GPU is done with them.
  if (m_replaced_layers.GetNumFreeLayers() > 0 ||
      std::any_of(m_composed_pages.begin(), m_composed_pages.end(), [](const ComposedPage& page) { return page.users == 0; }))
  {
    return;
  }

  static constexpr uint64_t MIN_AGE_FRAMES = 2;
  std::vector<std::pair<uint64_t, uint32_t>> old_pages;
  for (uint32_t slot = 0; slot < GPUTexturePageCache::MAX_ENTRIES; slot++)
  {
    const uint64_t last_used_frame = m_texture_page_cache.GetLastUsedFrame(slot);
    if (m_replaced_pages[slot].composed && last_used_frame + MIN_AGE_FRAMES <= m_page_frame_number)
      old_pages.emplace_back(last_used_frame, slot);
  }

  if (!old_pages.empty())
  {
    std::sort(old_pages.begin(), old_pages.end());
    old_pages.resize(std::min<size_t>(old_pages.size(), std::max(m_replaced_layers.GetLayersPerArray() / 2u, 4u)));
    for (const auto& [last_used_frame, slot] : old_pages)
    {
      ReleaseReplacedPage(m_replaced_pages[slot]);
      m_replaced_pages[slot].state = ReplacedPageState::Unknown;
    }
  }
  else if (m_replaced_page_scale > 1)
  {
    // All of them are for one scene. In a smaller size there is room for more.
    m_replaced_scale_limit = m_replaced_page_scale - 1u;
    Log_InfoPrintf("Too many replaced texture pages in a frame, making them only %u times larger", m_replaced_scale_limit);
    UpdateReplacementScaleLimit();
  }
}

void GPU_HW::UpdateReplacementScaleLimit()
{
  g_texture_replacements.SetScaleLimit(std::min(m_resolution_scale, m_replaced_scale_limit));
}

void GPU_HW::UpdateReplacedPages()
{
  // Uploads whose texture wasn't loaded yet. No draw is waiting now.
  std::vector<TextureReplacements::VRAMWriteReplacementResult> uploads;
  const bool images_arrived = g_texture_replacements.BeginFrame();
  g_texture_replacements.CollectReadyVRAMWriteReplacements(&uploads);
  for (const TextureReplacements::VRAMWriteReplacementResult& upload : uploads)
  {
    BlitVRAMReplacementTexture(upload.texture.get(), upload.x * m_resolution_scale, upload.y * m_resolution_scale,
                               upload.width * m_resolution_scale, upload.height * m_resolution_scale);
  }

  m_replaced_bytes_this_frame = 0;
  if (std::exchange(m_replaced_layers_short, false))
  {
    FreeReplacedLayers();
    m_num_replaced_changes++;
  }
  if (images_arrived || m_replaced_page_waits_for_turn)
    m_num_replaced_changes++;
  m_replaced_page_waits_for_turn = false;

  const uint32_t pack_number = g_texture_replacements.GetPackNumber();
  if (m_replaced_pack_number != pack_number)
  {
    for (ReplacedPage& replaced : m_replaced_pages)
    {
      ReleaseReplacedPage(replaced);
      replaced = {};
    }
    for (const ComposedPage& composed : m_composed_pages)
    {
      m_replaced_layers.Release({composed.page.array - FIRST_REPLACED_ARRAY, composed.page.layer}, composed.fence,
                                composed.last_used_frame);
    }
    m_composed_pages.clear();
    m_replaced_page_scale = 0;
    m_replaced_pack_number = pack_number;
    m_num_replaced_changes++;
  }

  if (m_replaced_page_scale == 0)
  {
    while (m_replaced_layers.IsLastArrayFree(GetCompletedTexturePageFence()))
    {
      m_replaced_layers.RemoveLastArray();
      DestroyTexturePageArray(FIRST_REPLACED_ARRAY + m_replaced_layers.GetNumArrays());
    }

    const uint32_t scale = g_texture_replacements.GetPageScale();
    if (m_replaced_layers.GetNumArrays() == 0 && scale != 0)
    {
      // 16 MiB for an array of the smallest ones, and up to 32 MiB for the others.
      static constexpr std::array<uint32_t, TextureReplacements::MAX_PAGE_SCALE> LAYERS_PER_ARRAY = {{64, 32, 14, 8}};
      m_replaced_layers = GPUTexturePageLayers(LAYERS_PER_ARRAY[scale - 1u], MAX_REPLACED_ARRAYS);
      m_replaced_page_scale = scale;
      m_replaced_arrays_failed = false;
      m_num_replaced_changes++;
      if (UsesLargerPages())
        PrepareLargerPageShaders();
    }
  }
  else if (m_page_frame_number % 64u == 0)
  {
    const uint64_t completed_fence = GetCompletedTexturePageFence();
    for (auto it = m_composed_pages.begin(); it != m_composed_pages.end();)
    {
      if (it->users != 0 || it->fence > completed_fence ||
          it->last_used_frame + GPUTexturePageLayers::UNUSED_ARRAY_FRAMES > m_page_frame_number)
      {
        ++it;
        continue;
      }
      m_replaced_layers.Release({it->page.array - FIRST_REPLACED_ARRAY, it->page.layer}, it->fence, it->last_used_frame);
      it = m_composed_pages.erase(it);
    }
    if (m_replaced_layers.IsLastArrayUnused(completed_fence, m_page_frame_number))
    {
      m_replaced_layers.RemoveLastArray();
      DestroyTexturePageArray(FIRST_REPLACED_ARRAY + m_replaced_layers.GetNumArrays());
    }
  }
}

void GPU_HW::AgeTexturePages()
{
  m_page_decodes_this_frame = 0;
  m_page_frame_number++;
  m_texture_page_cache.Compact(m_page_frame_number);
  if (m_texture_page_cache.TakeHasFreedSlots())
  {
    for (uint32_t slot = 0; slot < GPUTexturePageCache::MAX_ENTRIES; slot++)
    {
      if (m_texture_page_cache.IsSlotAllocated(slot))
        continue;
      ReleaseReplacedPage(m_replaced_pages[slot]);
      m_replaced_pages[slot] = {};
      GPUTexturePageLayers::Page& page = m_decoded_pages[slot];
      if (!page.IsValid())
        continue;
      m_page_layers.Release(page, GetTexturePageFence(), m_page_frame_number);
      page = {};
    }
  }

  if (m_page_layers.IsLastArrayUnused(GetCompletedTexturePageFence(), m_page_frame_number))
  {
    m_page_layers.RemoveLastArray();
    DestroyTexturePageArray(m_page_layers.GetNumArrays());
  }

  UpdateReplacedPages();
}

void GPU_HW::DestroyTexturePages()
{
  m_texture_page_cache.InvalidateAll();
  m_decoded_pages.fill({});
  m_found_pages.fill({});
  m_found_page = {};
  while (m_page_layers.GetNumArrays() > 0)
  {
    m_page_layers.RemoveLastArray();
    DestroyTexturePageArray(m_page_layers.GetNumArrays());
  }

  for (ReplacedPage& replaced : m_replaced_pages)
    replaced = {};
  m_composed_pages.clear();
  m_replaced_page_scale = 0;
  while (m_replaced_layers.GetNumArrays() > 0)
  {
    m_replaced_layers.RemoveLastArray();
    DestroyTexturePageArray(FIRST_REPLACED_ARRAY + m_replaced_layers.GetNumArrays());
  }
}

void GPU_HW::FlushRender()
{
  if (!m_batch_current_vertex_ptr)
    return;

  const uint32_t vertex_count = GetBatchVertexCount();
  UnmapBatchVertexPointer(vertex_count);

  if (vertex_count == 0)
    return;

  SetScissorFromDrawingArea();
  m_batch_bounds = PixelBounds::None();
  m_batch_area_differs = true;
  m_drawn_page_features = m_batch_page_features;
  m_batch_page_features = 0;
  m_batch_untextured_area = 0;

  const Common::Rectangle<uint32_t> drawn_rect = m_batch_drawn_rect;
  m_batch_drawn_rect = Common::Rectangle<uint32_t>();
  m_num_two_pass_shapes = 0;

  if (NeedsTwoPassRendering())
  {
    // Two-pass: upload once for OnlyOpaque and once for OnlyTransparent so
    // each pass sees its matching u_render_mode value without an extra upload.
    m_batch_ubo_data.u_render_mode = static_cast<uint32_t>(BatchRenderMode::OnlyOpaque);
    UploadUniformBuffer(&m_batch_ubo_data, sizeof(m_batch_ubo_data));
    DrawBatchVertices(BatchRenderMode::OnlyOpaque, m_batch_base_vertex, vertex_count);
    m_batch_ubo_data.u_render_mode = static_cast<uint32_t>(BatchRenderMode::OnlyTransparent);
    UploadUniformBuffer(&m_batch_ubo_data, sizeof(m_batch_ubo_data));
    DrawBatchVertices(BatchRenderMode::OnlyTransparent, m_batch_base_vertex, vertex_count);
    m_batch_ubo_dirty = false;
  }
  else
  {
    const BatchRenderMode render_mode = m_batch.GetRenderMode();
    const uint32_t new_render_mode = static_cast<uint32_t>(render_mode);
    m_batch_ubo_dirty |= (m_batch_ubo_data.u_render_mode != new_render_mode);
    m_batch_ubo_data.u_render_mode = new_render_mode;

    if (m_batch_ubo_dirty)
    {
      UploadUniformBuffer(&m_batch_ubo_data, sizeof(m_batch_ubo_data));
      m_batch_ubo_dirty = false;
    }

    DrawBatchVertices(render_mode, m_batch_base_vertex, vertex_count);
  }

  // Only now: a copy for this batch must not count what the batch itself draws.
  m_vram_dirty_rects[static_cast<uint8_t>(VRAMDirtyKind::Drawn)].Include(drawn_rect);
  if (m_batch.texture_mode == GPUTextureMode::Disabled)
    CheckTexturePageOverwritten(drawn_rect);
}

GPU_HW::ShaderCompileProgressTracker::ShaderCompileProgressTracker(std::string title, uint32_t total)
  : m_title(std::move(title)), m_min_time(Common::Timer::ConvertSecondsToValue(1.0)),
    m_update_interval(Common::Timer::ConvertSecondsToValue(0.1)), m_start_time(Common::Timer::GetValue()),
    m_last_update_time(0), m_progress(0), m_total(total)
{
}

void GPU_HW::ShaderCompileProgressTracker::Increment()
{
  m_progress++;

  const uint64_t tv = Common::Timer::GetValue();
  if ((tv - m_start_time) >= m_min_time && (tv - m_last_update_time) >= m_update_interval)
  {
    g_host_interface->DisplayLoadingScreen(m_title.c_str(), 0, static_cast<int>(m_total), static_cast<int>(m_progress));
    m_last_update_time = tv;
  }
}
