#pragma once
#include "common/util/heap_array.h"
#include "core/gpu/gpu.h"
#include "core/gpu/hw/gpu_hw_texture_cache.h"
#include "core/gpu/hw/gpu_hw_texture_layers.h"
#include "core/gpu/texture_replacements.h"
#include "core/system/host_display.h"
#include <arm_neon.h>
#include <cstddef>
#include <cstring>
#include <list>
#include <string>
#include <tuple>
#include <utility>
class GPU_SW_Backend;
struct GPUBackendCommand;
struct GPUBackendDrawCommand;

class GPU_HW : public GPU
{
public:
  enum class BatchRenderMode : uint8_t
  {
    TransparencyDisabled,
    TransparentAndOpaque,
    OnlyOpaque,
    OnlyTransparent
  };

  enum class InterlacedRenderMode : uint8_t
  {
    None,
    InterleavedFields,
    SeparateFields
  };

  explicit GPU_HW(uint32_t page_array_layers);
  virtual ~GPU_HW();

  virtual bool Initialize(HostDisplay* host_display) override;
  virtual void Reset(bool clear_vram) override;
  virtual bool DoState(StateWrapper& sw, HostDisplayTexture** host_texture, bool update_display) override;

protected:
  static constexpr uint32_t VRAM_UPDATE_TEXTURE_BUFFER_SIZE = 4 * 1024 * 1024, VERTEX_BUFFER_SIZE = 4 * 1024 * 1024,
                       UNIFORM_BUFFER_SIZE = 2 * 1024 * 1024, MAX_BATCH_VERTEX_COUNTER_IDS = 65536 - 2,
                       MAX_VERTICES_FOR_RECTANGLE =
                         6 * (((MAX_PRIMITIVE_WIDTH + (TEXTURE_PAGE_WIDTH - 1)) / TEXTURE_PAGE_WIDTH) + 1u) *
                         (((MAX_PRIMITIVE_HEIGHT + (TEXTURE_PAGE_HEIGHT - 1)) / TEXTURE_PAGE_HEIGHT) + 1u);

  /// A layer of each array of decoded pages, and what is in all of it: a texel that leaves the vertex colour as it is, and
  /// isn't blended. An opaque primitive without a texture is one with this.
  static constexpr uint32_t NEUTRAL_LAYER = 0;
  static constexpr uint32_t NEUTRAL_TEXEL = 128; // of 255 for each colour, and no mask bit

  struct BatchVertex
  {
    float x;
    float y;
    float z;
    float w;
    uint32_t color;
    uint32_t texpage;
    uint16_t u; // 16-bit texcoords are needed for 256 extent rectangles
    uint16_t v;
    uint32_t uv_limits;

    ALWAYS_INLINE void Set(float x_, float y_, float z_, float w_, uint32_t color_, uint32_t texpage_, uint16_t packed_texcoord,
                           uint32_t uv_limits_)
    {
      x         = x_;
      y         = y_;
      z         = z_;
      w         = w_;
      color     = color_;
      texpage   = texpage_;
      u         = packed_texcoord & 0xFF;
      v         = (packed_texcoord >> 8);
      uv_limits = uv_limits_;
    }

    ALWAYS_INLINE void Set(float x_, float y_, float z_, float w_, uint32_t color_, uint32_t texpage_, uint16_t u_, uint16_t v_,
                           uint32_t uv_limits_)
    {
      x = x_;
      y = y_;
      z = z_;
      w = w_;
      color = color_;
      texpage = texpage_;
      u = u_;
      v = v_;
      uv_limits = uv_limits_;
    }

    /// What texpage has in a batch with decoded pages: the layer of the page and how the primitive is drawn.
    ALWAYS_INLINE static uint32_t PackPagePrimitive(uint32_t layer, GPUTransparencyMode transparency_mode,
                                                    uint32_t texture_window)
    {
      return layer | (static_cast<uint32_t>(transparency_mode) << 8) | (texture_window << 12);
    }
    static constexpr uint32_t PAGE_PRIMITIVE_WITHOUT_WINDOW = 0xFFF;
    /// The layer is the one with NEUTRAL_TEXEL, for the shaders that take every primitive for a textured one.
    ALWAYS_INLINE static uint32_t PackUntexturedPrimitive(GPUTransparencyMode transparency_mode)
    {
      static_assert(NEUTRAL_LAYER == 0);
      return (static_cast<uint32_t>(transparency_mode) << 8) | (1u << 11);
    }

    ALWAYS_INLINE static uint32_t PackUVLimits(uint32_t min_u, uint32_t max_u, uint32_t min_v, uint32_t max_v)
    {
      return min_u | (min_v << 8) | (max_u << 16) | (max_v << 24);
    }
  };

  struct BatchConfig
  {
    GPUTextureMode texture_mode = GPUTextureMode::Disabled;
    GPUTransparencyMode transparency_mode = GPUTransparencyMode::Disabled;
    bool dithering = false;
    bool interlacing = false;
    bool set_mask_while_drawing = false;
    bool check_mask_before_draw = false;
    bool use_depth_buffer = false;

    // Returns the render mode for this batch.
    BatchRenderMode GetRenderMode() const
    {
      return transparency_mode == GPUTransparencyMode::Disabled ? BatchRenderMode::TransparencyDisabled :
                                                                  BatchRenderMode::TransparentAndOpaque;
    }
  };

