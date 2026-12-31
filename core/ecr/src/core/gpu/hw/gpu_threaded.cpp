#include "core/gpu/hw/gpu_threaded.h"
#include "common/io/state_wrapper.h"
#include "common/util/log.h"
#include "core/cpu/pgxp.h"
#include "core/system/settings.h"
#include "core/system/timing_event.h"

#include <EGL/egl.h>
#include <algorithm>
#include <arm_neon.h>
#include <cstring>
#include <type_traits>
Log_SetChannel(GPU_Threaded);

namespace {
/// The context of the frontend, which goes to the thread that draws.
struct GLContext
{
  EGLDisplay display;
  EGLSurface draw_surface;
  EGLSurface read_surface;
  EGLContext context;

  static GLContext Current()
  {
    return {eglGetCurrentDisplay(), eglGetCurrentSurface(EGL_DRAW), eglGetCurrentSurface(EGL_READ),
            eglGetCurrentContext()};
  }

  bool IsValid() const { return context != EGL_NO_CONTEXT; }
  bool Take() const { return eglMakeCurrent(display, draw_surface, read_surface, context) == EGL_TRUE; }
  void Leave() const { eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT); }
};
} // namespace

// It goes with every command: writing it is cheaper than finding out what has changed.
struct GPU_Threaded::RendererState
{
  enum : uint8_t
  {
    Flush = (1 << 0), // what was drawn before has to be drawn with the state before
    TexturePageChanged = (1 << 1),
    TextureWindowChanged = (1 << 2),
    DrawingAreaChanged = (1 << 3)
  };

  uint32_t gpustat;
  uint32_t texture_window;
  uint16_t draw_mode;
  uint16_t palette;
  uint16_t area_left, area_top, area_right, area_bottom;
  int16_t offset_x, offset_y;
  uint8_t active_line_lsb;
  uint8_t flags;
};

struct GPU_Threaded::StateCommand : GPUBackendCommand
{
  RendererState state;
};

struct GPU_Threaded::FillCommand : StateCommand
{
  uint32_t x, y, width, height, color;
};

struct GPU_Threaded::UpdateCommand : StateCommand
{
  uint32_t x, y, width, height;
  bool set_mask;
  bool check_mask;

  uint16_t* GetPixels() { return reinterpret_cast<uint16_t*>(this + 1); }
  const uint16_t* GetPixels() const { return reinterpret_cast<const uint16_t*>(this + 1); }
};

struct GPU_Threaded::CopyCommand : StateCommand
{
  uint32_t src_x, src_y, dst_x, dst_y, width, height;
};

struct GPU_Threaded::DrawCommand : StateCommand
{
  uint32_t rc;
  uint16_t num_words;
  bool has_precise_vertices;

  // The words come first, then the precise vertices.
  uint32_t* GetWords() { return reinterpret_cast<uint32_t*>(this + 1); }
  const uint32_t* GetWords() const { return reinterpret_cast<const uint32_t*>(this + 1); }
  PreciseVertex* GetPreciseVertices() { return reinterpret_cast<PreciseVertex*>(GetWords() + num_words); }
  const PreciseVertex* GetPreciseVertices() const
  {
    return reinterpret_cast<const PreciseVertex*>(GetWords() + num_words);
  }
};

struct GPU_Threaded::UpdateDisplayCommand : StateCommand
{
  CRTCState crtc_state;
};

struct GPU_Threaded::PresentCommand : StateCommand
{
  HostDisplay::FrameInfo info;
};

struct GPU_Threaded::CallCommand : StateCommand
{
  void (*function)(void* argument);
  void* argument;
};

// 4 vertices with colour, position and texture coordinates, but the first colour is in the command.
static constexpr uint32_t MAX_POLYGON_WORDS = 11;

