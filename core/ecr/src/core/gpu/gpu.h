#pragma once
#include "common/util/bitfield.h"
#include "common/util/fifo_queue.h"
#include "common/util/rectangle.h"
#include "core/gpu/gpu_types.h"
#include "core/system/host_display.h"
#include "core/system/timers.h"
#include "core/types.h"
#include <algorithm>
#include <array>
#include <memory>
#include <utility>
#include <vector>

class StateWrapper;

class TimingEvent;
class Timers;

class GPU
{
  friend class GPU_Threaded;

public:
  enum class BlitterState : uint8_t
  {
    Idle,
    ReadingVRAM,
    WritingVRAM,
    DrawingPolyLine
  };

  enum class DMADirection : uint32_t
  {
    Off = 0,
    FIFO = 1,
    CPUtoGP0 = 2,
    GPUREADtoCPU = 3
  };

  static constexpr uint32_t MAX_FIFO_SIZE = 4096, DOT_TIMER_INDEX = 0, HBLANK_TIMER_INDEX = 1;

  /* Longer poly-lines are drawn in pieces, so the vertex buffer stays bounded. */
  static constexpr uint32_t MAX_POLYLINE_VERTICES = 1024;

  /* DMA time one command batch may take before it counts as GPU time; see ExecuteCommands(). */
  static constexpr TickCount MAX_DMA_TICKS_PER_BATCH = 65536;

  static constexpr uint16_t NTSC_TICKS_PER_LINE = 3413, NTSC_HSYNC_TICKS = 200, NTSC_TOTAL_LINES = 263,
                       PAL_TICKS_PER_LINE = 3406,
                       PAL_HSYNC_TICKS = 200, // actually one more on odd lines
    PAL_TOTAL_LINES = 314;

  static constexpr uint16_t NTSC_HORIZONTAL_ACTIVE_START = 488, NTSC_HORIZONTAL_ACTIVE_END = 3288,
                       NTSC_VERTICAL_ACTIVE_START = 16, NTSC_VERTICAL_ACTIVE_END = 256,
                       PAL_HORIZONTAL_ACTIVE_START = 487, PAL_HORIZONTAL_ACTIVE_END = 3282,
                       PAL_VERTICAL_ACTIVE_START = 20, PAL_VERTICAL_ACTIVE_END = 308;

  // Base class constructor.
  GPU();
  virtual ~GPU();

  virtual bool Initialize(HostDisplay* host_display);
  virtual void Reset(bool clear_vram);
  virtual bool DoState(StateWrapper& sw, HostDisplayTexture** save_to_texture, bool update_display);

  /// States with a texture get one in the native resolution from now on, for those that are kept in numbers and go back
  /// further than a few frames. Has to be the same for saving and loading a state.
  virtual void SetSmallStates(bool enabled) { m_small_states = enabled; }

  // Graphics API state reset/restore - call when drawing the UI etc.
  virtual void ResetGraphicsAPIState();
  virtual void RestoreGraphicsAPIState();

  void CPUClockChanged();

  // MMIO access
  uint32_t ReadRegister(uint32_t offset);
  void WriteRegister(uint32_t offset, uint32_t value);

  // DMA access
  void DMARead(uint32_t* words, uint32_t word_count);

  ALWAYS_INLINE bool BeginDMAWrite() const { return (m_GPUSTAT.dma_direction == DMADirection::CPUtoGP0); }
  ALWAYS_INLINE uint32_t GetDMAWriteSpace() const { return m_fifo.GetSpace(); }

  // Queues GP0 words with their source addresses or captured PGXP tokens.
  // Callers must stage wrapping transfers through a bounce buffer
  // so the data is contiguous.
  void DMAWrite(const uint32_t* words, uint32_t address, uint32_t increment, uint32_t word_count);
  void EndDMAWrite();

  /// True if the game has drawn, or changed what is on the display, since the last call.
  ALWAYS_INLINE bool TakePictureChanged() { return std::exchange(m_picture_changed, false); }

  /// To be asked after each frame of the console: whether the game has shown a new picture in it. Many games make one
  /// only every second or third frame.
  bool TakeNewPicture();

  /// Leaves out what was shown since the last call of TakeNewPicture().
  void ForgetNewPicture();

