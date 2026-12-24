#pragma once
#include "common/util/dimensional_array.h"
#include "common/vulkan/staging_texture.h"
#include "common/vulkan/stream_buffer.h"
#include "common/vulkan/texture.h"
#include "core/gpu/hw/gpu_hw.h"
#include "core/gpu/hw/gpu_hw_texture_cache.h"
#include "core/gpu/texture_replacements.h"
#include "core/system/host_display.h"
#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>
#include <ecr_api.h>

#define HAVE_VULKAN
#include <ecr_vulkan.h>

class LibecrVulkanHostDisplay final : public HostDisplay
{
public:
  LibecrVulkanHostDisplay();
  ~LibecrVulkanHostDisplay();

  static bool RequestHardwareRendererContext(ecr_hw_render_callback* cb);

  RenderAPI GetRenderAPI() const override;
  void* GetRenderDevice() const override;
  void* GetRenderContext() const override;

  bool CreateRenderDevice(const WindowInfo& wi, std::string_view adapter_name, bool debug_device,
                          bool threaded_presentation) override;
  bool InitializeRenderDevice(std::string_view shader_cache_directory, bool debug_device,
                              bool threaded_presentation) override;
  void DestroyRenderDevice() override;

  void ResizeRenderWindow(int32_t new_window_width, int32_t new_window_height) override;

  bool ChangeRenderWindow(const WindowInfo& new_wi) override;

  std::unique_ptr<HostDisplayTexture> CreateTexture(uint32_t width, uint32_t height, uint32_t layers, uint32_t levels, uint32_t samples,
                                                    HostDisplayPixelFormat format, const void* data, uint32_t data_stride,
                                                    bool dynamic = false) override;
  bool SupportsDisplayPixelFormat(HostDisplayPixelFormat format) const override;
  bool BeginSetDisplayPixels(HostDisplayPixelFormat format, uint32_t width, uint32_t height, void** out_buffer,
                             uint32_t* out_pitch) override;
  void EndSetDisplayPixels() override;

  bool Render(const FrameInfo& info) override;

protected:
  bool CreateResources() override;
  void DestroyResources() override;
  void RenderSoftwareCursor(int32_t left, int32_t top, int32_t width, int32_t height, HostDisplayTexture* texture_handle);

  void RenderDisplay(int32_t left, int32_t top, int32_t width, int32_t height, void* texture_handle, uint32_t texture_width,
                     int32_t texture_height, int32_t texture_view_x, int32_t texture_view_y, int32_t texture_view_width,
                     int32_t texture_view_height, VkSampler sampler);

private:
  static constexpr VkFormat FRAMEBUFFER_FORMAT = VK_FORMAT_R8G8B8A8_UNORM;

  struct PushConstants
  {
    float src_rect_left;
    float src_rect_top;
    float src_rect_width;
    float src_rect_height;
  };

  bool CheckFramebufferSize(uint32_t width, uint32_t height);

  VkDescriptorSetLayout m_descriptor_set_layout = VK_NULL_HANDLE;
  VkPipelineLayout m_pipeline_layout = VK_NULL_HANDLE;
  VkPipeline m_cursor_pipeline = VK_NULL_HANDLE;
  VkPipeline m_display_pipeline = VK_NULL_HANDLE;
  VkSampler m_point_sampler = VK_NULL_HANDLE;
  VkSampler m_linear_sampler = VK_NULL_HANDLE;

  Vulkan::Texture m_display_pixels_texture;
  Vulkan::StagingTexture m_upload_staging_texture;
  Vulkan::StagingTexture m_readback_staging_texture;

  ecr_hw_render_interface_vulkan* m_ri = nullptr;

  /// Offers the display texture to the frontend, which saves a pass that would only copy it.
  bool ShowDisplayTexture(uint32_t frame_width, uint32_t frame_height);

  Vulkan::Texture m_frame_texture;
  ecr_vulkan_image m_frame_view = {};
  VkFramebuffer m_frame_framebuffer = VK_NULL_HANDLE;
  VkRenderPass m_frame_render_pass = VK_NULL_HANDLE;
};

class GPU_HW_Vulkan : public GPU_HW
{
public:
  GPU_HW_Vulkan();
  ~GPU_HW_Vulkan() override;

  bool Initialize(HostDisplay* host_display) override;
  void Reset(bool clear_vram) override;
  bool DoState(StateWrapper& sw, HostDisplayTexture** host_texture, bool update_display) override;