// A draw command is done quickly, so the thread is woken for a few hundred of them at once.
GPU_Threaded::GPU_Threaded(std::unique_ptr<GPU> renderer)
  : GPUCommandThread(32 * 1024, 15), m_renderer(std::move(renderer))
{
  m_renderer->m_is_renderer = true;
  m_vram_ptr = m_vram.data();
  m_vram.fill(0);
}

GPU_Threaded::~GPU_Threaded()
{
  StopRenderThread();
}

bool GPU_Threaded::Initialize(HostDisplay* host_display)
{
  if (!m_renderer->Initialize(host_display) || !GPU::Initialize(host_display))
    return false;

  StartRenderThread();
  return true;
}

void GPU_Threaded::StartRenderThread()
{
  if (IsUsingThread() || IsRendererPaused() || !g_settings.gpu_use_render_thread)
    return;

  if (m_host_display->GetRenderAPI() == HostDisplay::RenderAPI::Vulkan)
  {
    StartThread(true);
    return;
  }

  const GLContext context = GLContext::Current();
  if (!context.IsValid())
    return;

  context.Leave();
  StartThread(true);

  bool taken = false;
  CallRenderer([&]() { taken = context.Take(); });
  if (taken)
    return;

  Log_ErrorPrintf("The OpenGL context doesn't go to another thread (0x%x)", eglGetError());
  StopThread();
  context.Take();
}

void GPU_Threaded::StopRenderThread()
{
  if (!IsUsingThread())
    return;

  if (m_host_display->GetRenderAPI() == HostDisplay::RenderAPI::Vulkan)
  {
    StopThread();
    return;
  }

  GLContext context;
  CallRenderer([&]() {
    context = GLContext::Current();
    context.Leave();
  });
  StopThread();
  if (!context.Take())
    Log_ErrorPrintf("The OpenGL context doesn't come back (0x%x)", eglGetError());
}

void GPU_Threaded::SyncRenderThread()
{
  Sync(false);
}

template<typename T>
T* GPU_Threaded::NewCommand(GPUBackendCommandType type, uint32_t extra_size)
{
  T* const cmd = static_cast<T*>(AllocateCommand(type, sizeof(T) + extra_size));
  RendererState& state = cmd->state;
  state.gpustat = m_GPUSTAT.bits;
  state.texture_window = m_draw_mode.texture_window_value;
  state.draw_mode = m_draw_mode.mode_reg.bits;
  state.palette = m_draw_mode.palette_reg;
  state.area_left = static_cast<uint16_t>(m_drawing_area.left);
  state.area_top = static_cast<uint16_t>(m_drawing_area.top);
  state.area_right = static_cast<uint16_t>(m_drawing_area.right);
  state.area_bottom = static_cast<uint16_t>(m_drawing_area.bottom);
  state.offset_x = static_cast<int16_t>(m_drawing_offset.x);
  state.offset_y = static_cast<int16_t>(m_drawing_offset.y);
  state.active_line_lsb = m_crtc_state.active_line_lsb;
  state.flags = static_cast<uint8_t>((m_flush_pending ? RendererState::Flush : 0) |
                                     (m_draw_mode.texture_page_changed ? RendererState::TexturePageChanged : 0) |
                                     (m_draw_mode.texture_window_changed ? RendererState::TextureWindowChanged : 0) |
                                     (m_drawing_area_changed ? RendererState::DrawingAreaChanged : 0));
  m_flush_pending = false;
  m_draw_mode.texture_page_changed = false;
  m_draw_mode.texture_window_changed = false;
  m_drawing_area_changed = false;
  return cmd;
}

template<typename F>
void GPU_Threaded::CallRenderer(F&& function)
{
  CallCommand* const cmd = NewCommand<CallCommand>(GPUBackendCommandType::Call);
  cmd->function = [](void* argument) { (*static_cast<std::remove_reference_t<F>*>(argument))(); };
  cmd->argument = &function;
  PushCommand(cmd);
  Sync(false);
}