  /// Returns true if no data is being sent from VRAM to the DAC or that no portion of VRAM would be visible on screen.
  ALWAYS_INLINE bool IsDisplayDisabled() const
  {
    return m_GPUSTAT.display_disable || m_crtc_state.display_vram_width == 0 || m_crtc_state.display_vram_height == 0;
  }

  /// Returns true if scanout should be interlaced.
  ALWAYS_INLINE bool IsInterlacedDisplayEnabled() const
  {
    return (!m_force_progressive_scan) && m_GPUSTAT.vertical_interlace;
  }

  /// Returns true if interlaced rendering is enabled and force progressive scan is disabled.
  ALWAYS_INLINE bool IsInterlacedRenderingEnabled() const
  {
    return (!m_force_progressive_scan) && m_GPUSTAT.SkipDrawingToActiveField();
  }

  /// Returns the number of pending GPU ticks.
  TickCount GetPendingCommandTicks() const;

  /// Returns true if enough ticks have passed for the raster to be on the next line.
  bool IsCRTCScanlinePending() const;

  /// Whether this part of VRAM, or some of it, is what the display shows.
  bool IsOnDisplay(uint32_t x, uint32_t y, uint32_t width, uint32_t height) const;

  /// Returns true if a raster scanline or command execution is pending.
  bool IsCommandCompletionPending() const;

  /// Synchronizes the CRTC, updating the hblank timer.
  void SynchronizeCRTC();

  /// After something has changed that the event of the video clock is planned for. Only right after SynchronizeCRTC().
  void RescheduleCRTC() { UpdateCRTCTickEvent(); }

  /// Recompile shaders/recreate framebuffers when needed.
  virtual void UpdateSettings();

  float ComputeVerticalFrequency() const;
  float GetDisplayAspectRatio() const;
  HostDisplay::DisplayParameters GetDisplayParameters() const;

  // gpu_hw_opengl.cpp
  static std::unique_ptr<GPU> CreateHardwareOpenGLRenderer();

  // gpu_hw_vulkan.cpp
  static std::unique_ptr<GPU> CreateHardwareVulkanRenderer();

  // gpu_sw.cpp
  static std::unique_ptr<GPU> CreateSoftwareRenderer();

  // Converts window coordinates into horizontal ticks and scanlines. Returns false if out of range. Used for lightguns.
  bool ConvertScreenCoordinatesToBeamTicksAndLines(int32_t window_x, int32_t window_y, float x_scale, float y_scale,
                                                   uint32_t* out_tick, uint32_t* out_line) const;

  // Returns the video clock frequency.
  TickCount GetCRTCFrequency() const;

  /// Returns a signature for all 64x256-word shadow pages touched by a VRAM
  /// rectangle. Right/bottom may extend past VRAM to describe wrapped regions.
  virtual uint64_t GetVRAMRegionRevision(uint32_t left, uint32_t right, uint32_t top, uint32_t bottom) const;

  /// Makes the picture again from VRAM as it is now, between two frames.
  void RemakeDisplay()
  {
    RestoreGraphicsAPIState();
    UpdateDisplay();
    ResetGraphicsAPIState();
  }

  /// Shows the picture that UpdateDisplay() has made last.
  virtual void Present(const HostDisplay::FrameInfo& info);

  /// Hardware renderers draw on a thread of their own. Until the last PauseRenderer() has its ResumeRenderer(), they draw
  /// on the thread that runs the emulation instead, which has the graphics context then. Only that thread may call these.
  static void PauseRenderer();
  static void ResumeRenderer();

  /// Returns once the renderer has done everything it was given so far.
  static void SyncRenderer();

  /// Deletes a texture of the renderer, for a std::unique_ptr.
  struct TextureDeleter
  {
    void operator()(HostDisplayTexture* texture) const;
  };

  class RendererPause
  {
  public:
    RendererPause() { PauseRenderer(); }
    ~RendererPause() { ResumeRenderer(); }
    RendererPause(const RendererPause&) = delete;
    RendererPause& operator=(const RendererPause&) = delete;
  };

protected:
  static bool IsRendererPaused() { return s_renderer_pauses > 0; }

  /// Deletes a texture where the renderer draws.
  virtual void DeleteRendererTexture(HostDisplayTexture* texture) { delete texture; }

  virtual void StartRenderThread() {}
  virtual void StopRenderThread() {}
  virtual void SyncRenderThread() {}