  struct BatchUBOData
  {
    uint32_t u_texture_window_and[2];
    uint32_t u_texture_window_or[2];
    float u_src_alpha_factor;
    float u_dst_alpha_factor;
    uint32_t u_interlaced_displayed_field;
    uint32_t u_set_mask_while_drawing;
    // Per-session fields. These used to be baked into the GLSL
    // source at shadergen time via DefineMacro / CONSTANT-literal
    // emission, which forced a fresh shader compile for every value
    // (every resolution scale, every true_color flip, every
    // scaled_dithering flip). Routing them through the batch
    // uniform buffer instead means a toggle is a single 4-byte
    // cbuffer write picked up on the next FlushRender - no shader
    // recompile, no PSO rebuild, no batch matrix flush. Mirrors
    // what Vulkan spec consts do for the same settings on the
    // pre-baked SPIR-V path.
    uint32_t u_resolution_scale;
    uint32_t u_true_color;
    uint32_t u_scaled_dithering;
    // u_dithering: per-batch ordered dithering toggle (the PSX
    // GP0(E1).dither_enable bit). Used to live in the shader source
    // as a compile-time DITHERING macro and as a dim in the batch
    // FS / PSO matrices; now a runtime branch on the cbuffer field.
    // Set in SetDrawMode alongside m_batch.dithering. Mirror of
    // u_scaled_dithering's per-session shape, but the per-batch
    // granularity matches the underlying register write rate.
    uint32_t u_dithering;
    // u_interlacing: per-batch interlaced-rendering gate (0 = off,
    // 1 = on). Used to live as a compile-time INTERLACING macro
    // gating a discard block; now a runtime short-circuit branch on
    // the cbuffer field. u_interlaced_displayed_field above carries
    // the active-field LSB and is updated independently in the same
    // SetDrawMode block - the two fields are split so each can be
    // updated on its own cadence (field LSB per frame, interlacing
    // on/off on display-mode changes).
    uint32_t u_interlacing;
    // u_pgxp_depth: per-session PGXP-depth-buffer mode toggle (0 = off,
    // 1 = on). Used to live as a compile-time PGXP_DEPTH macro in the
    // batch VS source, selecting between a_pos.z (legacy mask-Z) and
    // a_pos.w (PGXP-computed Z) as the depth source. Now a runtime
    // ternary on the cbuffer field. The FS-side PGXP_DEPTH usage
    // (gating SV_Depth declaration) is NOT yet routed - it still
    // affects the FS entry-point signature - so toggling
    // m_pgxp_depth_buffer mid-session still triggers a FS / PSO
    // matrix rebuild via shader_source_changed. VS, however, stays
    // bound across the flip.
    uint32_t u_pgxp_depth;
    // u_uv_limits: per-session UV-clamping gate (0 = off, 1 = on).
    // Used to live as a compile-time UV_LIMITS macro driving the
    // a_uv_limits vertex input + v_uv_limits varying + body
    // population. Now a runtime branch on the cbuffer field. The
    // VS source is invariant under the bit (always writes
    // v_uv_limits, always declares a_uv_limits); the FS source is
    // invariant too (the texture-filtering arm uses v_uv_limits
    // unconditionally thanks to the settings-layer coupling between
    // TEXTURE_FILTERING != Nearest and m_using_uv_limits=true via
    // ShouldUseUVLimits(); the non-filtered arm is the cbuffer
    // runtime branch).
    uint32_t u_uv_limits;
    // u_render_mode: per-batch BatchRenderMode enum value (0/1/2/3).
    // 0=TransparencyDisabled, 1=TransparentAndOpaque, 2=OnlyOpaque,
    // 3=OnlyTransparent. The shader body branches on this scalar
    // instead of compile-time TRANSPARENCY / TRANSPARENCY_ONLY_OPAQUE
    // / TRANSPARENCY_ONLY_TRANSPARENT macros - the three booleans
    // are derived inside the FS body as (u_render_mode != 0),
    // (u_render_mode == 2), and (u_render_mode == 3) respectively.
    // The two-pass-rendering case in FlushRender re-uploads the UBO
    // with a different u_render_mode value between the OnlyOpaque
    // and OnlyTransparent DrawInstanced calls so each draw sees its
    // matching enum value. PSO blend state still varies by render
    // mode at the GraphicsPipelineBuilder level - the [render_mode]
    // matrix dim in m_batch_pipelines stays. Only the FS bytecode
    // is invariant across the flip post-routing.
    uint32_t u_render_mode;
    // How many times larger than the page the texture array is that this batch reads, 0 when it is as large. Only the
    // variants of the shaders for decoded pages have it.
    uint32_t u_page_scale;
    // Bit 0 selects perspective UV, bit 1 selects perspective color.
    // Reuses padding at offset 68; the batch block remains 80 bytes.
    uint32_t u_pgxp_interpolation;
    uint32_t u_padding[2];
  };
  static_assert(sizeof(BatchUBOData) == 80);
  static_assert(offsetof(BatchUBOData, u_pgxp_interpolation) == 68);

  struct VRAMFillUBOData
  {
    uint32_t u_dst_x;
    uint32_t u_dst_y;
    uint32_t u_end_x;
    uint32_t u_end_y;
    float u_fill_color[4];
    uint32_t u_interlaced_displayed_field;
  };

  struct VRAMWriteUBOData
  {
    uint32_t u_dst_x;
    uint32_t u_dst_y;
    uint32_t u_end_x;
    uint32_t u_end_y;
    uint32_t u_width;
    uint32_t u_height;
    uint32_t u_buffer_base_offset;
    uint32_t u_mask_or_bits;
    float u_depth_value;
    // Appended for the cbuffer-routed RESOLUTION_SCALE refactor.
    // Matches the trailing "uint u_resolution_scale, uint u_pad0"
    // members on the GLSL side in GenerateVRAMWriteFragmentShader.
    // u_pad0 brings total to 44 bytes (the compiler rounds the
    // cbuffer up to the next 16-byte multiple internally, but we
    // upload exactly sizeof(struct) bytes on every backend and the
    // shader never reads beyond u_resolution_scale).
    uint32_t u_resolution_scale;
    uint32_t u_pad0;
  };

  struct VRAMCopyUBOData
  {
    uint32_t u_src_x;
    uint32_t u_src_y;
    uint32_t u_dst_x;
    uint32_t u_dst_y;
    uint32_t u_end_x;
    uint32_t u_end_y;
    uint32_t u_width;
    uint32_t u_height;
    uint32_t u_set_mask_bit;
    float u_depth_value;
    // Appended for the cbuffer-routed RESOLUTION_SCALE refactor (this
    // commit). Matches the trailing "uint u_resolution_scale, uint u_pad0"
    // members on the GLSL side in GenerateVRAMCopyFragmentShader -
    // u_pad0 keeps the cbuffer 16-byte-aligned (std140 packs to
    // 16-byte rows; after u_depth_value at offset 36, adding one uint
    // would end at offset 40, but the row ends at 48 so we pad to
    // bring the total to 48 bytes).
    uint32_t u_resolution_scale;
    uint32_t u_pad0;
  };