void GPU_Threaded::ApplyState(const RendererState& state)
{
  GPU& renderer = *m_renderer;

  // The renderer looks itself at what else is new. Many games set something and take it back with nothing drawn between.
  static constexpr uint32_t MASK_BITS = (1u << 11) | (1u << 12);
  if ((state.flags & RendererState::Flush) || ((renderer.m_GPUSTAT.bits ^ state.gpustat) & MASK_BITS) != 0)
    renderer.FlushRender();

  renderer.m_GPUSTAT.bits = state.gpustat;
  renderer.m_crtc_state.active_line_lsb = state.active_line_lsb;
  renderer.m_drawing_area.Set(state.area_left, state.area_top, state.area_right, state.area_bottom);
  renderer.m_drawing_offset.x = state.offset_x;
  renderer.m_drawing_offset.y = state.offset_y;

  DrawMode& mode = renderer.m_draw_mode;
  if (mode.mode_reg.bits != state.draw_mode)
    mode.SetPage(GPUDrawModeReg{state.draw_mode});
  if (mode.palette_reg != state.palette)
    mode.SetPalette(state.palette);
  if (mode.texture_window_value != state.texture_window)
    mode.SetWindow(state.texture_window);

  // The renderer clears these itself, and sets them too.
  mode.texture_page_changed |= ((state.flags & RendererState::TexturePageChanged) != 0);
  mode.texture_window_changed |= ((state.flags & RendererState::TextureWindowChanged) != 0);
  renderer.m_drawing_area_changed |= ((state.flags & RendererState::DrawingAreaChanged) != 0);
}

void GPU_Threaded::HandleCommand(const GPUBackendCommand* base_cmd)
{
  GPU& renderer = *m_renderer;
  ApplyState(static_cast<const StateCommand*>(base_cmd)->state);

  switch (base_cmd->type)
  {
    case GPUBackendCommandType::Draw:
    {
      const DrawCommand* cmd = static_cast<const DrawCommand*>(base_cmd);
      renderer.m_render_command.bits = cmd->rc;
      renderer.m_draw_words = cmd->GetWords();
      renderer.m_draw_num_words = cmd->num_words;
      renderer.m_draw_precise_vertices = cmd->has_precise_vertices ? cmd->GetPreciseVertices() : nullptr;
      renderer.DispatchRenderCommand();
    }
    break;

    case GPUBackendCommandType::FillVRAM:
    {
      const FillCommand* cmd = static_cast<const FillCommand*>(base_cmd);
      renderer.FillVRAM(cmd->x, cmd->y, cmd->width, cmd->height, cmd->color);
    }
    break;

    case GPUBackendCommandType::UpdateVRAM:
    {
      const UpdateCommand* cmd = static_cast<const UpdateCommand*>(base_cmd);
      renderer.UpdateVRAM(cmd->x, cmd->y, cmd->width, cmd->height, cmd->GetPixels(), cmd->set_mask, cmd->check_mask);
    }
    break;

    case GPUBackendCommandType::CopyVRAM:
    {
      const CopyCommand* cmd = static_cast<const CopyCommand*>(base_cmd);
      renderer.CopyVRAM(cmd->src_x, cmd->src_y, cmd->dst_x, cmd->dst_y, cmd->width, cmd->height);
    }
    break;

    case GPUBackendCommandType::ClearDisplay:
      renderer.ClearDisplay();
      break;

    case GPUBackendCommandType::UpdateDisplay:
      renderer.m_crtc_state = static_cast<const UpdateDisplayCommand*>(base_cmd)->crtc_state;
      renderer.UpdateDisplay();
      break;

    case GPUBackendCommandType::Present:
    {
      renderer.ResetGraphicsAPIState();
      const HostDisplay::FrameInfo& info = static_cast<const PresentCommand*>(base_cmd)->info;
      m_host_display->Render(info);
      renderer.RestoreGraphicsAPIState();
      if (info.show)
        m_frames_shown.fetch_add(1, std::memory_order_relaxed);
      m_frames_done.fetch_add(1, std::memory_order_release);
      m_frame_done_event.Signal();
    }
    break;

    case GPUBackendCommandType::Call:
    {
      const CallCommand* cmd = static_cast<const CallCommand*>(base_cmd);
      cmd->function(cmd->argument);
    }
    break;

    default:
      break;
  }
}