  /// Bumps the per-page revisions after the CPU shadow has actually changed.
  /// Right/bottom may extend past VRAM to describe wrapped regions.
  /// One bit for each 64x256 page that the rectangle touches (16 a row). It may wrap around.
  static uint32_t GetVRAMPageMask(uint32_t left, uint32_t right, uint32_t top, uint32_t bottom);
  void BumpVRAMPageRevisions(uint32_t left, uint32_t right, uint32_t top, uint32_t bottom);

  // The video clock is the system clock times one of these over the divider.
  static constexpr TickCount CRTC_CLOCK_NTSC = 715909, CRTC_CLOCK_PAL = 709379, CRTC_CLOCK_DIVIDER = 451584;

  TickCount CRTCTicksToSystemTicks(TickCount crtc_ticks, TickCount fractional_ticks) const;
  TickCount SystemTicksToCRTCTicks(TickCount sysclk_ticks, TickCount* fractional_ticks) const;

  // The GPU internally appears to run at 2x the system clock.
  ALWAYS_INLINE static constexpr TickCount GPUTicksToSystemTicks(TickCount gpu_ticks)
  {
    return std::max<TickCount>((gpu_ticks + 1) >> 1, 1);
  }
  ALWAYS_INLINE static constexpr TickCount SystemTicksToGPUTicks(TickCount sysclk_ticks) { return sysclk_ticks << 1; }

  static constexpr std::tuple<uint8_t, uint8_t> UnpackTexcoord(uint16_t texcoord)
  {
    return std::make_tuple(static_cast<uint8_t>(texcoord), static_cast<uint8_t>(texcoord >> 8));
  }

  void SoftReset();

  // Sets dots per scanline
  void UpdateCRTCConfig();
  void UpdateCRTCDisplayParameters();

  // Update ticks for this execution slice
  void UpdateCRTCTickEvent();

  /// Timer 0 can wait for the part of a line outside of the display range.
  void UpdateDotTimerGate(TickCount ticks);
  void UpdateCommandTickEvent();

  // Updates dynamic bits in GPUSTAT (ready to send VRAM/ready to receive DMA)
  void UpdateDMARequest(bool trigger_dma = true);
  void UpdateGPUIdle();

  // Ticks for hblank/vblank.
  void CRTCTickEvent(TickCount ticks);
  void CommandTickEvent(TickCount ticks);

  /// Returns 0 if the currently-displayed field is on odd lines (1,3,5,...) or 1 if even (2,4,6,...).
  ALWAYS_INLINE uint32_t GetInterlacedDisplayField() const { return static_cast<uint32_t>(m_crtc_state.interlaced_field); }

  /// Returns 0 if the currently-displayed field is on an even line in VRAM, otherwise 1.
  ALWAYS_INLINE uint32_t GetActiveLineLSB() const { return static_cast<uint32_t>(m_crtc_state.active_line_lsb); }

  /// Sets/decodes GP0(E1h) (set draw mode).
  void SetDrawMode(uint16_t bits);

  /// Sets/decodes polygon/rectangle texture palette value.
  void SetTexturePalette(uint16_t bits);

  /// Sets/decodes texture window bits.
  void SetTextureWindow(uint32_t value);

  uint32_t ReadGPUREAD();
  void FinishVRAMWrite();

  /// Returns the number of vertices in the words of a poly-line.
  ALWAYS_INLINE uint32_t GetPolyLineVertexCount(uint32_t num_words) const
  {
    return (num_words + static_cast<uint32_t>(m_render_command.shading_enable)) >>
           static_cast<uint8_t>(m_render_command.shading_enable);
  }
  ALWAYS_INLINE uint32_t GetPolyLineVertexCount() const
  {
    return GetPolyLineVertexCount(static_cast<uint32_t>(m_blit_buffer.size()));
  }

  /// Returns true if the drawing area is valid (i.e. left <= right, top <= bottom).
  ALWAYS_INLINE bool IsDrawingAreaIsValid() const { return m_drawing_area.Valid(); }