  class ShaderCompileProgressTracker
  {
  public:
    ShaderCompileProgressTracker(std::string title, uint32_t total);

    void Increment();

  private:
    std::string m_title;
    uint64_t m_min_time;
    uint64_t m_update_interval;
    uint64_t m_start_time;
    uint64_t m_last_update_time;
    uint32_t m_progress;
    uint32_t m_total;
  };

  static constexpr std::tuple<float, float, float, float> RGBA8ToFloat(uint32_t rgba)
  {
    return std::make_tuple(static_cast<float>(rgba & UINT32_C(0xFF)) * (1.0f / 255.0f),
                           static_cast<float>((rgba >> 8) & UINT32_C(0xFF)) * (1.0f / 255.0f),
                           static_cast<float>((rgba >> 16) & UINT32_C(0xFF)) * (1.0f / 255.0f),
                           static_cast<float>(rgba >> 24) * (1.0f / 255.0f));
  }

  // The optional out-parameter only_dim_changed is set to true iff
  // *shaders_changed is true AND the change is confined to the
  // settings the backend's batch pipeline cache is dimensioned over
  // (currently: texture filter, true colour, scaled dithering).
  // Backends with a dimensioned batch cache (Vulkan) can read this
  // to skip DestroyPipelines on such a toggle, preserving previously-
  // built sub-cubes for instant return when the user cycles back.
  // Backends without the dimension can ignore
  // this and continue doing a full destroy + recompile on any
  // shaders_changed event.
  //
  // The optional out-parameter downsample_changed is set to true iff
  // the downsample mode setting has changed from the cached session
  // value. Downsample mode does NOT participate in either
  // *framebuffer_changed (unless Adaptive is involved on either
  // side of the transition, since Adaptive uses a different
  // display-texture width and an additional weight texture) or
  // *shaders_changed (downsample mode never affects batch
  // pipelines / batch fragment shaders). Backends opt into a
  // targeted downsample-only rebuild path by reading this flag;
  // Disabled <-> Box transitions cost a couple of small VkPipeline
  // / texture / framebuffer creates rather than a full VRAM
  // round-trip.
  void UpdateHWSettings(bool* framebuffer_changed, bool* shaders_changed,
                        bool* only_dim_changed = nullptr,
                        bool* downsample_changed = nullptr,
                        bool* shader_source_changed = nullptr,
                        bool* display_only_source_changed = nullptr);

  virtual void CopyToVRAMReadTexture(const Common::Rectangle<uint32_t>& rect) = 0;
  void UpdateDisplay() override;

  virtual void UpdateDepthBufferFromMaskBit() = 0;
  virtual void ClearDepthBuffer() = 0;
  virtual void SetScissorFromDrawingArea() = 0;
  virtual void MapBatchVertexPointer(uint32_t required_vertices) = 0;
  virtual void UnmapBatchVertexPointer(uint32_t used_vertices) = 0;
  virtual void UploadUniformBuffer(const void* uniforms, uint32_t uniforms_size) = 0;
  virtual void DrawBatchVertices(BatchRenderMode render_mode, uint32_t base_vertex, uint32_t num_vertices) = 0;

  uint32_t CalculateResolutionScale() const;
  GPUDownsampleMode GetDownsampleMode(uint32_t resolution_scale) const;

  ALWAYS_INLINE bool IsUsingMultisampling() const { return m_multisamples > 1; }
  ALWAYS_INLINE bool IsUsingDownsampling() const
  {
    return (m_downsample_mode != GPUDownsampleMode::Disabled && !m_GPUSTAT.display_area_color_depth_24);
  }

  // What changed in VRAM since it was copied to the texture that draws read from. Drawn and written areas are usually
  // far apart, and the written ones are often read through the page cache only, so there is a rectangle for each.
  enum class VRAMDirtyKind : uint8_t
  {
    Drawn,
    Written
  };
  static constexpr uint8_t NUM_VRAM_DIRTY_KINDS = 2;

  void SetFullVRAMDirtyRectangle()
  {
    m_vram_dirty_rects[static_cast<uint8_t>(VRAMDirtyKind::Written)].Set(0, 0, VRAM_WIDTH, VRAM_HEIGHT);
    m_draw_mode.SetTexturePageChanged();
  }
  /// Remembers where a polygon or a rectangle of the batch draws. Its right and bottom edges are not drawn.
  void IncludeBatchDrawnRectangle(int32_t left, int32_t right, int32_t top, int32_t bottom);
  void IncludeVRAMDirtyRectangle(const Common::Rectangle<uint32_t>& rect, VRAMDirtyKind kind);

  /// Makes the next textured primitive look again at what it reads, if the area has its texture page or palette.
  void CheckTexturePageOverwritten(const Common::Rectangle<uint32_t>& rect);

  /// For a primitive with these texture coordinates that is not in the batch yet: if it reads what was drawn after the
  /// copy that it would read from, draws the batch and has the copy made anew. The page is the one of the batch.
  void CheckTexelsOverwritten(uint32_t min_u, uint32_t max_u, uint32_t min_v, uint32_t max_v);

  /// Bit for each kind that changed something in one of these areas.
  uint8_t GetDirtyVRAMReadRects(const Common::Rectangle<uint32_t>& page,
                                const Common::Rectangle<uint32_t>& palette) const;
  void UpdateVRAMReadTexture(uint8_t rects);
  void UpdateVRAMReadTextureForCopy(const Common::Rectangle<uint32_t>& src_bounds);

  /// Backends call it before a batch that reads VRAM directly, not from a decoded page.
  void UpdateVRAMReadTextureForBatch();

  /// Marks the VRAM pages covered by [left, right) x [top, bottom) as having
  /// been modified by a draw, so the CPU-side shadow is refreshed before
  /// texture replacement hashing. Coordinates are top-left inclusive,
  /// bottom-right exclusive.
  void MarkVRAMShadowDirty(uint32_t left, uint32_t right, uint32_t top, uint32_t bottom);