void GPU_Threaded::FlushRender()
{
  m_flush_pending = true;
}

void GPU_Threaded::DispatchRenderCommand()
{
  const GPURenderCommand rc{m_render_command.bits};

  if (rc.primitive == GPUPrimitive::Polygon)
  {
    const bool shaded = rc.shading_enable;
    const bool textured = rc.texture_enable;
    const bool precise = g_settings.gpu_pgxp_enable;
    const uint32_t num_vertices = rc.quad_polygon ? 4 : 3;
    const uint32_t num_words = (1u + static_cast<uint32_t>(shaded) + static_cast<uint32_t>(textured)) * num_vertices - static_cast<uint32_t>(shaded);

    DrawCommand* const cmd = NewCommand<DrawCommand>(
      GPUBackendCommandType::Draw,
      num_words * sizeof(uint32_t) + (precise ? num_vertices * static_cast<uint32_t>(sizeof(PreciseVertex)) : 0u));
    cmd->rc = rc.bits;
    cmd->num_words = static_cast<uint16_t>(num_words);
    cmd->has_precise_vertices = precise;

    // Each has the address it was read from in its upper half.
    std::array<uint64_t, MAX_POLYGON_WORDS> copy;
    const uint64_t* in = m_fifo.GetReadPointer();
    if (m_fifo.GetContiguousSize() < num_words)
    {
      for (uint32_t i = 0; i < num_words; i++)
        copy[i] = m_fifo.Peek(i);
      in = copy.data();
    }

    uint32_t* const words = cmd->GetWords();
    for (uint32_t i = 0; i < num_words; i++)
      words[i] = static_cast<uint32_t>(in[i]);

    // With shading the colour comes before the position, but the first one is in the command.
    const uint32_t words_per_vertex = 1u + static_cast<uint32_t>(shaded) + static_cast<uint32_t>(textured);
    if (precise)
    {
      PreciseVertex* const precise_vertices = cmd->GetPreciseVertices();
      for (uint32_t i = 0; i < num_vertices; i++)
      {
        PreciseVertex& vertex = precise_vertices[i];
        const uint64_t maddr_and_pos = in[i * words_per_vertex];
        const GPUVertexPosition vp{static_cast<uint32_t>(maddr_and_pos)};
        vertex.has_depth = PGXP::GetPreciseVertex(
          static_cast<uint32_t>(maddr_and_pos >> 32), vp.bits, m_drawing_offset.x + vp.x, m_drawing_offset.y + vp.y,
          m_drawing_offset.x, m_drawing_offset.y, &vertex.x, &vertex.y, &vertex.w);
      }
    }
    m_fifo.Remove(num_words);

    AddPolygonTicks(rc, words, words_per_vertex);
    PushCommand(cmd);
    return;
  }

  const bool polyline = (rc.primitive == GPUPrimitive::Line && rc.polyline);
  uint32_t num_words;
  if (polyline)
    num_words = static_cast<uint32_t>(m_blit_buffer.size());
  else if (rc.primitive == GPUPrimitive::Line)
    num_words = rc.shading_enable ? 3 : 2;
  else
    num_words = 1u + static_cast<uint32_t>(rc.texture_enable) + static_cast<uint32_t>(rc.rectangle_size == GPUDrawRectangleSize::Variable);

  DrawCommand* const cmd = NewCommand<DrawCommand>(GPUBackendCommandType::Draw, num_words * sizeof(uint32_t));
  cmd->rc = rc.bits;
  cmd->num_words = static_cast<uint16_t>(num_words);
  cmd->has_precise_vertices = false;
  if (polyline)
  {
    std::memcpy(cmd->GetWords(), m_blit_buffer.data(), num_words * sizeof(uint32_t));
  }
  else
  {
    for (uint32_t i = 0; i < num_words; i++)
      cmd->GetWords()[i] = FifoPop();
  }

  AddDrawTicks(rc, cmd->GetWords(), num_words);
  PushCommand(cmd);
}