  /// Clamps the specified coordinates to the drawing area.
  ALWAYS_INLINE void ClampCoordinatesToDrawingArea(int32_t* x, int32_t* y)
  {
    const int32_t x_value = *x;
    if (x_value < static_cast<int32_t>(m_drawing_area.left))
      *x = m_drawing_area.left;
    else if (x_value >= static_cast<int32_t>(m_drawing_area.right))
      *x = m_drawing_area.right - 1;

    const int32_t y_value = *y;
    if (y_value < static_cast<int32_t>(m_drawing_area.top))
      *y = m_drawing_area.top;
    else if (y_value >= static_cast<int32_t>(m_drawing_area.bottom))
      *y = m_drawing_area.bottom - 1;
  }

  ALWAYS_INLINE void AddCommandTicks(TickCount ticks) { m_pending_command_ticks += ticks; }

  void WriteGP1(uint32_t value);
  void EndCommand();
  void ExecuteCommands();

  // Rendering in the backend
  virtual void ReadVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height);
  virtual void FillVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t color);
  virtual void UpdateVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* data, bool set_mask, bool check_mask);
  virtual void CopyVRAM(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y, uint32_t width, uint32_t height);
  virtual void DispatchRenderCommand();

  ALWAYS_INLINE void SetAreaDrawn()
  {
    m_picture_changed = true;
    m_area_drawn = true;
  }

  /// Has to be called before the drawing area or the display change.
  void CheckDrawnArea();
  void CheckDrawn(uint32_t x, uint32_t y, uint32_t width, uint32_t height);
  virtual void FlushRender();
  virtual void ClearDisplay();
  virtual void UpdateDisplay();

  ALWAYS_INLINE void AddDrawTriangleTicks(int32_t x1, int32_t y1, int32_t x2, int32_t y2, int32_t x3, int32_t y3, bool shaded, bool textured,
                                          bool semitransparent)
  {
    // This will not produce the correct results for triangles which are partially outside the clip area.
    // However, usually it'll undershoot not overshoot. If we wanted to make this more accurate, we'd need to intersect
    // the edges with the clip rectangle.
    ClampCoordinatesToDrawingArea(&x1, &y1);
    ClampCoordinatesToDrawingArea(&x2, &y2);
    ClampCoordinatesToDrawingArea(&x3, &y3);

    TickCount pixels = std::abs((x1 * y2 + x2 * y3 + x3 * y1 - x1 * y3 - x2 * y1 - x3 * y2) / 2);
    if (textured)
      pixels += pixels;
    if (semitransparent || m_GPUSTAT.check_mask_before_draw)
      pixels += (pixels + 1) / 2;
    if (m_GPUSTAT.SkipDrawingToActiveField())
      pixels /= 2;

    AddCommandTicks(pixels);
  }
  ALWAYS_INLINE void AddDrawRectangleTicks(uint32_t width, uint32_t height, bool textured, bool semitransparent)
  {
    uint32_t ticks_per_row = width;
    if (textured)
      ticks_per_row += width;
    if (semitransparent || m_GPUSTAT.check_mask_before_draw)
      ticks_per_row += (width + 1u) / 2u;
    if (m_GPUSTAT.SkipDrawingToActiveField())
      height = std::max<uint32_t>(height / 2, 1u);

    AddCommandTicks(ticks_per_row * height);
  }
  ALWAYS_INLINE void AddDrawLineTicks(uint32_t width, uint32_t height, bool shaded)
  {
    if (m_GPUSTAT.SkipDrawingToActiveField())
      height = std::max<uint32_t>(height / 2, 1u);

    AddCommandTicks(std::max(width, height));
  }

  static inline uint32_t s_renderer_pauses = 0;

  HostDisplay* m_host_display = nullptr;

  // True for the renderer behind a GPU_Threaded. That one has the registers, the timing and the commands of the game, and
  // a renderer gets from it what it has to draw.
  bool m_is_renderer = false;

  /// Where PGXP puts a vertex.
  struct PreciseVertex
  {
    float x, y, w;
    uint32_t has_depth;
  };

  // The words of the command a renderer has to draw, without the first one, and for a polygon with PGXP the places of its
  // vertices, else null.
  const uint32_t* m_draw_words = nullptr;
  uint32_t m_draw_num_words = 0;
  const PreciseVertex* m_draw_precise_vertices = nullptr;

  std::unique_ptr<TimingEvent> m_crtc_tick_event;
  std::unique_ptr<TimingEvent> m_command_tick_event;

  // Pointer to VRAM, used for reads/writes. In the hardware backends, this is the shadow buffer.
  uint16_t* m_vram_ptr = nullptr;

  // Bumped on every VRAM write; the texture replacement cache keys off this so
  // stale pages are never served.

  // Per-page CPU-shadow content revisions (32 pages of 64x256 words). They are
  // bumped only after the corresponding shadow data is current.
  uint32_t m_vram_page_revisions[32] = {};

  union GPUSTAT
  {
    uint32_t bits;
    BitField<uint32_t, uint8_t, 0, 4> texture_page_x_base;
    BitField<uint32_t, uint8_t, 4, 1> texture_page_y_base;
    BitField<uint32_t, GPUTransparencyMode, 5, 2> semi_transparency_mode;
    BitField<uint32_t, GPUTextureMode, 7, 2> texture_color_mode;
    BitField<uint32_t, bool, 9, 1> dither_enable;
    BitField<uint32_t, bool, 10, 1> draw_to_displayed_field;
    BitField<uint32_t, bool, 11, 1> set_mask_while_drawing;
    BitField<uint32_t, bool, 12, 1> check_mask_before_draw;
    BitField<uint32_t, uint8_t, 13, 1> interlaced_field;
    BitField<uint32_t, bool, 14, 1> reverse_flag;
    BitField<uint32_t, bool, 15, 1> texture_disable;
    BitField<uint32_t, uint8_t, 16, 1> horizontal_resolution_2;
    BitField<uint32_t, uint8_t, 17, 2> horizontal_resolution_1;
    BitField<uint32_t, bool, 19, 1> vertical_resolution;
    BitField<uint32_t, bool, 20, 1> pal_mode;
    BitField<uint32_t, bool, 21, 1> display_area_color_depth_24;
    BitField<uint32_t, bool, 22, 1> vertical_interlace;
    BitField<uint32_t, bool, 23, 1> display_disable;
    BitField<uint32_t, bool, 24, 1> interrupt_request;
    BitField<uint32_t, bool, 25, 1> dma_data_request;
    BitField<uint32_t, bool, 26, 1> gpu_idle;
    BitField<uint32_t, bool, 27, 1> ready_to_send_vram;
    BitField<uint32_t, bool, 28, 1> ready_to_recieve_dma;
    BitField<uint32_t, DMADirection, 29, 2> dma_direction;
    BitField<uint32_t, bool, 31, 1> display_line_lsb;

    ALWAYS_INLINE bool IsMaskingEnabled() const
    {
      static constexpr uint32_t MASK = ((1 << 11) | (1 << 12));
      return ((bits & MASK) != 0);
    }
    ALWAYS_INLINE bool SkipDrawingToActiveField() const
    {
      static constexpr uint32_t MASK = (1 << 19) | (1 << 22) | (1 << 10);
      static constexpr uint32_t ACTIVE = (1 << 19) | (1 << 22);
      return ((bits & MASK) == ACTIVE);
    }
    ALWAYS_INLINE bool InInterleaved480iMode() const
    {
      static constexpr uint32_t ACTIVE = (1 << 19) | (1 << 22);
      return ((bits & ACTIVE) == ACTIVE);
    }

    // During transfer/render operations, if ((dst_pixel & mask_and) == 0) { pixel = src_pixel | mask_or }
    ALWAYS_INLINE uint16_t GetMaskAND() const
    {
      // return check_mask_before_draw ? 0x8000 : 0x0000;
      return static_cast<uint16_t>((bits << 3) & 0x8000);
    }
    ALWAYS_INLINE uint16_t GetMaskOR() const
    {
      // return set_mask_while_drawing ? 0x8000 : 0x0000;
      return static_cast<uint16_t>((bits << 4) & 0x8000);
    }
  } m_GPUSTAT = {};

  struct DrawMode
  {
    static constexpr uint16_t PALETTE_MASK = UINT16_C(0b0111111111111111);
    static constexpr uint32_t TEXTURE_WINDOW_MASK = UINT32_C(0b11111111111111111111);

    // original values
    GPUDrawModeReg mode_reg;
    uint16_t palette_reg; // from vertex
    uint32_t texture_window_value;

    // decoded values
    uint32_t texture_page_x;
    uint32_t texture_page_y;
    uint32_t texture_palette_x;
    uint32_t texture_palette_y;
    GPUTextureWindow texture_window;
    bool texture_x_flip;
    bool texture_y_flip;
    bool texture_page_changed;
    bool texture_window_changed;

    ALWAYS_INLINE void SetPage(GPUDrawModeReg reg)
    {
      mode_reg.bits = reg.bits;
      texture_page_x = reg.GetTexturePageBaseX();
      texture_page_y = reg.GetTexturePageBaseY();
    }
    ALWAYS_INLINE void SetPalette(uint16_t value)
    {
      palette_reg = value;
      texture_palette_x = static_cast<uint32_t>(value & 0x3F) * 16;
      texture_palette_y = static_cast<uint32_t>(value >> 6);
    }
    ALWAYS_INLINE void SetWindow(uint32_t value)
    {
      const uint8_t mask_x = static_cast<uint8_t>(value & UINT32_C(0x1F));
      const uint8_t mask_y = static_cast<uint8_t>((value >> 5) & UINT32_C(0x1F));
      const uint8_t offset_x = static_cast<uint8_t>((value >> 10) & UINT32_C(0x1F));
      const uint8_t offset_y = static_cast<uint8_t>((value >> 15) & UINT32_C(0x1F));

      texture_window_value = value;
      texture_window.and_x = ~(mask_x * 8);
      texture_window.and_y = ~(mask_y * 8);
      texture_window.or_x = (offset_x & mask_x) * 8u;
      texture_window.or_y = (offset_y & mask_y) * 8u;
    }

    /// Returns a rectangle comprising the texture palette area.
    ALWAYS_INLINE_RELEASE Common::Rectangle<uint32_t> GetTexturePaletteRectangle() const
    {
      static constexpr std::array<uint32_t, 4> palette_widths = {{16, 256, 0, 0}};
      return Common::Rectangle<uint32_t>::FromExtents(texture_palette_x, texture_palette_y,
                                                 palette_widths[static_cast<uint8_t>(mode_reg.texture_mode.GetValue())], 1);
    }

    ALWAYS_INLINE bool IsTexturePageChanged() const { return texture_page_changed; }
    ALWAYS_INLINE void SetTexturePageChanged() { texture_page_changed = true; }
    ALWAYS_INLINE void ClearTexturePageChangedFlag() { texture_page_changed = false; }

    ALWAYS_INLINE bool IsTextureWindowChanged() const { return texture_window_changed; }
    ALWAYS_INLINE void ClearTextureWindowChangedFlag() { texture_window_changed = false; }
  } m_draw_mode = {};

  Common::Rectangle<uint32_t> m_drawing_area{0, 0, VRAM_WIDTH, VRAM_HEIGHT};

  struct DrawingOffset
  {
    int32_t x;
    int32_t y;
  } m_drawing_offset = {};

  bool m_console_is_pal = false;
  bool m_set_texture_disable_mask = false;
  bool m_drawing_area_changed = false;
  bool m_force_progressive_scan = false;
  bool m_force_ntsc_timings = false;

  struct CRTCState
  {
    struct Regs
    {
      static constexpr uint32_t DISPLAY_ADDRESS_START_MASK = 0b111'11111111'11111110;
      static constexpr uint32_t HORIZONTAL_DISPLAY_RANGE_MASK = 0b11111111'11111111'11111111;
      static constexpr uint32_t VERTICAL_DISPLAY_RANGE_MASK = 0b1111'11111111'11111111;

      union
      {
        uint32_t display_address_start;
        BitField<uint32_t, uint16_t, 0, 10> X;
        BitField<uint32_t, uint16_t, 10, 9> Y;
      };
      union
      {
        uint32_t horizontal_display_range;
        BitField<uint32_t, uint16_t, 0, 12> X1;
        BitField<uint32_t, uint16_t, 12, 12> X2;
      };

      union
      {
        uint32_t vertical_display_range;
        BitField<uint32_t, uint16_t, 0, 10> Y1;
        BitField<uint32_t, uint16_t, 10, 10> Y2;
      };
    } regs;

    uint16_t dot_clock_divider;

    // Size of the simulated screen in pixels. Depending on crop mode, this may include overscan area.
    uint16_t display_width;
    uint16_t display_height;

    // Top-left corner in screen coordinates where the outputted portion of VRAM is first visible.
    uint16_t display_origin_left;
    uint16_t display_origin_top;

    // Rectangle in VRAM coordinates describing the area of VRAM that is visible on screen.
    uint16_t display_vram_left;
    uint16_t display_vram_top;
    uint16_t display_vram_width;
    uint16_t display_vram_height;

    // Visible range of the screen, in GPU ticks/lines. Clamped to lie within the active video region.
    uint16_t horizontal_visible_start;
    uint16_t horizontal_visible_end;
    uint16_t vertical_visible_start;
    uint16_t vertical_visible_end;

    uint16_t horizontal_display_start;
    uint16_t horizontal_display_end;
    uint16_t vertical_display_start;
    uint16_t vertical_display_end;

    uint16_t horizontal_total;
    uint16_t horizontal_sync_start; // <- not currently saved to state, so we don't have to bump the version
    uint16_t vertical_total;

    TickCount fractional_ticks;
    TickCount current_tick_in_scanline;
    uint32_t current_scanline;

    TickCount fractional_dot_ticks; // only used when timer0 is enabled

    bool in_hblank;
    bool in_vblank;

    uint8_t interlaced_field; // 0 = odd, 1 = even
    uint8_t interlaced_display_field;
    uint8_t active_line_lsb;
  } m_crtc_state = {};

  BlitterState m_blitter_state = BlitterState::Idle;
  uint32_t m_command_total_words = 0;
  TickCount m_pending_command_ticks = 0;

  /// GPUREAD value for non-VRAM-reads.
  uint32_t m_GPUREAD_latch = 0;

  /// True if currently executing/syncing.
  bool m_syncing = false;
  bool m_fifo_pushed = false;

  struct VRAMTransfer
  {
    uint16_t x;
    uint16_t y;
    uint16_t width;
    uint16_t height;
    uint16_t col;
    uint16_t row;
  } m_vram_transfer = {};

  HeapFIFOQueue<uint64_t, MAX_FIFO_SIZE> m_fifo;
  std::vector<uint32_t> m_blit_buffer;
  uint32_t m_blit_remaining_words;

  bool m_small_states = false;
  bool m_picture_changed = true;

  // For TakeNewPicture()
  static constexpr uint32_t MAX_FRAMES_BETWEEN_MOVES = 60;
  bool m_display_moved = false;
  bool m_area_drawn = false; // to the drawing area, not known yet whether that is on the display
  bool m_display_drawn = false;
  uint32_t m_frames_since_move = MAX_FRAMES_BETWEEN_MOVES;
  GPURenderCommand m_render_command{};

  ALWAYS_INLINE uint32_t FifoPop() { return static_cast<uint32_t>(m_fifo.Pop()); }
  void FifoPopToBlitBuffer(uint32_t count);
  ALWAYS_INLINE uint32_t FifoPeek() { return static_cast<uint32_t>(m_fifo.Peek()); }
  ALWAYS_INLINE uint32_t FifoPeek(uint32_t i) { return static_cast<uint32_t>(m_fifo.Peek(i)); }

  TickCount m_max_run_ahead = 128;
  uint32_t m_fifo_size = 128;