  void ResetGraphicsAPIState() override;
  void RestoreGraphicsAPIState() override;
  void UpdateSettings() override;

protected:
  void ClearDisplay() override;
  void UpdateDisplay() override;
  void ReadVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height) override;
  void FillVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t color) override;
  void UpdateVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* data, bool set_mask, bool check_mask) override;
  void CopyVRAM(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y, uint32_t width, uint32_t height) override;
  void CopyToVRAMReadTexture(const Common::Rectangle<uint32_t>& rect) override;
  void SkipPendingReadbackPages(uint32_t pages) override
  {
    for (PendingReadback& pending : m_pending_readbacks)
      pending.skip_pages |= pages;
  }
  void UpdateDepthBufferFromMaskBit() override;
  void ClearDepthBuffer() override;
  void SetScissorFromDrawingArea() override;
  void MapBatchVertexPointer(uint32_t required_vertices) override;
  void UnmapBatchVertexPointer(uint32_t used_vertices) override;
  void UploadUniformBuffer(const void* data, uint32_t data_size) override;
  void DrawBatchVertices(BatchRenderMode render_mode, uint32_t base_vertex, uint32_t num_vertices) override;
  uint64_t QueryTextureReplacement(const TexturePageReplacement* replacement) override;
  bool SetTextureReplacement(const TexturePageReplacement* replacement) override;
  void ReadVRAMShadowForReplacements() override;