// AddDrawTriangleTicks() for the one or two triangles of a polygon at once.
ALWAYS_INLINE_RELEASE void GPU_Threaded::AddPolygonTicks(GPURenderCommand rc, const uint32_t* words, uint32_t words_per_vertex)
{
  if (!IsDrawingAreaIsValid())
    return;

  // The triangles are 0, 1, 2 and 2, 1, 3: one corner of both in each, as x, y, x, y.
  const uint32x2_t offset = vdup_n_u32((static_cast<uint32_t>(m_drawing_offset.x) & 0xFFFFu) |
                                       (static_cast<uint32_t>(m_drawing_offset.y) << 16));
  const auto get_corner = [&](uint32_t first, uint32_t second) {
    uint32x2_t position = vld1_dup_u32(&words[first * words_per_vertex]);
    position = vld1_lane_u32(&words[second * words_per_vertex], position, 1);
    const int16x4_t signed_position = vshr_n_s16(vshl_n_s16(vreinterpret_s16_u32(position), 5), 5);
    return vadd_s16(signed_position, vreinterpret_s16_u32(offset));
  };
  const int16x4_t corner_a = get_corner(0, 2);
  const int16x4_t corner_b = get_corner(1, 1);
  const int16x4_t corner_c = get_corner(2, rc.quad_polygon ? 3 : 2);

  const int16x4_t size = vsub_s16(vmax_s16(vmax_s16(corner_a, corner_b), corner_c),
                                  vmin_s16(vmin_s16(corner_a, corner_b), corner_c));
  const int16x4_t max_size = vreinterpret_s16_u32(vdup_n_u32((MAX_PRIMITIVE_WIDTH - 1) | ((MAX_PRIMITIVE_HEIGHT - 1) << 16)));
  const uint32x2_t too_large = vtst_u32(vreinterpret_u32_u16(vcgt_s16(size, max_size)), vdup_n_u32(UINT32_MAX));

  const int16x4_t area_min = vreinterpret_s16_u32(vdup_n_u32(m_drawing_area.left | (m_drawing_area.top << 16)));
  const int16x4_t area_max =
    vsub_s16(vreinterpret_s16_u32(vdup_n_u32(m_drawing_area.right | (m_drawing_area.bottom << 16))), vdup_n_s16(1));
  const auto clamp = [&](int16x4_t corner) {
    // In this order, as an area of one pixel has the lower limit above the upper one.
    return vbsl_s16(vclt_s16(corner, area_min), area_min, vmin_s16(corner, area_max));
  };
  const int16x4_t a = clamp(corner_a);
  const int16x4_t ab = vsub_s16(clamp(corner_b), a);
  const int16x4_t ac = vsub_s16(clamp(corner_c), a);
  const int32x4_t products = vmull_s16(ab, vrev32_s16(ac));
  const uint32x2_t doubled_area =
    vreinterpret_u32_s32(vabd_s32(vuzp1_s32(vget_low_s32(products), vget_high_s32(products)),
                                  vuzp2_s32(vget_low_s32(products), vget_high_s32(products))));

  uint32x2_t pixels = vbic_u32(vshr_n_u32(doubled_area, 1), too_large);
  if (rc.texture_enable)
    pixels = vadd_u32(pixels, pixels);
  if (rc.transparency_enable || m_GPUSTAT.check_mask_before_draw)
    pixels = vadd_u32(pixels, vrshr_n_u32(pixels, 1));
  if (m_GPUSTAT.SkipDrawingToActiveField())
    pixels = vshr_n_u32(pixels, 1);

  AddCommandTicks(static_cast<TickCount>(rc.quad_polygon ? vaddv_u32(pixels) : vget_lane_u32(pixels, 0)));
}