private:
  using GP0CommandHandler = bool (GPU::*)();
  using GP0CommandHandlerTable = std::array<GP0CommandHandler, 256>;
  static GP0CommandHandlerTable GenerateGP0CommandHandlerTable();

  // Rendering commands, returns false if not enough data is provided
  bool HandleUnknownGP0Command();
  bool HandleNOPCommand();
  bool HandleClearCacheCommand();
  bool HandleInterruptRequestCommand();
  bool HandleSetDrawModeCommand();
  bool HandleSetTextureWindowCommand();
  bool HandleSetDrawingAreaTopLeftCommand();
  bool HandleSetDrawingAreaBottomRightCommand();
  bool HandleSetDrawingOffsetCommand();
  bool HandleSetMaskBitCommand();
  bool HandleRenderPolygonCommand();
  bool HandleRenderRectangleCommand();
  bool HandleRenderLineCommand();
  bool HandleRenderPolyLineCommand();
  bool HandleFillRectangleCommand();
  bool HandleCopyRectangleCPUToVRAMCommand();
  bool HandleCopyRectangleVRAMToCPUCommand();
  bool HandleCopyRectangleVRAMToVRAMCommand();

  static const GP0CommandHandlerTable s_GP0_command_handler_table;
};

extern std::unique_ptr<GPU> g_gpu;
