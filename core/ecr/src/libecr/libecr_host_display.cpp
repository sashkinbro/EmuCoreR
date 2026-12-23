#include "libecr/libecr_host_display.h"
#include "common/util/align.h"
#include "core/system/host_interface.h"
#include <cstring>
#include <ecr_api.h>
static ecr_pixel_format GetEcrPixelFormat(HostDisplayPixelFormat format)
{
  switch (format)
  {
    case HostDisplayPixelFormat::BGRA8:
      return ECR_PIXEL_FORMAT_XRGB8888;

    case HostDisplayPixelFormat::RGB565:
      return ECR_PIXEL_FORMAT_RGB565;

    case HostDisplayPixelFormat::RGBA5551:
      return ECR_PIXEL_FORMAT_0RGB1555;

    default:
      break;
  }
  return ECR_PIXEL_FORMAT_UNKNOWN;
}

LibecrHostDisplay::LibecrHostDisplay()
{
  ecr_pixel_format pf = ECR_PIXEL_FORMAT_RGB565;
  if (g_ecr_environment_callback(ECR_ENVIRONMENT_SET_PIXEL_FORMAT, &pf))
    m_current_pixel_format = pf;
}

LibecrHostDisplay::~LibecrHostDisplay() = default;

bool LibecrHostDisplay::CheckPixelFormat(ecr_pixel_format new_format)
{
  if (new_format == ECR_PIXEL_FORMAT_UNKNOWN || m_current_pixel_format == new_format)
    return true;

  if (!g_ecr_environment_callback(ECR_ENVIRONMENT_SET_PIXEL_FORMAT, &new_format))
    return false;

  if (!g_host_interface_storage.UpdateSystemAVInfo(false))
    return false;

  m_current_pixel_format = new_format;
  return true;
}

HostDisplay::RenderAPI LibecrHostDisplay::GetRenderAPI() const
{
  return RenderAPI::None;
}

void* LibecrHostDisplay::GetRenderDevice() const
{
  return nullptr;
}

void* LibecrHostDisplay::GetRenderContext() const
{
  return nullptr;
}

bool LibecrHostDisplay::CreateRenderDevice(const WindowInfo& wi, std::string_view adapter_name, bool debug_device,
                                             bool threaded_presentation)
{
  m_window_info = wi;
  return true;
}

bool LibecrHostDisplay::InitializeRenderDevice(std::string_view shader_cache_directory, bool debug_device,
                                                 bool threaded_presentation)
{
  return true;
}

void LibecrHostDisplay::DestroyRenderDevice()
{
  ClearSoftwareCursor();
}

bool LibecrHostDisplay::CreateResources()
{
  return true;
}

void LibecrHostDisplay::DestroyResources() {}

bool LibecrHostDisplay::ChangeRenderWindow(const WindowInfo& wi)
{
  m_window_info = wi;
  return true;
}

void LibecrHostDisplay::ResizeRenderWindow(int32_t new_window_width, int32_t new_window_height)
{
  m_window_info.surface_width = new_window_width;
  m_window_info.surface_height = new_window_height;
}

std::unique_ptr<HostDisplayTexture> LibecrHostDisplay::CreateTexture(uint32_t width, uint32_t height, uint32_t layers, uint32_t levels,
                                                                       uint32_t samples, HostDisplayPixelFormat format,
                                                                       const void* data, uint32_t data_stride,
                                                                       bool dynamic)
{
  return nullptr;
}

bool LibecrHostDisplay::SupportsDisplayPixelFormat(HostDisplayPixelFormat format) const
{
  // For when we can change the pixel format.
  // return (GetEcrPixelFormat(format) != ECR_PIXEL_FORMAT_UNKNOWN);
  return (GetEcrPixelFormat(format) == m_current_pixel_format);
}

bool LibecrHostDisplay::BeginSetDisplayPixels(HostDisplayPixelFormat format, uint32_t width, uint32_t height, void** out_buffer,
                                                uint32_t* out_pitch)
{
  const ecr_pixel_format ecr_pf = GetEcrPixelFormat(format);
  if (!CheckPixelFormat(ecr_pf))
    return false;

  const uint32_t full_width = (static_cast<uint32_t>(m_display_active_left) + static_cast<uint32_t>(m_display_width - m_display_active_left - m_display_active_width) + width);
  const uint32_t full_height = (static_cast<uint32_t>(m_display_active_top) + static_cast<uint32_t>(m_display_height - m_display_active_top - m_display_active_height) + height);
  const uint32_t pixel_size = GetDisplayPixelFormatSize(format);
  const uint32_t pitch = Common::AlignUpPow2(full_width * GetDisplayPixelFormatSize(format), 4);
  const uint32_t required_size = full_height * pitch;
  const std::array<uint32_t, 5> layout = {static_cast<uint32_t>(m_display_active_left),
                                          static_cast<uint32_t>(m_display_active_top), width, height, pitch};
  if (m_frame_buffer.size() != (required_size / 4) || m_frame_buffer_layout != layout)
  {
    // what was a picture can be a border now
    m_frame_buffer.assign(required_size / 4, 0u);
    m_frame_buffer_layout = layout;
  }

  m_frame_buffer_pitch = pitch;
  SetDisplayTexture(m_frame_buffer.data(), format, full_width, full_height, 0, 0, full_width, full_height);
  *out_buffer = reinterpret_cast<uint8_t*>(m_frame_buffer.data()) + (static_cast<uint32_t>(m_display_active_top) * pitch) + (static_cast<uint32_t>(m_display_active_left) * pixel_size);
  *out_pitch = pitch;
  return true;
}

void LibecrHostDisplay::EndSetDisplayPixels()
{
  // noop
}

bool LibecrHostDisplay::Render()
{
  if (HasDisplayTexture())
  {
    // When the frontend has cleared ECR_AV_ENABLE_VIDEO for this frame
    // (single-instance runahead skip frame, fast-forward, etc.), suppress
    // the refresh callback. The HW renderers' GPU state has already been
    // produced and remains intact for the next live frame.
    if (!g_ecr_skip_video_this_frame)
      g_ecr_video_refresh_callback(m_display_texture_handle, m_display_texture_view_width,
                                     m_display_texture_view_height, m_frame_buffer_pitch);
  }
  else if (!g_ecr_skip_video_this_frame)
    g_ecr_video_refresh_callback(nullptr, 0, 0, 0);

  return true;
}