void GPU_Threaded::AddDrawTicks(GPURenderCommand rc, const uint32_t* words, uint32_t num_words)
{
  if (!IsDrawingAreaIsValid())
    return;

  const auto clip_x = [this](int32_t x) {
    return static_cast<uint32_t>(std::clamp<int32_t>(x, m_drawing_area.left, m_drawing_area.right));
  };
  const auto clip_y = [this](int32_t y) {
    return static_cast<uint32_t>(std::clamp<int32_t>(y, m_drawing_area.top, m_drawing_area.bottom));
  };

  switch (rc.primitive)
  {
    case GPUPrimitive::Rectangle:
    {
      const GPUVertexPosition vp{words[0]};
      const int32_t x = TruncateGPUVertexPosition(m_drawing_offset.x + vp.x);
      const int32_t y = TruncateGPUVertexPosition(m_drawing_offset.y + vp.y);
      int32_t width, height;
      switch (rc.rectangle_size)
      {
        case GPUDrawRectangleSize::R1x1:
          width = height = 1;
          break;
        case GPUDrawRectangleSize::R8x8:
          width = height = 8;
          break;
        case GPUDrawRectangleSize::R16x16:
          width = height = 16;
          break;
        default:
          width = static_cast<int32_t>(words[num_words - 1] & VRAM_WIDTH_MASK);
          height = static_cast<int32_t>((words[num_words - 1] >> 16) & VRAM_HEIGHT_MASK);
          if (width >= MAX_PRIMITIVE_WIDTH || height >= MAX_PRIMITIVE_HEIGHT)
            return;
          break;
      }

      AddDrawRectangleTicks(clip_x(x + width) + 1u - clip_x(x), clip_y(y + height) + 1u - clip_y(y), rc.texture_enable,
                            rc.transparency_enable);
    }
    break;

    case GPUPrimitive::Line:
    {
      // With shading, the color of a vertex comes before its position. The first one has its color in the command.
      const uint32_t words_per_vertex = rc.shading_enable ? 2 : 1;
      GPUVertexPosition vp{words[0]};
      int32_t start_x = m_drawing_offset.x + vp.x;
      int32_t start_y = m_drawing_offset.y + vp.y;
      for (uint32_t i = words_per_vertex; i < num_words; i += words_per_vertex)
      {
        vp.bits = words[i];
        const int32_t end_x = m_drawing_offset.x + vp.x;
        const int32_t end_y = m_drawing_offset.y + vp.y;
        const auto [min_x, max_x] = std::minmax({start_x, end_x});
        const auto [min_y, max_y] = std::minmax({start_y, end_y});
        if ((max_x - min_x) < MAX_PRIMITIVE_WIDTH && (max_y - min_y) < MAX_PRIMITIVE_HEIGHT)
        {
          AddDrawLineTicks(clip_x(max_x) + 1u - clip_x(min_x), clip_y(max_y) + 1u - clip_y(min_y), rc.shading_enable);
        }
        start_x = end_x;
        start_y = end_y;
      }
    }
    break;

    default:
      break;
  }
}

void GPU_Threaded::FillVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t color)
{
  FillCommand* const cmd = NewCommand<FillCommand>(GPUBackendCommandType::FillVRAM);
  cmd->x = x;
  cmd->y = y;
  cmd->width = width;
  cmd->height = height;
  cmd->color = color;
  PushCommand(cmd);
}