  /// True if the CPU-side copy has what a read of this area would return.
  bool IsVRAMShadowCurrent(const Common::Rectangle<uint32_t>& rect) const;

  /// The area was read back to the CPU-side copy.
  void OnVRAMShadowRead(const Common::Rectangle<uint32_t>& rect);
  void OnVRAMShadowWritten(uint32_t x, uint32_t y, uint32_t width, uint32_t height, bool every_pixel);
  void UpdateVRAMShadow(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* data, bool set_mask,
                        bool check_mask);

  uint32_t GetBatchVertexSpace() const { return static_cast<uint32_t>(m_batch_end_vertex_ptr - m_batch_current_vertex_ptr); }
  uint32_t GetBatchVertexCount() const { return static_cast<uint32_t>(m_batch_current_vertex_ptr - m_batch_start_vertex_ptr); }
  uint32_t GetRequiredVerticesForCurrentCommand() const;
  void EnsureVertexBufferSpaceForCurrentCommand();

  /// The opaque pixels of all primitives come before the transparent ones of any when a batch is drawn in two passes. That
  /// is only the right order for primitives which don't overlap, so one that does begins a new batch. The triangles of a
  /// model share their edges and don't overlap, but the rectangles around them do.
  /// A rectangle of pixels as {left, top, -right, -bottom}, so that the least of each number makes the one around two.
  struct PixelBounds
  {
    int32x4_t value;

    ALWAYS_INLINE static PixelBounds None() { return {vdupq_n_s32(INT32_MAX)}; }
    ALWAYS_INLINE static PixelBounds Make(int32_t left, int32_t top, int32_t right, int32_t bottom)
    {
      const std::array<int32_t, 4> values = {{left, top, -right, -bottom}};
      return {vld1q_s32(values.data())};
    }
    ALWAYS_INLINE static PixelBounds Make(int32x2_t left_top, int32x2_t right_bottom)
    {
      return {vcombine_s32(left_top, vneg_s32(right_bottom))};
    }
    ALWAYS_INLINE void Include(const PixelBounds& rhs) { value = vminq_s32(value, rhs.value); }
    ALWAYS_INLINE bool Contains(const PixelBounds& rhs) const { return vmaxvq_u32(vcltq_s32(rhs.value, value)) == 0; }
  };

  struct TwoPassShape
  {
    static TwoPassShape Triangle(const BatchVertex& a, const BatchVertex& b, const BatchVertex& c);
    static TwoPassShape Rectangle(float left, float top, float right, float bottom);
    bool Overlaps(const TwoPassShape& rhs, float tolerance) const;
    bool HasEdgeBefore(const TwoPassShape& rhs, float tolerance) const;

    float left, top, right, bottom;
    std::array<float, 4> x, y; // a rectangle has all four
    uint32_t num_points;
  };
  /// Has to be called for a primitive before it is added when m_batch_area_differs is set.
  void CheckDrawingArea(const PixelBounds& primitive);
  void BreakTwoPassBatchOnOverlap(const TwoPassShape* shapes, uint32_t num_shapes);
  void ResetBatchVertexDepth();

  /// The depth buffer mirrors the mask bits of VRAM, for draws and writes that check them. Most games never do, so it is
  /// only kept up to date while something needs it. To be called before anything that checks the mask bit.
  void PrepareMaskDepth();

  /// For when mask bits change without the depth buffer. It is made again from VRAM when it is needed next.
  void InvalidateMaskDepth();

  /// Whether what is drawn has to update the depth buffer.
  ALWAYS_INLINE bool IsDepthBufferNeeded() const { return m_pgxp_depth_buffer || m_mask_depth_valid; }

  /// Returns the value to be written to the depth buffer for the current operation for mask bit emulation.
  ALWAYS_INLINE float GetCurrentNormalizedVertexDepth() const
  {
    return 1.0f - (static_cast<float>(m_current_depth) / 65535.0f);
  }

  /// Returns the interlaced mode to use when scanning out/displaying.
  ALWAYS_INLINE InterlacedRenderMode GetInterlacedRenderMode() const
  {
    if (IsInterlacedDisplayEnabled())
      return m_GPUSTAT.vertical_resolution ? InterlacedRenderMode::InterleavedFields :
                                             InterlacedRenderMode::SeparateFields;
    return InterlacedRenderMode::None;
  }

  /// Returns true if the specified texture filtering mode requires dual-source blending.
  ALWAYS_INLINE static bool TextureFilterRequiresDualSourceBlend(GPUTextureFilter filter)
  {
    return (filter == GPUTextureFilter::Bilinear || filter == GPUTextureFilter::JINC2 ||
            filter == GPUTextureFilter::xBR);
  }

  /// The filter to draw with. Without dual-source blending (Mali) the ones that need it are replaced by one that doesn't
  /// and that any GPU is fast enough for: JINC2 and xBR take ten times as long.
  GPUTextureFilter GetTextureFilter() const;

  /// Returns true if alpha blending should be enabled for drawing the current batch.
  ALWAYS_INLINE bool UseAlphaBlending(GPUTransparencyMode transparency_mode, BatchRenderMode render_mode) const
  {
    if (m_texture_filtering == GPUTextureFilter::Bilinear || m_texture_filtering == GPUTextureFilter::JINC2 ||
        m_texture_filtering == GPUTextureFilter::xBR)
      return true;
    if (transparency_mode == GPUTransparencyMode::Disabled || render_mode == BatchRenderMode::OnlyOpaque)
      return false;
    return true;
  }

  /// We need two-pass rendering when using BG-FG blending and texturing, as the transparency can be enabled
  /// on a per-pixel basis, and the opaque pixels shouldn't be blended at all. Without dual source blending this goes for
  /// the other modes too, but see BlendsWithMaskBit().
  ALWAYS_INLINE static bool NeedsTwoPassRendering(GPUTextureMode texture_mode, GPUTransparencyMode transparency_mode,
                                                  bool set_mask_while_drawing, bool supports_dual_source_blend)
  {
    return (texture_mode != GPUTextureMode::Disabled &&
            (transparency_mode == GPUTransparencyMode::BackgroundMinusForeground ||
             (!supports_dual_source_blend && transparency_mode != GPUTransparencyMode::Disabled &&
              !BlendsWithMaskBit(texture_mode, transparency_mode, set_mask_while_drawing, supports_dual_source_blend))));
  }
  ALWAYS_INLINE bool NeedsTwoPassRendering() const
  {
    return NeedsTwoPassRendering(m_batch.texture_mode, m_batch.transparency_mode, m_batch.set_mask_while_drawing,
                                 m_supports_dual_source_blend);
  }