private:
  static constexpr uint32_t MAX_PUSH_CONSTANTS_SIZE = 64, TEXTURE_REPLACEMENT_BUFFER_SIZE = 48 * 1024 * 1024,
                            MAX_TEXTURE_REPLACEMENT_BUFFER_SIZE = 256 * 1024 * 1024;
  static constexpr size_t MAX_TEXTURE_REPLACEMENTS = 512;
  static constexpr VkFormat DISPLAY_FORMAT = VK_FORMAT_R8G8B8A8_UNORM;
  void SetCapabilities();
  void DestroyResources();

  ALWAYS_INLINE void InvalidateBatchState()
  {
    m_current_batch_pipeline = VK_NULL_HANDLE;
    m_current_batch_descriptor_set = VK_NULL_HANDLE;
    m_current_batch_descriptor_offset = UINT32_MAX;
    m_current_scissor_valid = false;
  }
  void BeginRenderPass(VkRenderPass render_pass, VkFramebuffer framebuffer, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                       const VkClearValue* clear_value = nullptr);
  /// Goes on with the open pass if there is one. The area is in pixels of the VRAM texture. overwrites_area: the first draw
  /// writes every pixel of it, colour and depth, so a new pass doesn't have to load them.
  void BeginVRAMRenderPass(const Common::Rectangle<uint32_t>& area, bool overwrites_area = false);
  void EndVRAMRenderPass();
  void EndRenderPass();

  // While a pass over the VRAM is open these are kept until it ends, see VRAMPass. Everything drawn in one has to go
  // through them.
  void BindPipeline(VkPipeline pipeline);
  void BindDescriptorSet(VkPipelineLayout layout, VkDescriptorSet set, const uint32_t* offset = nullptr);
  void PushFragmentConstants(VkPipelineLayout layout, const void* data, uint32_t size);
  void SetViewport(int32_t x, int32_t y, uint32_t width, uint32_t height);
  void SetScissor(int32_t x, int32_t y, uint32_t width, uint32_t height);
  void SetViewportAndScissor(int32_t x, int32_t y, uint32_t width, uint32_t height)
  {
    SetViewport(x, y, width, height);
    SetScissor(x, y, width, height);
  }
  void Draw(uint32_t num_vertices, uint32_t first_vertex);
  void DrawWithPipeline(VkPipeline pipeline);
  void ExecuteCommandBuffer(bool wait_for_completion, bool restore_state);

  bool CreatePipelineLayouts();
  bool CreateSamplers();

  bool CreateFramebuffer();
  void ClearFramebuffer();
  void DestroyFramebuffer();

  // The display texture takes as much memory as VRAM does, and only interlaced, 24-bit and multisampled pictures and
  // the adaptive downsampling need it. So it is created with the first of them.
  bool EnsureDisplayTexture();
  void ClearDisplayTextureContents();

  // Downsample-only resource lifecycle. Extracted from
  // Create/DestroyFramebuffer so a downsample-mode toggle can be
  // serviced WITHOUT the full framebuffer round-trip (ReadVRAM ->
  // recreate-everything -> UpdateVRAM). Used directly by
  // UpdateSettings when downsample_changed is the only thing that
  // differs, and called from Create/DestroyFramebuffer for the
  // full-rebuild path.
  bool CreateDownsampleResources(uint32_t texture_width, uint32_t texture_height, VkFormat texture_format);
  void DestroyDownsampleResources();
  void DestroyDownsamplePipelines();

  bool CreateVertexBuffer();
  bool CreateUniformBuffer();
  bool CreateTextureBuffer();

  bool CompilePipelines();
  void DestroyPipelines();

  // Lazy batch-fragment-shader-module + PSO compile path. Same
  // three-mode (Disabled / Enabled / Lazy) plumbing as the OpenGL
  // backend; see GPUShaderPrecompileMode in core/types.h
  // for the user-facing semantics.
  //
  // Dispatch matrix slots can't share a handle, because both
  // VkShaderModule and VkPipeline are raw handles destroyed via
  // SafeDestroyShaderModule / SafeDestroyPipeline - two slots
  // holding the same handle would double-call vkDestroy*. So the
  // Reserved_*Direct16Bit dedup is applied at the *helper entry*
  // (texture_mode 3 -> 2 and 7 -> 6 before the array index is
  // computed) rather than by populating both slots. The dup slots
  // for texture_mode 3 / 7 remain VK_NULL_HANDLE for the lifetime
  // of the GPU backend; SafeDestroy* handles VK_NULL_HANDLE
  // gracefully so DestroyPipelines doesn't trip on them.
  // The filter parameter selects which sub-cube of m_batch_pipelines /
  // m_batch_fragment_shaders the lookup and slow-path compile target.
  // The true_color / scaled_dithering parameters extend the same
  // pattern to those per-session spec consts on m_batch_pipelines
  // only - they do not affect SPIR-V blob choice so the FS module
  // cache stays a single 5D array shared across (true_color,
  // scaled_dithering) combos. Main-thread draw callers pass
  // (m_texture_filtering, m_true_color, m_scaled_dithering); the
  // background thread passes those it was started with. Both helpers
  // are reentrant under the same tuple - the
  // slot publish under m_batch_shader_mutex handles the race winner.
  VkShaderModule GetBatchFragmentShader(GPUTextureFilter filter, uint8_t render_mode, uint8_t texture_mode,
                                        bool dithering, bool interlacing, bool cached_pages, bool no_depth);

  enum class BatchPipelineUse
  {
    Prepare,   // compile ahead of the first draw
    Draw,      // needed now, so don't wait for the background thread
    CacheOnly, // only put it into the pipeline cache; returns null
  };
  // depth_test: 0 writes the depth, 1 also checks the mask bits with it, 2 is for the depth of PGXP. The depth buffer isn't
  // touched at all with this one, for the time in which nothing needs it.
  static constexpr uint8_t BATCH_WITHOUT_DEPTH = 3;
  static bool HasBatchPipelineWithoutDepth(GPUTextureFilter filter, uint8_t texture_mode)
  {
    // The other filters take much longer than the depth does.
    return filter == GPUTextureFilter::Nearest || texture_mode == static_cast<uint8_t>(GPUTextureMode::Disabled);
  }
  VkPipeline GetBatchPipeline(BatchPipelineUse use, GPUTextureFilter filter, bool true_color, bool scaled_dithering,
                              uint8_t depth_test, uint8_t render_mode, uint8_t texture_mode, uint8_t transparency_mode,
                              bool dithering, bool interlacing, bool cached_pages);
  // The same with a cell of the current settings, see PackBatchCell().
  VkPipeline GetBatchPipeline(BatchPipelineUse use, uint32_t cell);

  // Lazy non-batch PSO compile path. GetVRAMFillPipeline / GetVRAMCopyPipeline / GetDisplayPipeline
  // / etc. helpers: each non-batch pipeline (VRAM fill / copy /
  // write / update depth / readback, display, downsample) is
  // built on first use rather than unconditionally at GPU init.
  //
  // Unlike the batch helpers these helpers run main-thread-only.
  // The Lazy worker pre-fills them via the main-thread pre-fill
  // pass in CompilePipelines BEFORE spawning the batch worker, so
  // by the time gameplay begins all 18-ish non-batch slots are
  // filled and no contention can occur.
  //
  // The shared fullscreen-quad / UV-quad vertex shader modules are
  // cached as members so each helper can reach them without
  // re-running glslang + vkCreateShaderModule on every call.
  VkShaderModule GetFullscreenQuadVertexShader();
  VkShaderModule GetUVQuadVertexShader();
  VkPipeline GetVRAMFillPipeline(uint8_t wrapped, uint8_t interlaced);
  VkPipeline GetVRAMCopyPipeline(uint8_t depth_test);
  VkPipeline GetVRAMReplacementPipeline();
  VkPipeline GetVRAMWritePipeline(uint8_t depth_test);
  VkPipeline GetVRAMUpdateDepthPipeline();
  VkPipeline GetVRAMReadbackPipeline();
  VkPipeline GetDisplayPipeline(uint8_t depth_24, uint8_t interlace_mode);
  VkPipeline GetDownsampleFirstPassPipeline();
  VkPipeline GetDownsampleMidPassPipeline();
  VkPipeline GetDownsampleBlurPassPipeline();
  VkPipeline GetDownsampleCompositePassPipeline();

  // The background thread compiles all batch pipelines the current settings can need, unless precompiling is disabled.
  // It then stays to put pipelines that a draw had to compile by itself into the cache, and saves the cache: Android
  // gives an app no time for that when it ends it. Stopping takes one compile at most.
  void StartShaderCompileThread();
  void ShaderCompileThreadEntryPoint(bool true_color, bool scaled_dithering);
  void StopShaderCompileThread();

  // Cells of the pipelines that can be drawn with, see IsBatchPipelineReachable().
  std::vector<uint32_t> GetReachableBatchCells();

  // Packs the batch pipeline dimensions into one 32-bit cell key:
  // filter(3) | depth(2) | render(2) | texture(4) | transparency(3) |
  // dither(1) | interlacing(1) | cached_pages(1).
  static constexpr uint32_t PackBatchCell(uint8_t filter, uint8_t depth_test, uint8_t render_mode,
                                          uint8_t texture_mode, uint8_t transparency_mode, uint8_t dithering,
                                          uint8_t interlacing, uint8_t cached_pages)
  {
    return (static_cast<uint32_t>(filter) & 0x7u) | ((static_cast<uint32_t>(depth_test) & 0x3u) << 3) |
           ((static_cast<uint32_t>(render_mode) & 0x3u) << 5) | ((static_cast<uint32_t>(texture_mode) & 0xFu) << 7) |
           ((static_cast<uint32_t>(transparency_mode) & 0x7u) << 11) |
           ((static_cast<uint32_t>(dithering) & 0x1u) << 14) | ((static_cast<uint32_t>(interlacing) & 0x1u) << 15) |
           ((static_cast<uint32_t>(cached_pages) & 0x1u) << 16);
  }

  /// Makes room for an upload in m_texture_replacment_stream_buffer. May execute the command buffer.
  bool ReserveTextureReplacementMemory(uint32_t size);

  bool BlitVRAMReplacementTexture(const TextureReplacementTexture* tex, uint32_t dst_x, uint32_t dst_y, uint32_t width, uint32_t height);

  // Hardware texture page cache. A page is decoded from m_vram_shadow into an image that nothing recorded so far
  // samples, by commands that run before those of the frame, so the render pass goes on. The image it had before is
  // kept for reuse, and draws that are already recorded still find their contents there.
  struct PageImage
  {
    Vulkan::Texture texture;
    VkDescriptorSet descriptor_set = VK_NULL_HANDLE;
    uint64_t last_used_fence = 0;
    uint64_t released_frame = 0;
  };

  std::unique_ptr<PageImage> CreatePageImage();
  // An image that the GPU is done with, or a new one.
  std::unique_ptr<PageImage> TakePageImage();
  void ReleasePageImage(uint32_t slot);
  void DestroyPageCacheResources();
  // Takes the images from cache slots that were compacted away, and frees those that weren't needed for long.
  void SweepUnusedPageImages();
  // Decodes the page and records its upload. Returns false when there is no room for it.
  bool CPUDecodeAndUploadPage(uint32_t slot, const GPUTexturePageCache::SourceKey& key);
  // True when the current batch may be drawn through the page cache.
  bool ShouldUsePageCache(uint32_t texture_mode) const;
  bool IsTexturePageCacheEnabled() const override;
  void DoTexturePageCacheState(StateWrapper& sw) override { m_texture_page_cache.DoState(sw); }

  void OnVRAMDrawnRectangle(uint32_t left, uint32_t right, uint32_t top, uint32_t bottom) override;
  void OnVRAMWrittenRectangle(uint32_t left, uint32_t right, uint32_t top, uint32_t bottom,
                              bool shadow_is_authoritative) override;

  GPUTexturePageCache m_texture_page_cache;
  std::array<std::unique_ptr<PageImage>, GPUTexturePageCache::MAX_ENTRIES> m_page_images;
  std::deque<std::unique_ptr<PageImage>> m_free_page_images; // the one released first is at the front
  Vulkan::StreamBuffer m_page_stream_buffer;
  // Decoded page texture format. A1R5G5B5 is used when the device supports it:
  // it stores the exact PS1 5551 word (half the VRAM and bandwidth of RGBA8).
  VkFormat m_page_texture_format = VK_FORMAT_R8G8B8A8_UNORM;
  bool m_page_texture_16bit = false;
  uint64_t m_page_frame_number = 0;
  // Decodes performed in the frame currently being ended, used to budget the
  // decode work in DrawBatchVertices.
  uint32_t m_page_decodes_this_frame = 0;
  // A move that uses many new pages can queue dozens of decodes in a single
  // frame (CPU decode + staging allocation + page texture creation). Spread
  // them over subsequent frames and let the direct VRAM path cover the
  // not-yet-decoded pages instead of stalling the frame.
  static constexpr uint32_t MAX_PAGE_DECODES_PER_FRAME = 6;
  // Room for the pages of the frames that can be in flight, also at 32 bits a texel.
  static constexpr uint32_t PAGE_STREAM_BUFFER_SIZE = 8 * 1024 * 1024;
  static constexpr uint32_t FREE_PAGE_IMAGE_FRAMES = 600;

  // Cached-page batch pipelines, same dimension order as m_batch_pipelines.
  // Only the Nearest filter with the three plain texture formats is ever
  // filled; the remaining slots stay empty.
  DimensionalArray<std::atomic<VkPipeline>, 2, 2, 5, 9, 4, 4, 2, 2, 7> m_batch_cached_pipelines{};
  DimensionalArray<std::atomic<VkShaderModule>, 2, 2, 9, 4, 7, 2> m_batch_cached_fragment_shaders{};

  // Composited texture page (texpage-*) GPU resources. Keyed by the manager's
  // replacement id, which is stable per page/mode/palette; `revision` detects
  // content changes so the texture can be refreshed at the frame boundary
  // while the previous revision stays bound (no native/replacement flicker).
  struct TextureReplacementGPUEntry
  {
    Vulkan::Texture texture;
    VkDescriptorSet descriptor_set = VK_NULL_HANDLE;
    uint64_t revision = 0;
    uint64_t last_used = 0;
  };
  bool UploadTextureReplacement(const TexturePageReplacement& replacement, TextureReplacementGPUEntry* entry);
  void DestroyTextureReplacementEntries();
  void DestroyRetiredTextureReplacementEntries();

  void DownsampleFramebuffer(Vulkan::Texture& source, uint32_t left, uint32_t top, uint32_t width, uint32_t height);
  void DownsampleFramebufferBoxFilter(Vulkan::Texture& source, uint32_t left, uint32_t top, uint32_t width, uint32_t height);
  void DownsampleFramebufferAdaptive(Vulkan::Texture& source, uint32_t left, uint32_t top, uint32_t width, uint32_t height);

  VkRenderPass m_current_render_pass = VK_NULL_HANDLE;

  struct VRAMPassCommand
  {
    enum class Type : uint32_t
    {
      BindPipeline,
      BindDescriptorSet,
      PushConstants,
      SetViewport,
      SetScissor,
      Draw
    };

    Type type;
    union
    {
      VkPipeline pipeline;
      struct
      {
        VkPipelineLayout layout;
        VkDescriptorSet set;
        uint32_t offset;
        bool has_offset;
      } set;
      struct
      {
        VkPipelineLayout layout;
        uint32_t size;
        uint32_t index;
      } constants;
      VkViewport viewport;
      VkRect2D scissor;
      struct
      {
        uint32_t num_vertices;
        uint32_t first_vertex;
      } draw;
    };
  };

  // Tiled GPUs load and store all of the render area for every pass. It has to be told when the pass begins, and only at
  // the end is it known what has been drawn to: so a pass is kept here, and goes to the command buffer when it ends.
  struct VRAMPass
  {
    std::vector<VRAMPassCommand> commands;
    std::vector<uint32_t> constants;
    Common::Rectangle<uint32_t> area;
    Common::Rectangle<uint32_t> overwritten_area; // by the first draw
    bool open = false;
    bool with_depth = false;

    VRAMPassCommand& Add(VRAMPassCommand::Type type)
    {
      VRAMPassCommand& command = commands.emplace_back();
      command.type = type;
      return command;
    }
  };
  VRAMPass m_vram_pass;
  VkExtent2D m_vram_render_area_granularity = {1, 1};

  std::array<std::array<VkRenderPass, 2>, 2> m_vram_render_passes{}; // [with depth][everything is overwritten]
  VkRenderPass m_vram_render_pass = VK_NULL_HANDLE;                   // the one with depth that loads
  VkRenderPass m_vram_clear_render_pass = VK_NULL_HANDLE;
  VkRenderPass m_vram_update_depth_render_pass = VK_NULL_HANDLE;
  VkRenderPass m_display_load_render_pass = VK_NULL_HANDLE;
  VkRenderPass m_display_discard_render_pass = VK_NULL_HANDLE;
  VkRenderPass m_vram_readback_render_pass = VK_NULL_HANDLE;

  VkDescriptorSetLayout m_batch_descriptor_set_layout = VK_NULL_HANDLE;
  VkDescriptorSetLayout m_single_sampler_descriptor_set_layout = VK_NULL_HANDLE;
  VkDescriptorSetLayout m_vram_write_descriptor_set_layout = VK_NULL_HANDLE;

  VkPipelineLayout m_batch_pipeline_layout = VK_NULL_HANDLE;
  VkPipelineLayout m_no_samplers_pipeline_layout = VK_NULL_HANDLE;
  VkPipelineLayout m_single_sampler_pipeline_layout = VK_NULL_HANDLE;
  VkPipelineLayout m_vram_write_pipeline_layout = VK_NULL_HANDLE;

  Vulkan::Texture m_vram_texture;
  Vulkan::Texture m_vram_depth_texture;
  Vulkan::Texture m_vram_read_texture;
  Vulkan::Texture m_vram_readback_texture;
  Vulkan::StagingTexture m_vram_readback_staging_texture;
  Vulkan::Texture m_display_texture;
  bool m_use_ssbos_for_vram_writes = false;

  // VRAM shadow readbacks for texture replacement matching are asynchronous:
  // the encode and GPU->buffer copy are recorded into the frame's command
  // buffer and submitted without waiting, and the staging texture is copied
  // into the shadow at a later frame boundary once its fence has signalled.
  // Blocking on the copy here stalled the emulation thread and caused dropped
  // frames and audio underruns.
  struct PendingReadback
  {
    Vulkan::StagingTexture staging;
    uint64_t fence_counter = 0;
    uint32_t left = 0;
    uint32_t top = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t skip_pages = 0; // changed on the CPU side since
  };

  static constexpr size_t MAX_PENDING_READBACKS = 6;

  bool BeginVRAMReadback(uint32_t x, uint32_t y, uint32_t width, uint32_t height);
  void CompleteVRAMReadbacks();
  void DestroyReadbackResources();

  std::vector<PendingReadback> m_pending_readbacks;
  std::vector<Vulkan::StagingTexture> m_free_readback_staging_textures;

  VkFramebuffer m_vram_framebuffer = VK_NULL_HANDLE;
  VkFramebuffer m_vram_update_depth_framebuffer = VK_NULL_HANDLE;
  VkFramebuffer m_vram_readback_framebuffer = VK_NULL_HANDLE;
  VkFramebuffer m_display_framebuffer = VK_NULL_HANDLE;

  VkSampler m_point_sampler = VK_NULL_HANDLE;
  VkSampler m_linear_sampler = VK_NULL_HANDLE;
  VkSampler m_trilinear_sampler = VK_NULL_HANDLE;

  VkDescriptorSet m_batch_descriptor_set = VK_NULL_HANDLE;
  VkDescriptorSet m_vram_copy_descriptor_set = VK_NULL_HANDLE;
  VkDescriptorSet m_vram_read_descriptor_set = VK_NULL_HANDLE;
  VkDescriptorSet m_vram_write_descriptor_set = VK_NULL_HANDLE;
  VkDescriptorSet m_display_descriptor_set = VK_NULL_HANDLE;

  Vulkan::StreamBuffer m_vertex_stream_buffer;
  Vulkan::StreamBuffer m_uniform_stream_buffer;
  Vulkan::StreamBuffer m_texture_stream_buffer;

  uint32_t m_current_uniform_buffer_offset = 0;
  VkBufferView m_texture_stream_buffer_view = VK_NULL_HANDLE;

  // [filter][true_color][scaled_dithering][depth_test][render_mode][texture_mode][transparency_mode][dithering][interlacing]
  //
  // Three outermost dimensions are the "near-instant toggle"
  // settings: each represents a per-session value baked into every
  // PSO via spec const (true_color = id 106, scaled_dithering = id
  // 105) or structural SPIR-V blob selection (filter). Indexing by
  // the current m_texture_filtering / m_true_color / m_scaled_dith-
  // ering means toggling any of them in the core options menu does
  // NOT flush the cache: the previous sub-cube remains valid,
  // populated, and instantly addressable when the user cycles back.
  // CompilePipelines on such a toggle populates the new sub-cube
  // (Enabled mode synchronous, Lazy via worker, Disabled lazy
  // fault-in). DestroyPipelines still does a full sweep - it is
  // reached only on a NON-dimensioned shader-affecting change
  // (resolution scale, MSAA, per-sample shading, UV limits, chroma
  // smoothing, downsample mode, PGXP depth, colour perspective,
  // precompile mode), which flips per-session state applied to
  // EVERY sub-cube and therefore invalidates all of them at once.
  //
  // The six inner dimensions are the per-batch / per-draw state
  // that GetBatchPipeline indexes today: depth-test mode, render
  // mode, texture mode, transparency mode, per-call dithering bit
  // (m_batch.dithering, NOT m_scaled_dithering), and the
  // interlacing bit. These are passed to GetBatchPipeline as
  // explicit arguments from DrawBatchVertices and the precompile
  // loop.
  //
  // The background thread walks only the current filter, true_color
  // and scaled_dithering. Cycling back to others is instant.
  //
  // std::atomic<VkPipeline> rather than a plain VkPipeline so the
  // draw path can sample a slot without taking any lock. The slow
  // path (slot still null after the atomic load) compiles the PSO
  // lock-free, then takes m_batch_shader_mutex briefly to publish
  // into the slot under a double-check. The fast path - which is
  // what DrawBatchVertices hits once a slot has been filled either
  // by the precompile worker or by an earlier main-thread fault-in
  // - is a single memory_order_acquire load with no kernel calls
  // and no serialisation against the worker.
  DimensionalArray<std::atomic<VkPipeline>, 2, 2, 5, 9, 4, 4, 2, 2, 7> m_batch_pipelines{};

  // Persistent vertex / fragment shader modules and shadergen for
  // the lazy and background-thread compile paths. These used to be
  // locals in CompilePipelines and were leaked on success; now they
  // live for the lifetime of this GPU backend so the lazy PSO
  // builder can reach them at draw time, and DestroyPipelines tears
  // them down properly.
  //
  // Dup slots for texture_mode 3 / 7 stay VK_NULL_HANDLE; the
  // helper-entry remap (see GetBatchFragmentShader) routes all
  // accesses through the canonical slots 2 / 6.
  //
  // m_batch_shader_mutex serialises only the PUBLISH step of the
  // lazy batch helpers - writing a freshly-compiled VkPipeline /
  // VkShaderModule back into the matrix slot, under a double-check
  // for "did another thread win the race". The slow operations
  // themselves (glslang -> SPIR-V, vkCreateShaderModule,
  // vkCreateGraphicsPipelines) all run WITHOUT this mutex held:
  //     g_vulkan_shader_cache has a mutex of its own for them.
  // The FAST path - draw-time lookup of an already-filled slot -
  // does NOT take this mutex; it uses an atomic load on the slot
  // itself. See the comment on m_batch_pipelines above for why
  // this matters.
  std::mutex m_batch_shader_mutex;
  std::thread m_shader_compile_thread;
  std::vector<uint32_t> m_shader_compile_cells; // not changed while the thread runs
  std::atomic<bool> m_shader_compile_thread_quit{false};

  // What a draw asks the background thread to do, under the mutex.
  std::mutex m_shader_compile_request_mutex;
  std::condition_variable m_shader_compile_request;
  std::vector<uint32_t> m_uncached_batch_cells;
  bool m_pipeline_cache_save_requested = false;

  DimensionalArray<std::atomic<VkShaderModule>, 2> m_batch_vertex_shaders{};              // [textured]
  DimensionalArray<std::atomic<VkShaderModule>, 2, 2, 9, 4, 7, 2> m_batch_fragment_shaders{};   // [no depth][filter][render][texture][dither][interlace]

  // Shared vertex shaders used by all non-batch pipelines. Cached
  // here so the lazy non-batch helpers don't run glslang +
  // vkCreateShaderModule on every call - first GetXxxQuadVertexShader
  // call populates them, subsequent calls return the cached handle.
  // DestroyPipelines tears them down via SafeDestroyShaderModule.
  VkShaderModule m_fullscreen_quad_vertex_shader = VK_NULL_HANDLE;
  VkShaderModule m_uv_quad_vertex_shader = VK_NULL_HANDLE;

  // [wrapped][interlaced]
  DimensionalArray<VkPipeline, 2, 2> m_vram_fill_pipelines{};

  // [depth_test]
  std::array<VkPipeline, 2> m_vram_write_pipelines{};
  std::array<VkPipeline, 2> m_vram_copy_pipelines{};

  VkPipeline m_vram_readback_pipeline = VK_NULL_HANDLE;
  VkPipeline m_vram_update_depth_pipeline = VK_NULL_HANDLE;
  VkPipeline m_vram_replacement_pipeline = VK_NULL_HANDLE;

  // [depth_24][interlace_mode]
  DimensionalArray<VkPipeline, 3, 2> m_display_pipelines{};

  // texture replacements
  Vulkan::Texture m_vram_write_replacement_texture;
  VkDescriptorSet m_vram_replacement_descriptor_set = VK_NULL_HANDLE;
  Vulkan::StreamBuffer m_texture_replacment_stream_buffer;

  // texture page replacements
  VkDescriptorSet m_current_replacement_descriptor_set = VK_NULL_HANDLE;
  std::unordered_map<uint64_t, TextureReplacementGPUEntry> m_texture_replacement_entries;
  uint64_t m_texture_replacement_used_counter = 0;

  // Replacement page textures are uploaded at the frame boundary. Uploading
  // while a frame is being recorded can submit the command buffer and rebind
  // pipeline state in the middle of a batched draw, which shows up as
  // flickering textures and wrong colors. Draws that reference a not-yet-
  // uploaded page simply use the VRAM path for that frame.
  std::unordered_map<uint64_t, TexturePageReplacement> m_pending_replacement_uploads;

  // Entries replaced by a newer revision at the previous frame boundary. They
  // are kept alive one extra frame so in-flight command buffers that still
  // reference the old descriptor set/texture cannot use freed resources.
  std::vector<TextureReplacementGPUEntry> m_retired_replacement_entries;

  // downsampling
  Vulkan::Texture m_downsample_texture;
  VkRenderPass m_downsample_render_pass = VK_NULL_HANDLE;
  Vulkan::Texture m_downsample_weight_texture;
  VkRenderPass m_downsample_weight_render_pass = VK_NULL_HANDLE;
  VkFramebuffer m_downsample_weight_framebuffer = VK_NULL_HANDLE;

  struct SmoothMipView
  {
    VkImageView image_view = VK_NULL_HANDLE;
    VkDescriptorSet descriptor_set = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
  };
  std::vector<SmoothMipView> m_downsample_mip_views;

  VkPipelineLayout m_downsample_pipeline_layout = VK_NULL_HANDLE;
  VkDescriptorSetLayout m_downsample_composite_descriptor_set_layout = VK_NULL_HANDLE;
  VkPipelineLayout m_downsample_composite_pipeline_layout = VK_NULL_HANDLE;
  VkDescriptorSet m_downsample_composite_descriptor_set = VK_NULL_HANDLE;
  VkPipeline m_downsample_first_pass_pipeline = VK_NULL_HANDLE;
  VkPipeline m_downsample_mid_pass_pipeline = VK_NULL_HANDLE;
  bool m_adaptive_downsample_unavailable = false;
  VkPipeline m_downsample_blur_pass_pipeline = VK_NULL_HANDLE;
  VkPipeline m_downsample_composite_pass_pipeline = VK_NULL_HANDLE;

  VkPipeline m_current_batch_pipeline = VK_NULL_HANDLE;
  VkDescriptorSet m_current_batch_descriptor_set = VK_NULL_HANDLE;
  uint32_t m_current_batch_descriptor_offset = UINT32_MAX;
  VkRect2D m_current_scissor = {};
  bool m_current_scissor_valid = false;
};