void GPU_Threaded::UpdateVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height, const void* data, bool set_mask,
                              bool check_mask)
{
  const uint32_t size = width * height * static_cast<uint32_t>(sizeof(uint16_t));
  UpdateCommand* const cmd = NewCommand<UpdateCommand>(GPUBackendCommandType::UpdateVRAM, size);
  cmd->x = x;
  cmd->y = y;
  cmd->width = width;
  cmd->height = height;
  cmd->set_mask = set_mask;
  cmd->check_mask = check_mask;
  std::memcpy(cmd->GetPixels(), data, size);
  PushCommand(cmd);
}

void GPU_Threaded::CopyVRAM(uint32_t src_x, uint32_t src_y, uint32_t dst_x, uint32_t dst_y, uint32_t width,
                            uint32_t height)
{
  CopyCommand* const cmd = NewCommand<CopyCommand>(GPUBackendCommandType::CopyVRAM);
  cmd->src_x = src_x;
  cmd->src_y = src_y;
  cmd->dst_x = dst_x;
  cmd->dst_y = dst_y;
  cmd->width = width;
  cmd->height = height;
  PushCommand(cmd);
}

void GPU_Threaded::ReadVRAM(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
  CallRenderer([&]() { m_renderer->ReadVRAM(x, y, width, height); });

  // It may wrap around.
  const uint32_t first_width = std::min(width, VRAM_WIDTH - x);
  for (uint32_t row = 0; row < height; row++)
  {
    const uint32_t offset = ((y + row) % VRAM_HEIGHT) * VRAM_WIDTH;
    const uint16_t* const from = &m_renderer->m_vram_ptr[offset];
    uint16_t* const to = &m_vram[offset];
    std::memcpy(&to[x], &from[x], first_width * sizeof(uint16_t));
    std::memcpy(to, from, (width - first_width) * sizeof(uint16_t));
  }
}

void GPU_Threaded::ClearDisplay()
{
  PushCommand(NewCommand<StateCommand>(GPUBackendCommandType::ClearDisplay));
}

void GPU_Threaded::UpdateDisplay()
{
  m_host_display->ReportDisplayParameters(GetDisplayParameters());

  // The renderer makes its own picture when it is reset.
  if (m_resetting)
    return;

  UpdateDisplayCommand* const cmd = NewCommand<UpdateDisplayCommand>(GPUBackendCommandType::UpdateDisplay);
  cmd->crtc_state = m_crtc_state;
  PushCommand(cmd);
}

void GPU_Threaded::Present(const HostDisplay::FrameInfo& info)
{
  PresentCommand* const cmd = NewCommand<PresentCommand>(GPUBackendCommandType::Present);
  cmd->info = info;
  m_frames_sent++;
  m_frames_to_show += static_cast<uint32_t>(info.show);
  PushCommand(cmd);
  WakeThread();

  while ((m_frames_sent - m_frames_done.load(std::memory_order_acquire)) > MAX_FRAMES_WAITING ||
         (m_frames_to_show - m_frames_shown.load(std::memory_order_relaxed)) > MAX_SHOWN_FRAMES_WAITING)
  {
    m_frame_done_event.Wait();
  }
}

uint64_t GPU_Threaded::GetVRAMRegionRevision(uint32_t left, uint32_t right, uint32_t top, uint32_t bottom) const
{
  return m_renderer->GetVRAMRegionRevision(left, right, top, bottom);
}

void GPU_Threaded::DeleteRendererTexture(HostDisplayTexture* texture)
{
  CallRenderer([texture]() { delete texture; });
}

void GPU_Threaded::UpdateSettings()
{
  GPU::UpdateSettings();

  CallRenderer([this]() {
    CopyRegisters(*m_renderer, *this);
    m_renderer->ResetGraphicsAPIState();
    m_renderer->UpdateSettings();
    m_renderer->RestoreGraphicsAPIState();
  });
}

void GPU_Threaded::Reset(bool clear_vram)
{
  m_resetting = true;
  GPU::Reset(clear_vram);
  m_resetting = false;

  CallRenderer([this, clear_vram]() {
    CopyRegisters(*m_renderer, *this);
    m_renderer->Reset(clear_vram);
  });
}