  /// Without dual source blending there is only the alpha of the texel to say how much of the background stays. It is also
  /// the mask bit, which is set for the transparent texels and not for the opaque ones: 1 for the modes that add to the
  /// whole background, and a half for the one that adds to half of it. Subtracting doesn't work this way, and neither does
  /// it when the mask bit gets set for all of them.
  ALWAYS_INLINE static bool BlendsWithMaskBit(GPUTextureMode texture_mode, GPUTransparencyMode transparency_mode,
                                              bool set_mask_while_drawing, bool supports_dual_source_blend)
  {
    return (!supports_dual_source_blend && !set_mask_while_drawing && texture_mode != GPUTextureMode::Disabled &&
            transparency_mode != GPUTransparencyMode::Disabled &&
            transparency_mode != GPUTransparencyMode::BackgroundMinusForeground);
  }
  ALWAYS_INLINE bool BlendsWithMaskBit() const
  {
    return BlendsWithMaskBit(m_batch.texture_mode, m_batch.transparency_mode, m_batch.set_mask_while_drawing,
                             m_supports_dual_source_blend);
  }

  /// Everything but subtracting is one mode for a batch with decoded pages, as its vertices have the factors. Without dual
  /// source blending the factor of the background can't be in the shader.
  ALWAYS_INLINE static GPUTransparencyMode GetPageTransparencyMode(GPUTransparencyMode transparency_mode,
                                                                   bool supports_dual_source_blend)
  {
    return (supports_dual_source_blend && transparency_mode != GPUTransparencyMode::Disabled &&
            transparency_mode != GPUTransparencyMode::BackgroundMinusForeground) ?
             GPUTransparencyMode::BackgroundPlusForeground :
             transparency_mode;
  }

  /// Changes what the primitive is drawn with, or the batch that is waiting, so that both can be in one if that is
  /// possible: one with decoded pages can have primitives without a texture, opaque ones and blended ones.
  void MixWithBatch(GPUTextureMode* texture_mode, uint32_t* page_array, GPUTransparencyMode* transparency_mode,
                    bool dithering, bool interlacing);
  void SetBatchTransparencyMode(GPUTransparencyMode transparency_mode);

  /// Returns true if a given (render_mode, texture_mode) batch shader slot can
  /// actually be selected by the runtime at draw time. Used by the precompile
  /// loop and the background-compile worker to skip cells that the runtime
  /// would never bind, so we don't burn compile time on shaders
  /// that can't ever be used.
  ///
  /// Three classes of cell are structurally unreachable:
  ///
  ///   - texture_mode 3 (Reserved_Direct16Bit) is the same as 2, see GetBatchPipeline.
  ///
  ///   - Raw textures are drawn as the others with a vertex colour that changes nothing.
  ///
  ///   - OnlyOpaque / OnlyTransparent with texture_mode == Disabled.
  ///     NeedsTwoPassRendering short-circuits on (texture_mode != Disabled),
  ///     so untextured polys never go through the two-pass fallback path.
  ALWAYS_INLINE static bool IsBatchShaderReachable(BatchRenderMode render_mode, uint8_t texture_mode)
  {
    if (texture_mode == static_cast<uint8_t>(GPUTextureMode::Reserved_Direct16Bit) ||
        (texture_mode & static_cast<uint8_t>(GPUTextureMode::RawTextureBit)) != 0)
      return false;

    if ((render_mode == BatchRenderMode::OnlyOpaque || render_mode == BatchRenderMode::OnlyTransparent) &&
        texture_mode == static_cast<uint8_t>(GPUTextureMode::Disabled))
      return false;

    return true;
  }

  /// Returns true if FlushRender() can draw with this pipeline. depth_test is 0 for none, 1 for the mask bit and 2 for
  /// the PGXP depth buffer.
  static bool IsBatchPipelineReachable(uint8_t depth_test, BatchRenderMode render_mode, uint8_t texture_mode,
                                       GPUTransparencyMode transparency_mode, bool supports_dual_source_blend,
                                       bool pgxp_depth_buffer, bool cached_pages)
  {
    if (!IsBatchShaderReachable(render_mode, texture_mode) ||
        (cached_pages && transparency_mode != GetPageTransparencyMode(transparency_mode, supports_dual_source_blend)) ||
        (depth_test == 2 && !pgxp_depth_buffer))
    {
      return false;
    }

    BatchConfig config;
    config.transparency_mode = transparency_mode;
    const bool only_one_kind = (render_mode == BatchRenderMode::OnlyOpaque || render_mode == BatchRenderMode::OnlyTransparent);
    if (!only_one_kind && render_mode != config.GetRenderMode())
      return false;

    for (const bool set_mask_while_drawing : {false, true})
    {
      if (NeedsTwoPassRendering(static_cast<GPUTextureMode>(texture_mode), transparency_mode, set_mask_while_drawing,
                                supports_dual_source_blend) == only_one_kind)
      {
        return true;
      }
    }
    return false;
  }

  /// Total reachable cell count in the batch shader matrix, for sizing the
  /// progress tracker upfront in Enabled mode.
  static uint32_t CountReachableBatchShaders()
  {
    uint32_t count = 0;
    for (uint8_t rm = 0; rm < 4; rm++)
    {
      for (uint8_t tm = 0; tm < 9; tm++)
      {
        for (uint8_t d = 0; d < 2; d++)
        {
          for (uint8_t i = 0; i < 2; i++)
          {
            (void)d;
            (void)i;
            if (IsBatchShaderReachable(static_cast<BatchRenderMode>(rm), tm))
              count++;
          }
        }
      }
    }
    return count;
  }

  /// Returns true if the specified VRAM fill is oversized.
  ALWAYS_INLINE static bool IsVRAMFillOversized(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
  {
    return ((x + width) > VRAM_WIDTH || (y + height) > VRAM_HEIGHT);
  }

  ALWAYS_INLINE bool IsUsingSoftwareRendererForReadbacks() { return static_cast<bool>(m_sw_renderer); }

  void FillBackendCommandParameters(GPUBackendCommand* cmd) const;
  void FillDrawCommand(GPUBackendDrawCommand* cmd, GPURenderCommand rc) const;
  void UpdateSoftwareRenderer(bool copy_vram_from_hw);
  void ReadSoftwareRendererVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height);
  void UpdateSoftwareRendererVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* data, bool set_mask,
                                  bool check_mask);
  void FillSoftwareRendererVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t color);
  void CopySoftwareRendererVRAM(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y, uint32_t width, uint32_t height);

  void FillVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t color) override;
  void UpdateVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* data, bool set_mask, bool check_mask) override;
  void CopyVRAM(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y, uint32_t width, uint32_t height) override;
  void DispatchRenderCommand() override;
  void FlushRender() override;

  void CalcScissorRect(int* left, int* top, int* right, int* bottom);

  /// Computes the area affected by a VRAM transfer, including wrap-around of X.
  Common::Rectangle<uint32_t> GetVRAMTransferBounds(uint32_t x, uint32_t y, uint32_t width, uint32_t height) const;
  Common::Rectangle<uint32_t> GetVRAMReadbackBounds(uint32_t x, uint32_t y, uint32_t width, uint32_t height) const;

  /// Returns true if the VRAM copy shader should be used (oversized copies, masking).
  bool UseVRAMCopyShader(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y, uint32_t width, uint32_t height) const;

  VRAMFillUBOData GetVRAMFillUBOData(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t color) const;
  VRAMWriteUBOData GetVRAMWriteUBOData(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t buffer_offset, bool set_mask,
                                       bool check_mask) const;
  VRAMCopyUBOData GetVRAMCopyUBOData(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y, uint32_t width, uint32_t height) const;

  /// Expands a line into two triangles.
  void DrawLine(float x0, float y0, uint32_t col0, float x1, float y1, uint32_t col1, float depth, uint32_t texpage);

  /// Handles quads with flipped texture coordinate directions.
  /// Returns what has to be added to the texcoords of all vertices, U in the lower and V in the upper half.
  static uint32_t GetFlippedQuadTexcoordOffset(const BatchVertex* vertices, const uint16_t* texcoords);

  /// Sets the depth test flag for PGXP depth buffering.
  void SetBatchDepthBuffer(bool enabled);
  void CheckForDepthClear(const BatchVertex* vertices, uint32_t num_vertices);

  /// Draws a texture of the pack over the pixels of an upload.
  virtual bool BlitVRAMReplacementTexture(const TextureReplacementTexture* tex, uint32_t dst_x, uint32_t dst_y,
                                          uint32_t width, uint32_t height) = 0;

  // Bitmask of VRAM pages which have been drawn into since the CPU shadow was
  // last refreshed (32 pages of 64x256 words).
  uint32_t m_vram_shadow_dirty_pages = 0;

  /// UBO data for adaptive smoothing.
  struct SmoothingUBOData
  {
    float min_uv[2];
    float max_uv[2];
    float rcp_size[2];
  };

  /// Returns the number of mipmap levels used for adaptive smoothing.
  uint32_t GetAdaptiveDownsamplingMipLevels() const;

  /// Returns the UBO data for an adaptive smoothing pass.
  SmoothingUBOData GetSmoothingUBO(uint32_t level, uint32_t left, uint32_t top, uint32_t width, uint32_t height, uint32_t tex_width,
                                   uint32_t tex_height) const;

  HeapArray<uint16_t, VRAM_WIDTH * VRAM_HEIGHT> m_vram_shadow;
  std::unique_ptr<GPU_SW_Backend> m_sw_renderer;

  BatchVertex* m_batch_start_vertex_ptr = nullptr;
  BatchVertex* m_batch_end_vertex_ptr = nullptr;
  BatchVertex* m_batch_current_vertex_ptr = nullptr;
  uint32_t m_batch_base_vertex = 0;
  int32_t m_current_depth = 0;
  uint32_t m_frames_without_mask_checks = 0;
  bool m_mask_depth_valid = false;
  float m_last_depth_z = 1.0f;

  uint32_t m_resolution_scale = 1;
  uint32_t m_multisamples = 1;
  uint32_t m_max_resolution_scale = 1;
  uint32_t m_max_multisamples = 1;
  HostDisplay::RenderAPI m_render_api = HostDisplay::RenderAPI::None;
  bool m_true_color = true;

  union
  {
    BitField<uint8_t, bool, 0, 1> m_supports_per_sample_shading;
    BitField<uint8_t, bool, 1, 1> m_supports_dual_source_blend;
    BitField<uint8_t, bool, 2, 1> m_supports_adaptive_downsampling;
    BitField<uint8_t, bool, 3, 1> m_per_sample_shading;
    BitField<uint8_t, bool, 4, 1> m_scaled_dithering;
    BitField<uint8_t, bool, 5, 1> m_chroma_smoothing;

    uint8_t bits = 0;
  };

  GPUTextureFilter m_texture_filtering = GPUTextureFilter::Nearest;
  GPUDownsampleMode m_downsample_mode = GPUDownsampleMode::Disabled;
  bool m_using_uv_limits = false;
  bool m_pgxp_depth_buffer = false;

  // Previous-value cache of g_settings.gpu_shader_precompile_mode
  // so UpdateHWSettings can detect a runtime flip and route it
  // through the same destroy/recompile path the other shader-
  // affecting settings use. Without this, switching the mode at
  // runtime would silently fail to apply: the existing Lazy
  // worker would keep running (or not be spawned) regardless of
  // the new value, because shaders_changed wouldn't fire on a
  // pure precompile-mode change.
  GPUShaderPrecompileMode m_shader_precompile_mode = GPUShaderPrecompileMode::Lazy;

  BatchConfig m_batch;
  BatchUBOData m_batch_ubo_data = {};

  // Texture pages that are decoded on the CPU are layers of texture arrays. The vertices have the number of the layer
  // in place of the page and the palette, so a batch goes on when these change. A batch reads either decoded pages of
  // one array, or VRAM itself: what was drawn there, and pages that are not decoded yet.
  GPUTexturePageCache m_texture_page_cache;
  GPUTexturePageLayers m_page_layers;
  std::array<GPUTexturePageLayers::Page, GPUTexturePageCache::MAX_ENTRIES> m_decoded_pages; // for each entry of the cache
  uint32_t m_batch_page_array = GPUTexturePageLayers::NO_ARRAY; // none when it reads VRAM
  PixelBounds m_batch_scissor = PixelBounds::Make(0, 0, 0, 0);
  PixelBounds m_batch_bounds = PixelBounds::None(); // around its primitives, before any clipping

  // What the primitives of a batch with decoded pages have. The GPU is faster with a shader that has no more than that.
  static constexpr uint8_t BATCH_HAS_UNTEXTURED = 1, BATCH_HAS_WINDOW = 2, BATCH_HAS_MODULATED = 4;
  static constexpr uint32_t TEXTURE_WINDOW_MASK_BITS = 0x3FF; // of GP0(E2h), those without which there is no window
  uint8_t m_batch_page_features = 0;
  uint8_t m_drawn_page_features = 0; // of the batch that is drawn now
  ALWAYS_INLINE void AddToBatch(const PixelBounds& bounds, uint8_t page_features)
  {
    m_batch_bounds.Include(bounds);
    m_batch_page_features |= page_features;
    m_batch_untextured_area += m_untextured_command_area;
  }

  // Up to how many pixels, at the resolution of the output, an untextured primitive is drawn with textured ones.
  static constexpr uint32_t MAX_MIXED_UNTEXTURED_PIXELS = 16384;
  uint32_t m_untextured_command_area = 0; // of the current command in native pixels, 0 if it has a texture
  uint32_t m_batch_untextured_area = 0;
  uint32_t GetUntexturedCommandArea() const;

  /// With texels that stay within one repetition of the texture window, the window only moves them by a constant. Gives what
  /// it adds to the texture coordinates, packed like those of a vertex.
  ALWAYS_INLINE bool GetTextureWindowOffset(uint32_t min_u, uint32_t max_u, uint32_t min_v, uint32_t max_v,
                                            uint32_t* offset) const
  {
    const uint32_t replaced_u = (m_draw_mode.texture_window_value & 0x1Fu) * 8u;
    const uint32_t replaced_v = ((m_draw_mode.texture_window_value >> 5) & 0x1Fu) * 8u;
    // Nothing above the lowest bit that is replaced may differ.
    if ((replaced_u != 0 && (min_u ^ max_u) >= (replaced_u & (0u - replaced_u))) ||
        (replaced_v != 0 && (min_v ^ max_v) >= (replaced_v & (0u - replaced_v))))
    {
      return false;
    }
    *offset = (m_draw_mode.texture_window.or_x - (min_u & replaced_u)) +
              ((m_draw_mode.texture_window.or_y - (min_v & replaced_v)) << 16);
    return true;
  }
  bool m_batch_area_differs = true;                 // m_batch_scissor is not the drawing area

  // What FindTexturePage() has found, each at a place that depends on the page and the palette. Games go back and forth
  // between a few of them.
  struct FoundPage
  {
    uint32_t source = 0;
    uint32_t changes = 0; // see GetNumPageChanges(), which starts above
    GPUTexturePageLayers::Page page;
  };
  std::array<FoundPage, 64> m_found_pages;
  GPUTexturePageLayers::Page m_found_page; // the last one

  // With a texture pack, pages that it has pictures for are in larger layers of other arrays, with the pictures over them.
  // They belong to entries of the cache too: such a page is always of what is in VRAM now, and until its pictures are
  // loaded the decoded one is shown.
  static constexpr uint32_t FIRST_REPLACED_ARRAY = GPUTexturePageLayers::MAX_ARRAYS;
  static constexpr uint32_t MAX_REPLACED_ARRAYS = 8;
  static constexpr uint32_t MAX_PAGE_ARRAYS = FIRST_REPLACED_ARRAY + MAX_REPLACED_ARRAYS;

  enum class ReplacedPageState : uint8_t
  {
    Unknown, // not looked for yet
    None,
    Waiting, // for images, or for its turn
    Ready
  };
  /// Textures that move are often a few pictures in turn at the same place, so a page is kept when its content is gone from
  /// there. Putting it together again would cost far more than all the draws with it.
  struct ComposedPage
  {
    GPUTexturePageCache::HashCacheKey content;
    std::vector<TextureReplacements::PagePicture> pictures; // without the images
    GPUTexturePageLayers::Page page;
    uint32_t users = 0;
    uint64_t fence = 0; // of the last draws with it, and their frame, when it has no users
    uint64_t last_used_frame = 0;
  };
  std::list<ComposedPage> m_composed_pages;

  struct ReplacedPage
  {
    ReplacedPageState state = ReplacedPageState::Unknown;
    uint64_t revision = 0; // of its part of VRAM when it was looked for
    std::vector<TextureReplacements::PagePicture> pictures;
    ComposedPage* composed = nullptr;
  };
  std::array<ReplacedPage, GPUTexturePageCache::MAX_ENTRIES> m_replaced_pages; // for each entry of the cache
  GPUTexturePageLayers m_replaced_layers{0};
  uint32_t m_replaced_page_scale = 0; // 0 without a pack
  uint32_t m_replaced_pack_number = 0;
  uint32_t m_num_replaced_changes = 0;
  uint32_t m_replaced_bytes_this_frame = 0;
  bool m_replaced_page_waits_for_turn = false;
  bool m_replaced_layers_short = false;
  bool m_replaced_arrays_failed = false;
  uint32_t m_replaced_scale_limit = UINT32_MAX; // when there was no memory for the pages of one frame

  // What is put together in a frame at most. The rest shows its decoded pages until the next one.
  static constexpr uint32_t MAX_REPLACED_BYTES_PER_FRAME = 8u * 1024u * 1024u;

  // So many arrays are used before pages without users give up their layers, about 128 MB.
  static constexpr uint32_t NUM_ARRAYS_WITH_UNUSED_PAGES = 4;

  static bool IsReplacedPageArray(uint32_t array)
  {
    return array != GPUTexturePageLayers::NO_ARRAY && array >= FIRST_REPLACED_ARRAY;
  }

  /// The replaced page of an entry with a decoded one, if it is ready or can be made now.
  bool FindReplacedPage(uint32_t slot, const GPUTexturePageCache::SourceKey& key);
  void ReleaseReplacedPage(ReplacedPage& replaced);
  void UseComposedPage(ReplacedPage& replaced, ComposedPage& composed);
  /// Gives back the layer of the page that is without users for the longest time, if the GPU is done with it.
  bool FreeUnusedComposedPage(uint64_t completed_fence);
  GPUTexturePageLayers::Page TakeReplacedLayer();

  /// At the end of a frame, before anything of the next one is looked up.
  void UpdateReplacedPages();
  void FreeReplacedLayers();
  void UpdateReplacementScaleLimit();

  uint64_t m_page_frame_number = 2; // see the fences of the OpenGL backend
  uint32_t m_page_decodes_this_frame = 0;

  // A move that uses many new pages can queue dozens of decodes in a single frame. They are spread over the following
  // frames, and until then VRAM is read directly.
  static constexpr uint32_t MAX_PAGE_DECODES_PER_FRAME = 6;

  // The cache decodes from m_vram_shadow, which isn't kept up to date with the software renderer for readbacks.
  bool IsTexturePageCacheEnabled() const
  {
    return m_sw_renderer == nullptr;
  }

  uint32_t GetNumPageChanges() const
  {
    return m_texture_page_cache.GetNumChanges() + m_num_replaced_changes + g_texture_replacements.GetNumChanges();
  }

  /// The decoded page for the current page and palette of the draw mode. Not valid if VRAM has to be read.
  const GPUTexturePageLayers::Page& FindTexturePage(GPUTextureMode texture_mode);
  void LookUpTexturePage(GPUTextureMode mode);

  /// At the end of a frame: gives up pages and arrays that weren't needed for long.
  void AgeTexturePages();
  void DestroyTexturePages();

  /// Decodes the page into this layer.
  virtual bool UploadTexturePage(const GPUTexturePageLayers::Page& page, const GPUTexturePageCache::SourceKey& key) = 0;
  /// Puts the decoded page with the pictures over it into this layer.
  virtual bool UploadReplacedPage(const GPUTexturePageLayers::Page& page, const GPUTexturePageCache::SourceKey& key,
                                  const std::vector<TextureReplacements::PagePicture>& pictures, uint32_t scale) = 0;
  /// Makes or destroys the last of the texture arrays, or of those with replaced pages.
  virtual bool CreateTexturePageArray(uint32_t index, uint32_t page_size, uint32_t layers) = 0;
  virtual void DestroyTexturePageArray(uint32_t index) = 0;
  enum class ReplacedPageArray
  {
    Failed, // the one that was there stays
    Empty,  // the pages have to be decoded again
    Copied,
  };
  /// Puts a larger array in place of one, with what it has in these layers if the backend can copy them. Draws that are
  /// already recorded can still read the former one.
  virtual ReplacedPageArray ReplaceTexturePageArray(uint32_t index, uint32_t page_size, uint32_t layers,
                                       const std::vector<uint32_t>& used_layers) = 0;
  bool GrowTexturePageArray();
  /// Pages of a texture pack that are larger than those of the game have their own shaders. Called when there will be some.
  virtual void PrepareLargerPageShaders() = 0;
  bool UsesLargerPages() const { return m_replaced_page_scale > 1; }
  /// Of the commands that are being recorded, and of the last ones that the GPU has finished.
  virtual uint64_t GetTexturePageFence() const = 0;
  virtual uint64_t GetCompletedTexturePageFence() const = 0;

  // Rect-based texture cache notifications, for VRAM that is modified by CPU writes or GPU draws.
  // shadow_is_authoritative is false for check_mask writes and GPU-driven
  // copies: their result depends on GPU state the CPU shadow does not track,
  // so such rectangles are treated like draws by the cache.
  void OnVRAMDrawnRectangle(uint32_t left, uint32_t right, uint32_t top, uint32_t bottom)
  {
    if (!m_texture_page_cache.IsDrawnRectangle(left, top, right, bottom))
      m_texture_page_cache.AddDrawnRectangle(left, top, right, bottom);
  }
  void OnVRAMWrittenRectangle(uint32_t left, uint32_t right, uint32_t top, uint32_t bottom, bool shadow_is_authoritative)
  {
    m_texture_page_cache.AddWrittenRectangle(left, top, right, bottom, shadow_is_authoritative);
  }

  // Bounding box of VRAM area that the GPU has drawn into.
  std::array<Common::Rectangle<uint32_t>, NUM_VRAM_DIRTY_KINDS> m_vram_dirty_rects;
  Common::Rectangle<uint32_t> m_batch_drawn_rect; // what the batch that is being collected draws to

  /// Where the primitives of a batch that is drawn in two passes are, see BreakTwoPassBatchOnOverlap().
  std::array<TwoPassShape, 64> m_two_pass_shapes;
  uint32_t m_num_two_pass_shapes = 0;
  uint8_t m_batch_vram_read_rects = 0;            // to copy if it doesn't use a decoded page

  // Changed state
  bool m_batch_ubo_dirty = true;

private:
  static void WrapPolygonVertices(BatchVertex* vertices, std::array<int32_t, 2>* native_positions, uint32_t num_vertices);
  void LoadVertices();

  ALWAYS_INLINE void AddVertex(const BatchVertex& v)
  {
    std::memcpy(m_batch_current_vertex_ptr, &v, sizeof(BatchVertex));
    m_batch_current_vertex_ptr++;
  }

  template<typename... Args>
  ALWAYS_INLINE void AddNewVertex(Args&&... args)
  {
    m_batch_current_vertex_ptr->Set(std::forward<Args>(args)...);
    m_batch_current_vertex_ptr++;
  }
};