void GPU_Threaded::CopyRegisters(GPU& to, const GPU& from)
{
  const bool texture_page_changed = to.m_draw_mode.texture_page_changed || from.m_draw_mode.texture_page_changed;
  const bool texture_window_changed = to.m_draw_mode.texture_window_changed || from.m_draw_mode.texture_window_changed;
  to.m_draw_mode = from.m_draw_mode;
  to.m_draw_mode.texture_page_changed = texture_page_changed;
  to.m_draw_mode.texture_window_changed = texture_window_changed;

  to.m_GPUSTAT.bits = from.m_GPUSTAT.bits;
  to.m_drawing_area = from.m_drawing_area;
  to.m_drawing_offset = from.m_drawing_offset;
  to.m_console_is_pal = from.m_console_is_pal;
  to.m_set_texture_disable_mask = from.m_set_texture_disable_mask;
  to.m_crtc_state = from.m_crtc_state;
  to.m_GPUREAD_latch = from.m_GPUREAD_latch;
  to.m_render_command.bits = from.m_render_command.bits;
  to.m_max_run_ahead = from.m_max_run_ahead;
  to.m_fifo_size = from.m_fifo_size;
}

void GPU_Threaded::SwapFIFOWithRenderer()
{
  std::swap(m_blitter_state, m_renderer->m_blitter_state);
  std::swap(m_command_total_words, m_renderer->m_command_total_words);
  std::swap(m_pending_command_ticks, m_renderer->m_pending_command_ticks);
  std::swap(m_vram_transfer, m_renderer->m_vram_transfer);
  std::swap(m_blit_remaining_words, m_renderer->m_blit_remaining_words);
  m_blit_buffer.swap(m_renderer->m_blit_buffer);
  m_fifo.Swap(m_renderer->m_fifo);
}

void GPU_Threaded::SetSmallStates(bool enabled)
{
  // The renderer only looks at it in DoState(), which this thread waits for.
  GPU::SetSmallStates(enabled);
  m_renderer->SetSmallStates(enabled);
}

bool GPU_Threaded::DoState(StateWrapper& sw, HostDisplayTexture** host_texture, bool update_display)
{
  // The renderer writes and reads all of it, so it has the registers for that long.
  bool result = false;
  if (sw.IsWriting())
  {
    CallRenderer([&]() {
      CopyRegisters(*m_renderer, *this);
      SwapFIFOWithRenderer();
      result = m_renderer->DoState(sw, host_texture, update_display);
      SwapFIFOWithRenderer();
    });
    return result;
  }

  m_command_tick_event->Deactivate();

  CallRenderer([&]() {
    result = m_renderer->DoState(sw, host_texture, update_display);
    SwapFIFOWithRenderer();
    CopyRegisters(*this, *m_renderer);

    m_renderer->m_blitter_state = BlitterState::Idle;
    m_renderer->m_command_total_words = 0;
    m_renderer->m_pending_command_ticks = 0;
    m_renderer->m_vram_transfer = {};
    m_renderer->m_blit_remaining_words = 0;
    m_renderer->m_blit_buffer.clear();
    m_renderer->m_fifo.Clear();
  });

  // The renderer still has these for itself.
  m_draw_mode.texture_page_changed = false;
  m_draw_mode.texture_window_changed = false;
  m_drawing_area_changed = false;

  UpdateCRTCConfig();
  if (update_display)
    m_host_display->ReportDisplayParameters(GetDisplayParameters());
  UpdateCRTCTickEvent();
  UpdateCommandTickEvent();
  // Restore the request line without executing a transfer during state loading.
  UpdateDMARequest(false);

  if (result && m_blitter_state == BlitterState::ReadingVRAM)
    ReadVRAM(m_vram_transfer.x, m_vram_transfer.y, m_vram_transfer.width, m_vram_transfer.height);

  return result;
}
