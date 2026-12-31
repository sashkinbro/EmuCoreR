// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
//
// EmuCoreR ECR Expanded GPU & PGXP Accuracy Oracle:
//   Golden reference : Software (Single-Threaded, ecr_GPU_UseThread = false)
//   Targets checked  :
//     1) SoftwareThreaded (Software, ecr_GPU_UseThread = true)      -> 100% bit-exact required
//     2) HardwareOpenGL   (OpenGL ES 3.0 headless EGL PBuffer)      -> Exact %, +-1-LSB %, MAE, PSNR (dB)
//     3) HardwareVulkan   (Vulkan 1.0 headless device + staging)    -> Exact %, +-1-LSB %, MAE, PSNR (dB)
//   Includes 14 scenes: shading, dithering, CLUT 4/8/15, semi-transparency, lines/sprites, VRAM blits,
//   clip/offset, texture-window wrap, Gouraud-textured modulation, winding/negative-vertex clipping,
//   512x240 hi-res / 24-bit display, VRAM feedback self-copy, 2x upscaling, and GTE 3D PGXP checks.
//
//   Options: --list  --no-vulkan  --no-gl  --display-texture  --scene <name>  --shard <i>/<n>  --dump-dir <dir>
//   --set <key>=<value> gives the core an option.
//   With --bios <file> --game <cue> it plays a game instead, pressing buttons by itself, and compares every --every-th
//   of --frames frames between the renderers, and the frames after a state is loaded with those before. With --no-input
//   nothing is pressed, so the videos at the start of a game are played.
#include "mips_emitter.h"

#define XXH_INLINE_ALL
#include "../dep/xxhash/include/xxhash.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <vulkan/vulkan.h>
#include <ecr_vulkan.h>

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <dlfcn.h>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace ecr_oracle;

namespace {

struct RgbImage {
  unsigned width = 0;
  unsigned height = 0;
  std::vector<uint8_t> rgb;       // width * height * 3 (R8G8B8 top-to-bottom)
  std::vector<uint8_t> raw_frame; // raw callback buffer (for bit-exact SW vs ThreadedSW check)
  uint64_t raw_hash = 0;
};

struct GpuRunOptions {
  std::string renderer = "Software";
  bool use_thread = false;
  int resolution_scale = 1;
  bool true_color = false;
  bool scaled_dithering = false;
  std::string cpu_mode = "Interpreter";
  bool pgxp_enable = false;
  bool pgxp_cpu = false;
  bool pgxp_culling = true;
  bool pgxp_texture_correction = true;
  bool pgxp_preserve_proj_fp = true;
  bool pgxp_depth_buffer = false;
  std::vector<std::pair<std::string, std::string>> settings;
  // As if they were changed in the menu, all at once before that frame.
  uint32_t change_frame = 0;
  std::vector<std::pair<std::string, std::string>> changed_settings;
};

// A real game instead of a scene.
struct GameRun {
  std::string path;
  std::string bios;  // name in the system directory
  uint32_t frames = 900;
  uint32_t every = 30;
};

struct GpuEnv {
  const GameRun* game = nullptr;
  uint32_t frame = 0;
  std::string sys_dir;
  GpuRunOptions opts;
  std::string res_scale_str = "1";
  bool capture_enabled = false;
  bool texture_pack = false;
  bool settings_changed = false;
  ecr_pixel_format pixel_format = ECR_PIXEL_FORMAT_RGB565;
  ecr_hw_render_callback hw_cb{};
  bool hw_requested = false;

  // OpenGL ES 3.0 headless FBO
  GLuint fbo = 0;
  GLuint color_tex = 0;
  GLuint depth_rb = 0;
  EGLDisplay egl_display = EGL_NO_DISPLAY;
  EGLSurface egl_surface = EGL_NO_SURFACE;
  EGLContext egl_context = EGL_NO_CONTEXT;

  // Vulkan 1.0 headless context + readback staging
  bool vk_negotiated = false;
  ecr_hw_render_context_negotiation_interface_vulkan vk_neg{};
  VkInstance vk_instance = VK_NULL_HANDLE;
  ecr_vulkan_context vk_ctx{};
  ecr_hw_render_interface_vulkan vk_iface{};
  ecr_vulkan_image vk_current_image{};
  bool vk_has_image = false;
  std::mutex vk_queue_mutex;
  VkCommandPool vk_cmd_pool = VK_NULL_HANDLE;
  VkCommandBuffer vk_cmd_buf = VK_NULL_HANDLE;
  VkBuffer vk_staging_buf = VK_NULL_HANDLE;
  VkDeviceMemory vk_staging_mem = VK_NULL_HANDLE;
  VkDeviceSize vk_staging_size = 0;
  bool vk_device_lost = false;
  bool vk_has_display_texture = false;  // taken from the core instead of a frame
  emucorer_display_texture vk_display_texture{};

  RgbImage capture;
};

GpuEnv* g_gpu = nullptr;

inline uint8_t Expand5To8(uint32_t v5) {
  return static_cast<uint8_t>((v5 << 3) | (v5 >> 2));
}

// ============================================================================
// Headless EGL / GLES 3.0
// ============================================================================
bool InitHeadlessEgl(GpuEnv& env) {
  env.egl_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if (env.egl_display == EGL_NO_DISPLAY) {
    std::fprintf(stderr, "EGL: eglGetDisplay failed\n");
    return false;
  }
  EGLint major = 0, minor = 0;
  if (eglInitialize(env.egl_display, &major, &minor) != EGL_TRUE) {
    std::fprintf(stderr, "EGL: eglInitialize failed (0x%x)\n", eglGetError());
    return false;
  }
  const EGLint cfg_attribs[] = {
    EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
    EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR,
    EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
    EGL_DEPTH_SIZE, 24,
    EGL_NONE
  };
  EGLConfig cfg = nullptr;
  EGLint num_cfg = 0;
  if (eglChooseConfig(env.egl_display, cfg_attribs, &cfg, 1, &num_cfg) != EGL_TRUE || num_cfg < 1) {
    std::fprintf(stderr, "EGL: eglChooseConfig failed (0x%x)\n", eglGetError());
    return false;
  }
  const EGLint pb_attribs[] = {EGL_WIDTH, 1280, EGL_HEIGHT, 960, EGL_NONE};
  env.egl_surface = eglCreatePbufferSurface(env.egl_display, cfg, pb_attribs);
  if (env.egl_surface == EGL_NO_SURFACE) {
    std::fprintf(stderr, "EGL: eglCreatePbufferSurface failed (0x%x)\n", eglGetError());
    return false;
  }
  const EGLint ctx_attribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  env.egl_context = eglCreateContext(env.egl_display, cfg, EGL_NO_CONTEXT, ctx_attribs);
  if (env.egl_context == EGL_NO_CONTEXT) {
    std::fprintf(stderr, "EGL: eglCreateContext failed (0x%x)\n", eglGetError());
    return false;
  }
  if (eglMakeCurrent(env.egl_display, env.egl_surface, env.egl_surface, env.egl_context) != EGL_TRUE) {
    std::fprintf(stderr, "EGL: eglMakeCurrent failed (0x%x)\n", eglGetError());
    return false;
  }

  glGenTextures(1, &env.color_tex);
  glBindTexture(GL_TEXTURE_2D, env.color_tex);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2800, 1920, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glBindTexture(GL_TEXTURE_2D, 0);

  glGenRenderbuffers(1, &env.depth_rb);
  glBindRenderbuffer(GL_RENDERBUFFER, env.depth_rb);
  glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, 2800, 1920);
  glBindRenderbuffer(GL_RENDERBUFFER, 0);

  glGenFramebuffers(1, &env.fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, env.fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, env.color_tex, 0);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, env.depth_rb);
  const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  if (status != GL_FRAMEBUFFER_COMPLETE) {
    std::fprintf(stderr, "GLES3: FBO incomplete (0x%x)\n", status);
    return false;
  }
  return true;
}

void ShutdownHeadlessEgl(GpuEnv& env) {
  if (env.egl_display != EGL_NO_DISPLAY) {
    if (env.egl_context != EGL_NO_CONTEXT && env.egl_surface != EGL_NO_SURFACE) {
      eglMakeCurrent(env.egl_display, env.egl_surface, env.egl_surface, env.egl_context);
      if (env.fbo) glDeleteFramebuffers(1, &env.fbo);
      if (env.depth_rb) glDeleteRenderbuffers(1, &env.depth_rb);
      if (env.color_tex) glDeleteTextures(1, &env.color_tex);
    }
    eglMakeCurrent(env.egl_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (env.egl_context != EGL_NO_CONTEXT) eglDestroyContext(env.egl_display, env.egl_context);
    if (env.egl_surface != EGL_NO_SURFACE) eglDestroySurface(env.egl_display, env.egl_surface);
    eglTerminate(env.egl_display);
  }
  env.fbo = env.color_tex = env.depth_rb = 0;
  env.egl_display = EGL_NO_DISPLAY;
  env.egl_surface = EGL_NO_SURFACE;
  env.egl_context = EGL_NO_CONTEXT;
}

// ============================================================================
// Headless Vulkan
// ============================================================================
void VkSetImage(void* handle, const struct ecr_vulkan_image* image, uint32_t, const VkSemaphore*, uint32_t) {
  auto* env = static_cast<GpuEnv*>(handle);
  if (image) {
    env->vk_current_image = *image;
    env->vk_has_image = true;
    env->vk_has_display_texture = false;
  } else {
    env->vk_has_image = false;
  }
}

// --lose-device <n>: every device is lost after n submissions, and the core gets another one, as from the app.
int g_lose_device = 0;
int g_submits_left = 0;
uint32_t g_devices_lost = 0;

uint32_t g_submits = 0;  // for scenes with a limit

VKAPI_ATTR VkResult VKAPI_CALL CountedQueueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo* submits, VkFence fence) {
  g_submits++;
  if (g_lose_device == 0) return vkQueueSubmit(queue, count, submits, fence);
  if (g_submits_left > 0) {
    g_submits_left--;
    return vkQueueSubmit(queue, count, submits, fence);
  }
  return VK_ERROR_DEVICE_LOST;
}
uint32_t g_draws = 0;  // for scenes with a limit

VKAPI_ATTR void VKAPI_CALL CountedDraw(VkCommandBuffer buffer, uint32_t vertices, uint32_t instances, uint32_t first, uint32_t first_instance) {
  g_draws++;
  vkCmdDraw(buffer, vertices, instances, first, first_instance);
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL CountedDeviceProcAddr(VkDevice device, const char* name) {
  if (std::strcmp(name, "vkCmdDraw") == 0) return reinterpret_cast<PFN_vkVoidFunction>(&CountedDraw);
  if (std::strcmp(name, "vkQueueSubmit") == 0) return reinterpret_cast<PFN_vkVoidFunction>(&CountedQueueSubmit);
  return vkGetDeviceProcAddr(device, name);
}

// For scenes that are drawn as on a GPU that can't blend with a second color from the shader.
bool g_no_dual_source = false;

VKAPI_ATTR void VKAPI_CALL FeaturesWithoutDualSource(VkPhysicalDevice device, VkPhysicalDeviceFeatures* features) {
  vkGetPhysicalDeviceFeatures(device, features);
  features->dualSrcBlend = VK_FALSE;
}
void GL_APIENTRY GetIntegerWithoutDualSource(GLenum name, GLint* values) {
  constexpr GLenum MAX_DUAL_SOURCE_DRAW_BUFFERS = 0x88FC;
  if (name == MAX_DUAL_SOURCE_DRAW_BUFFERS) *values = 0;
  else glGetIntegerv(name, values);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL ChangedInstanceProcAddr(VkInstance instance, const char* name) {
  if (g_no_dual_source && std::strcmp(name, "vkGetPhysicalDeviceFeatures") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(&FeaturesWithoutDualSource);
  if (std::strcmp(name, "vkGetDeviceProcAddr") == 0) return reinterpret_cast<PFN_vkVoidFunction>(&CountedDeviceProcAddr);
  return vkGetInstanceProcAddr(instance, name);
}

uint32_t VkGetSyncIndex(void*) { return 0; }
uint32_t VkGetSyncIndexMask(void*) { return 1; }
void VkSetCommandBuffers(void*, uint32_t, const VkCommandBuffer*) {}

void VkWaitSyncIndex(void* handle) {
  auto* env = static_cast<GpuEnv*>(handle);
  if (env->vk_ctx.queue != VK_NULL_HANDLE) {
    std::lock_guard<std::mutex> lock(env->vk_queue_mutex);
    vkQueueWaitIdle(env->vk_ctx.queue);
  }
}

void VkLockQueue(void* handle) { static_cast<GpuEnv*>(handle)->vk_queue_mutex.lock(); }
void VkUnlockQueue(void* handle) { static_cast<GpuEnv*>(handle)->vk_queue_mutex.unlock(); }
void VkSetSignalSemaphore(void*, VkSemaphore) {}

bool InitHeadlessVulkanForEnv(GpuEnv& env) {
  const VkApplicationInfo* app_info = nullptr;
  if (env.vk_negotiated && env.vk_neg.get_application_info) {
    app_info = env.vk_neg.get_application_info();
  }
  VkApplicationInfo fallback_app{};
  fallback_app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
  if (!app_info) {
    fallback_app.pApplicationName = "GpuOracle";
    fallback_app.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
    fallback_app.pEngineName = "EmuCoreR";
    fallback_app.engineVersion = VK_MAKE_VERSION(1, 0, 0);
    fallback_app.apiVersion = VK_API_VERSION_1_0;
    app_info = &fallback_app;
  }

  VkInstanceCreateInfo ici{};
  ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
  ici.pApplicationInfo = app_info;
  VkResult res = vkCreateInstance(&ici, nullptr, &env.vk_instance);
  if (res != VK_SUCCESS) {
    std::fprintf(stderr, "Vulkan: vkCreateInstance failed (%d)\n", static_cast<int>(res));
    return false;
  }

  if (!env.vk_negotiated || !env.vk_neg.create_device) {
    std::fprintf(stderr, "Vulkan: core did not provide negotiation create_device\n");
    return false;
  }
  if (!env.vk_neg.create_device(&env.vk_ctx, env.vk_instance, VK_NULL_HANDLE, VK_NULL_HANDLE,
                                ChangedInstanceProcAddr, nullptr, 0, nullptr, 0, nullptr)) {
    std::fprintf(stderr, "Vulkan: core create_device failed\n");
    return false;
  }

  env.vk_iface.interface_type = ECR_HW_RENDER_INTERFACE_VULKAN;
  env.vk_iface.interface_version = ECR_HW_RENDER_INTERFACE_VULKAN_VERSION;
  env.vk_iface.handle = &env;
  env.vk_iface.instance = env.vk_instance;
  env.vk_iface.gpu = env.vk_ctx.gpu;
  env.vk_iface.device = env.vk_ctx.device;
  env.vk_iface.get_device_proc_addr = vkGetDeviceProcAddr;
  env.vk_iface.get_instance_proc_addr = vkGetInstanceProcAddr;
  env.vk_iface.queue = env.vk_ctx.queue;
  env.vk_iface.queue_index = env.vk_ctx.queue_family_index;
  env.vk_iface.set_image = VkSetImage;
  env.vk_iface.get_sync_index = VkGetSyncIndex;
  env.vk_iface.get_sync_index_mask = VkGetSyncIndexMask;
  env.vk_iface.set_command_buffers = VkSetCommandBuffers;
  env.vk_iface.wait_sync_index = VkWaitSyncIndex;
  env.vk_iface.lock_queue = VkLockQueue;
  env.vk_iface.unlock_queue = VkUnlockQueue;
  env.vk_iface.set_signal_semaphore = VkSetSignalSemaphore;

  VkCommandPoolCreateInfo cpci{};
  cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
  cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  cpci.queueFamilyIndex = env.vk_ctx.queue_family_index;
  if (vkCreateCommandPool(env.vk_ctx.device, &cpci, nullptr, &env.vk_cmd_pool) != VK_SUCCESS) {
    std::fprintf(stderr, "Vulkan: vkCreateCommandPool failed\n");
    return false;
  }

  VkCommandBufferAllocateInfo cbai{};
  cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
  cbai.commandPool = env.vk_cmd_pool;
  cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  cbai.commandBufferCount = 1;
  if (vkAllocateCommandBuffers(env.vk_ctx.device, &cbai, &env.vk_cmd_buf) != VK_SUCCESS) {
    std::fprintf(stderr, "Vulkan: vkAllocateCommandBuffers failed\n");
    return false;
  }
  return true;
}

void CleanupVulkanOracleResources(GpuEnv& env) {
  if (env.vk_ctx.device != VK_NULL_HANDLE) {
    vkDeviceWaitIdle(env.vk_ctx.device);
    if (env.vk_staging_buf != VK_NULL_HANDLE) {
      vkDestroyBuffer(env.vk_ctx.device, env.vk_staging_buf, nullptr);
      env.vk_staging_buf = VK_NULL_HANDLE;
    }
    if (env.vk_staging_mem != VK_NULL_HANDLE) {
      vkFreeMemory(env.vk_ctx.device, env.vk_staging_mem, nullptr);
      env.vk_staging_mem = VK_NULL_HANDLE;
    }
    if (env.vk_cmd_pool != VK_NULL_HANDLE) {
      vkDestroyCommandPool(env.vk_ctx.device, env.vk_cmd_pool, nullptr);
      env.vk_cmd_pool = VK_NULL_HANDLE;
    }
  }
}

void DestroyVulkanInstance(GpuEnv& env) {
  if (env.vk_ctx.device != VK_NULL_HANDLE) {
    vkDeviceWaitIdle(env.vk_ctx.device);
    vkDestroyDevice(env.vk_ctx.device, nullptr);
    env.vk_ctx.device = VK_NULL_HANDLE;
  }
  if (env.vk_instance != VK_NULL_HANDLE) {
    vkDestroyInstance(env.vk_instance, nullptr);
    env.vk_instance = VK_NULL_HANDLE;
  }
  env.vk_ctx = {};
  env.vk_has_image = false;
}

bool EnsureVulkanStagingBuffer(GpuEnv& env, VkDeviceSize needed) {
  if (env.vk_staging_buf != VK_NULL_HANDLE && env.vk_staging_size >= needed) return true;
  if (env.vk_staging_buf != VK_NULL_HANDLE) {
    vkDestroyBuffer(env.vk_ctx.device, env.vk_staging_buf, nullptr);
    env.vk_staging_buf = VK_NULL_HANDLE;
  }
  if (env.vk_staging_mem != VK_NULL_HANDLE) {
    vkFreeMemory(env.vk_ctx.device, env.vk_staging_mem, nullptr);
    env.vk_staging_mem = VK_NULL_HANDLE;
  }

  VkBufferCreateInfo bci{};
  bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  bci.size = needed;
  bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  if (vkCreateBuffer(env.vk_ctx.device, &bci, nullptr, &env.vk_staging_buf) != VK_SUCCESS) return false;

  VkMemoryRequirements mem_req{};
  vkGetBufferMemoryRequirements(env.vk_ctx.device, env.vk_staging_buf, &mem_req);

  VkPhysicalDeviceMemoryProperties mem_props{};
  vkGetPhysicalDeviceMemoryProperties(env.vk_ctx.gpu, &mem_props);

  uint32_t chosen_type = UINT32_MAX;
  const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  for (uint32_t i = 0; i < mem_props.memoryTypeCount; i++) {
    if ((mem_req.memoryTypeBits & (1u << i)) && ((mem_props.memoryTypes[i].propertyFlags & want) == want)) {
      chosen_type = i;
      break;
    }
  }
  if (chosen_type == UINT32_MAX) {
    for (uint32_t i = 0; i < mem_props.memoryTypeCount; i++) {
      if ((mem_req.memoryTypeBits & (1u << i)) &&
          (mem_props.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
        chosen_type = i;
        break;
      }
    }
  }
  if (chosen_type == UINT32_MAX) return false;

  VkMemoryAllocateInfo mai{};
  mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  mai.allocationSize = mem_req.size;
  mai.memoryTypeIndex = chosen_type;
  if (vkAllocateMemory(env.vk_ctx.device, &mai, nullptr, &env.vk_staging_mem) != VK_SUCCESS) return false;
  if (vkBindBufferMemory(env.vk_ctx.device, env.vk_staging_buf, env.vk_staging_mem, 0) != VK_SUCCESS) return false;
  env.vk_staging_size = needed;
  return true;
}

bool ReadbackVulkanFrame(GpuEnv& env, unsigned width, unsigned height) {
  if (!env.vk_has_image || env.vk_current_image.create_info.image == VK_NULL_HANDLE) return false;
  emucorer_display_texture shown{};
  if (env.vk_has_display_texture) {
    shown = env.vk_display_texture;
  } else {
    shown.view_width = shown.width = static_cast<int32_t>(width);
    shown.view_height = shown.height = static_cast<int32_t>(height);
  }
  const uint32_t view_width = static_cast<uint32_t>(shown.view_width);
  const uint32_t view_height = static_cast<uint32_t>(shown.view_height);
  const VkDeviceSize byte_size = static_cast<VkDeviceSize>(view_width) * view_height * 4u;
  if (!EnsureVulkanStagingBuffer(env, byte_size)) return false;

  std::lock_guard<std::mutex> lock(env.vk_queue_mutex);
  vkQueueWaitIdle(env.vk_ctx.queue);

  vkResetCommandBuffer(env.vk_cmd_buf, 0);
  VkCommandBufferBeginInfo cbbi{};
  cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  if (vkBeginCommandBuffer(env.vk_cmd_buf, &cbbi) != VK_SUCCESS) return false;

  const VkImage img = env.vk_current_image.create_info.image;
  const VkImageLayout old_layout = env.vk_current_image.image_layout;

  VkImageMemoryBarrier to_src{};
  to_src.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  to_src.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
  to_src.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  to_src.oldLayout = old_layout;
  to_src.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  to_src.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  to_src.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  to_src.image = img;
  to_src.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vkCmdPipelineBarrier(env.vk_cmd_buf, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_src);

  VkBufferImageCopy region{};
  region.bufferOffset = 0;
  region.bufferRowLength = 0;
  region.bufferImageHeight = 0;
  region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.imageOffset = {shown.view_x, shown.view_y, 0};
  region.imageExtent = {view_width, view_height, 1};
  vkCmdCopyImageToBuffer(env.vk_cmd_buf, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         env.vk_staging_buf, 1, &region);

  VkImageMemoryBarrier restore = to_src;
  restore.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  restore.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  restore.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  restore.newLayout = old_layout;
  vkCmdPipelineBarrier(env.vk_cmd_buf, VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &restore);

  if (vkEndCommandBuffer(env.vk_cmd_buf) != VK_SUCCESS) return false;

  VkSubmitInfo si{};
  si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  si.commandBufferCount = 1;
  si.pCommandBuffers = &env.vk_cmd_buf;
  if (vkQueueSubmit(env.vk_ctx.queue, 1, &si, VK_NULL_HANDLE) != VK_SUCCESS) return false;
  vkQueueWaitIdle(env.vk_ctx.queue);

  void* mapped = nullptr;
  if (vkMapMemory(env.vk_ctx.device, env.vk_staging_mem, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) return false;
  VkMappedMemoryRange rng{};
  rng.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
  rng.memory = env.vk_staging_mem;
  rng.offset = 0;
  rng.size = VK_WHOLE_SIZE;
  vkInvalidateMappedMemoryRanges(env.vk_ctx.device, 1, &rng);

  const auto* rgba = static_cast<const uint8_t*>(mapped);
  const bool is_bgr = (env.vk_current_image.create_info.format == VK_FORMAT_B8G8R8A8_UNORM);
  env.capture.width = width;
  env.capture.height = height;
  env.capture.rgb.assign(static_cast<size_t>(width) * height * 3u, 0);
  for (int32_t y = std::max(shown.top, 0); y < std::min(shown.top + shown.height, static_cast<int32_t>(height)); y++) {
    const size_t view_y = static_cast<size_t>(y - shown.top) * view_height / static_cast<size_t>(shown.height);
    for (int32_t x = std::max(shown.left, 0); x < std::min(shown.left + shown.width, static_cast<int32_t>(width)); x++) {
      const size_t view_x = static_cast<size_t>(x - shown.left) * view_width / static_cast<size_t>(shown.width);
      const uint8_t* from = rgba + (view_y * view_width + view_x) * 4u;
      uint8_t* to = &env.capture.rgb[(static_cast<size_t>(y) * width + static_cast<size_t>(x)) * 3u];
      to[0] = from[is_bgr ? 2 : 0];
      to[1] = from[1];
      to[2] = from[is_bgr ? 0 : 2];
    }
  }
  vkUnmapMemory(env.vk_ctx.device, env.vk_staging_mem);
  return true;
}

// Without this a program that doesn't compile only shows as a picture with things missing.
int g_core_errors = 0;
constexpr char kDamagedPicture[] = "-8x32-0-0-32x32-P0-15.png";  // of a pack, damaged on purpose
bool g_press_buttons = true;

void LogCallback(enum ecr_log_level level, const char* fmt, ...) {
  if (level != ECR_LOG_ERROR) return;
  char text[1024];
  va_list args;
  va_start(args, fmt);
  std::vsnprintf(text, sizeof(text), fmt, args);
  va_end(args);
  if (g_lose_device > 0 && std::strstr(text, "VK_ERROR_DEVICE_LOST") != nullptr) return;
  if (std::strstr(text, kDamagedPicture) != nullptr) return;
  if (++g_core_errors <= 20) std::printf("CORE ERROR: %s", text);
}

// Options of the core from --set.
std::vector<std::pair<std::string, std::string>> g_option_overrides;

std::string g_dump_dir;  // --dump-dir
bool g_take_display_texture = false;  // --display-texture
int g_display_textures_taken = 0;

bool EnvironmentCallback(unsigned command, void* data) {
  switch (command) {
    case ECR_ENVIRONMENT_GET_LOG_INTERFACE:
      static_cast<ecr_log_callback*>(data)->log = LogCallback;
      return true;
    case ECR_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
    case ECR_ENVIRONMENT_GET_SAVE_DIRECTORY:
      *static_cast<const char**>(data) = g_gpu->sys_dir.c_str();
      return true;
    case ECR_ENVIRONMENT_GET_VARIABLE: {
      auto* var = static_cast<ecr_variable*>(data);
      const std::string key(var->key ? var->key : "");
      const char* val = nullptr;
      for (const auto& [name, value] : g_option_overrides) {
        if (key == name) {
          var->value = value.c_str();
          return true;
        }
      }
      if (g_gpu->opts.change_frame != 0 && g_gpu->frame >= g_gpu->opts.change_frame) {
        for (const auto& [name, value] : g_gpu->opts.changed_settings) {
          if (key == name) {
            var->value = value.c_str();
            return true;
          }
        }
      }
      for (const auto& [name, value] : g_gpu->opts.settings) {
        if (key == name) {
          var->value = value.c_str();
          return true;
        }
      }
      if (key == "ecr_GPU_Renderer") val = g_gpu->opts.renderer.c_str();
      else if (key == "ecr_GPU_UseThread") val = g_gpu->opts.use_thread ? "true" : "false";
      else if (key == "ecr_GPU_ResolutionScale") val = g_gpu->res_scale_str.c_str();
      else if (key == "ecr_GPU_TextureFilter") val = "Nearest";
      else if (key == "ecr_GPU_TrueColor") val = g_gpu->opts.true_color ? "true" : "false";
      else if (key == "ecr_GPU_ScaledDithering") val = g_gpu->opts.scaled_dithering ? "true" : "false";
      else if (key == "ecr_GPU_MSAA") val = "1";
      else if (key == "ecr_GPU_DeinterlacingMode") val = "Disabled";  // so that every other line is left out as on a console
      else if (key == "ecr_GPU_PGXPEnable") val = g_gpu->opts.pgxp_enable ? "true" : "false";
      else if (key == "ecr_GPU_PGXPCPU") val = g_gpu->opts.pgxp_cpu ? "true" : "false";
      else if (key == "ecr_GPU_PGXPCulling") val = g_gpu->opts.pgxp_culling ? "true" : "false";
      else if (key == "ecr_GPU_PGXPTextureCorrection") val = g_gpu->opts.pgxp_texture_correction ? "true" : "false";
      else if (key == "ecr_GPU_PGXPPreserveProjFP") val = g_gpu->opts.pgxp_preserve_proj_fp ? "true" : "false";
      else if (key == "ecr_GPU_PGXPDepthBuffer") val = g_gpu->opts.pgxp_depth_buffer ? "true" : "false";
      else if (key == "ecr_GPU_UseSoftwareRendererForReadbacks") val = "false";
      else if (key == "ecr_TextureReplacements_EnableVRAMWriteReplacements" ||
               key == "ecr_TextureReplacements_PreloadTextures")
        val = (g_gpu->texture_pack && g_gpu->frame > 0u) ? "true" : "false";
      else if (key == "ecr_Display_CropMode") val = "None";
      else if (key == "ecr_Display_AspectRatio") val = "4:3";
      else if (key == "ecr_CPU_ExecutionMode") val = g_gpu->opts.cpu_mode.c_str();
      else if (key == "ecr_CPU_FastmemMode") val = "MMap";
      else if (key == "ecr_Console_Region") val = "NTSC-U";
      else if (key == "ecr_BIOS_PathNTSCU") val = g_gpu->game ? g_gpu->game->bios.c_str() : "gpu_oracle_bios.bin";
      else if (key == "ecr_MemoryCards_Card1Type" || key == "ecr_MemoryCards_Card2Type") val = "None";
      else if (key == "ecr_BIOS_PatchFastBoot" && g_gpu->game) val = "true";
      else if (key == "ecr_BIOS_PatchFastBoot" || key == "ecr_Main_ApplyGameSettings") val = "false";
      else if (key == "ecr_CDROM_ReadThread" || key == "ecr_Audio_FastHook") val = "false";
      var->value = val;
      return val != nullptr;
    }
    case ECR_ENVIRONMENT_GET_VARIABLE_UPDATE:
      *static_cast<bool*>(data) = std::exchange(g_gpu->settings_changed, false) || (g_gpu->texture_pack && g_gpu->frame == 1u) ||
                                   (g_gpu->opts.change_frame != 0 && g_gpu->frame == g_gpu->opts.change_frame);
      return true;
    case ECR_ENVIRONMENT_GET_CAN_DUPE:
      *static_cast<bool*>(data) = true;
      return true;
    case ECR_ENVIRONMENT_SET_PIXEL_FORMAT:
      if (!data) return false;
      g_gpu->pixel_format = *static_cast<const ecr_pixel_format*>(data);
      return true;
    case ECR_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
      if (!data) return false;
      if (g_gpu->opts.renderer == "Vulkan") {
        *static_cast<unsigned*>(data) = ECR_HW_CONTEXT_VULKAN;
        return true;
      }
      if (g_gpu->opts.renderer == "OpenGL") {
        *static_cast<unsigned*>(data) = ECR_HW_CONTEXT_OPENGLES_VERSION;
        return true;
      }
      return false;
    case ECR_ENVIRONMENT_SET_HW_RENDER: {
      if (!data) return false;
      auto* cb = static_cast<ecr_hw_render_callback*>(data);
      if (g_gpu->opts.renderer == "OpenGL") {
        if (cb->context_type != ECR_HW_CONTEXT_OPENGLES3 &&
            cb->context_type != ECR_HW_CONTEXT_OPENGLES_VERSION) return false;
        cb->get_proc_address = [](const char* sym) -> ecr_proc_address_t {
          if (g_no_dual_source && std::strcmp(sym, "glGetIntegerv") == 0)
            return reinterpret_cast<ecr_proc_address_t>(&GetIntegerWithoutDualSource);
          return reinterpret_cast<ecr_proc_address_t>(eglGetProcAddress(sym));
        };
        cb->get_current_framebuffer = []() -> uintptr_t { return static_cast<uintptr_t>(g_gpu->fbo); };
        cb->depth = true;
        cb->stencil = false;
        g_gpu->hw_cb = *cb;
        g_gpu->hw_requested = true;
        return true;
      }
      if (g_gpu->opts.renderer == "Vulkan") {
        if (cb->context_type != ECR_HW_CONTEXT_VULKAN) return false;
        g_gpu->hw_cb = *cb;
        g_gpu->hw_requested = true;
        return true;
      }
      return false;
    }
    case ECR_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE: {
      if (!data || g_gpu->opts.renderer != "Vulkan") return false;
      const auto* hdr = static_cast<const ecr_hw_render_context_negotiation_interface*>(data);
      if (hdr->interface_type != ECR_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN) return false;
      g_gpu->vk_neg = *static_cast<const ecr_hw_render_context_negotiation_interface_vulkan*>(data);
      g_gpu->vk_negotiated = true;
      return true;
    }
    case ECR_ENVIRONMENT_GET_HW_RENDER_INTERFACE: {
      if (!data || g_gpu->opts.renderer != "Vulkan" || g_gpu->vk_ctx.device == VK_NULL_HANDLE) return false;
      *static_cast<const ecr_hw_render_interface**>(data) =
        reinterpret_cast<const ecr_hw_render_interface*>(&g_gpu->vk_iface);
      return true;
    }
    case EMUCORER_ENVIRONMENT_DEVICE_LOST:
      g_gpu->vk_device_lost = true;
      return true;
    case EMUCORER_ENVIRONMENT_SHOW_DISPLAY_TEXTURE: {
      if (!data || !g_take_display_texture) return false;
      g_gpu->vk_display_texture = *static_cast<const emucorer_display_texture*>(data);
      g_gpu->vk_current_image = *g_gpu->vk_display_texture.image;
      g_gpu->vk_has_display_texture = g_gpu->vk_has_image = true;
      g_display_textures_taken++;
      return true;
    }
    case ECR_ENVIRONMENT_SET_SYSTEM_AV_INFO:
    case ECR_ENVIRONMENT_SET_GEOMETRY:
    case ECR_ENVIRONMENT_SET_SUPPORT_NO_GAME:
    case ECR_ENVIRONMENT_SET_CORE_OPTIONS_V2:
    case ECR_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL:
    case ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY:
    case ECR_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK:
      return true;
    default:
      return false;
  }
}

// On the thread that draws.
void CheckGlErrors() {
  if (eglGetCurrentContext() == EGL_NO_CONTEXT) return;
  for (GLenum error = glGetError(); error != GL_NO_ERROR; error = glGetError()) {
    std::printf("GL ERROR: 0x%x\n", error);
    g_core_errors++;
  }
}

void VideoCallback(const void* data, unsigned width, unsigned height, size_t pitch) {
  if (data == ECR_HW_FRAME_BUFFER_VALID && g_gpu && g_gpu->opts.renderer == "OpenGL") CheckGlErrors();
  if (!g_gpu || !g_gpu->capture_enabled || !data || width == 0 || height == 0) return;

  if (data == ECR_HW_FRAME_BUFFER_VALID) {
    if (g_gpu->opts.renderer == "Vulkan") {
      ReadbackVulkanFrame(*g_gpu, width, height);
      return;
    }
    glFinish();
    glBindFramebuffer(GL_READ_FRAMEBUFFER, g_gpu->fbo);
    std::vector<uint8_t> rgba(static_cast<size_t>(width) * height * 4u, 0u);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height),
                 GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);

    g_gpu->capture.width = width;
    g_gpu->capture.height = height;
    g_gpu->capture.rgb.resize(static_cast<size_t>(width) * height * 3u);
    for (unsigned y = 0; y < height; y++) {
      const unsigned src_y = g_gpu->hw_cb.bottom_left_origin ? (height - 1u - y) : y;
      const uint8_t* src_row = rgba.data() + static_cast<size_t>(src_y) * width * 4u;
      uint8_t* dst_row = g_gpu->capture.rgb.data() + static_cast<size_t>(y) * width * 3u;
      for (unsigned x = 0; x < width; x++) {
        dst_row[x * 3u + 0u] = src_row[x * 4u + 0u];
        dst_row[x * 3u + 1u] = src_row[x * 4u + 1u];
        dst_row[x * 3u + 2u] = src_row[x * 4u + 2u];
      }
    }
    return;
  }

  const size_t bpp = (g_gpu->pixel_format == ECR_PIXEL_FORMAT_XRGB8888) ? 4u : 2u;
  g_gpu->capture.width = width;
  g_gpu->capture.height = height;
  g_gpu->capture.rgb.resize(static_cast<size_t>(width) * height * 3u);
  g_gpu->capture.raw_frame.resize(static_cast<size_t>(width) * height * bpp);
  const auto* src = static_cast<const uint8_t*>(data);

  for (unsigned y = 0; y < height; y++) {
    const uint8_t* srow = src + y * pitch;
    std::memcpy(g_gpu->capture.raw_frame.data() + static_cast<size_t>(y) * width * bpp, srow, width * bpp);
    uint8_t* drow = g_gpu->capture.rgb.data() + static_cast<size_t>(y) * width * 3u;
    if (g_gpu->pixel_format == ECR_PIXEL_FORMAT_XRGB8888) {
      for (unsigned x = 0; x < width; x++) {
        const uint32_t px = *reinterpret_cast<const uint32_t*>(srow + x * 4u);
        drow[x * 3u + 0u] = static_cast<uint8_t>((px >> 16) & 0xFFu);
        drow[x * 3u + 1u] = static_cast<uint8_t>((px >> 8) & 0xFFu);
        drow[x * 3u + 2u] = static_cast<uint8_t>(px & 0xFFu);
      }
    } else if (g_gpu->pixel_format == ECR_PIXEL_FORMAT_0RGB1555) {
      for (unsigned x = 0; x < width; x++) {
        const uint16_t px = *reinterpret_cast<const uint16_t*>(srow + x * 2u);
        drow[x * 3u + 0u] = Expand5To8((px >> 10) & 31u);
        drow[x * 3u + 1u] = Expand5To8((px >> 5) & 31u);
        drow[x * 3u + 2u] = Expand5To8(px & 31u);
      }
    } else {
      for (unsigned x = 0; x < width; x++) {
        const uint16_t px = *reinterpret_cast<const uint16_t*>(srow + x * 2u);
        drow[x * 3u + 0u] = Expand5To8((px >> 11) & 31u);
        drow[x * 3u + 1u] = Expand5To8((px >> 6) & 31u);
        drow[x * 3u + 2u] = Expand5To8(px & 31u);
      }
    }
  }
  g_gpu->capture.raw_hash = Fnv1a64(g_gpu->capture.raw_frame.data(), g_gpu->capture.raw_frame.size());
}

void EmitGpuWaitReady(BiosBuilder& b) {
  b.Lw(T9, 4, S0);
  b.Lui(T8, 0x1000u);  // GPUSTAT bit 28
  b.And(T9, T9, T8);
  b.Beq(T9, ZERO, -4);
  b.Nop();
}

void Gp0(BiosBuilder& b, uint32_t word) {
  b.Li32(T0, word);
  b.Sw(T0, 0, S0);
}

void Gp1(BiosBuilder& b, uint32_t word) {
  b.Li32(T0, word);
  b.Sw(T0, 4, S0);
}

constexpr uint32_t PackXY(int16_t x, int16_t y) {
  return (static_cast<uint32_t>(static_cast<uint16_t>(y)) << 16) |
         static_cast<uint32_t>(static_cast<uint16_t>(x));
}

constexpr uint32_t PackUVPal(uint8_t u, uint8_t v, uint16_t clut) {
  return (static_cast<uint32_t>(clut) << 16) |
         (static_cast<uint32_t>(v) << 8) | static_cast<uint32_t>(u);
}

constexpr uint32_t PackClut(uint16_t cx_div16, uint16_t cy) {
  return ((static_cast<uint32_t>(cy) & 0x1FFu) << 6) | (static_cast<uint32_t>(cx_div16) & 0x3Fu);
}

constexpr uint32_t PackTexpage(uint16_t tx_div64, uint16_t ty_div256, uint16_t depth_0_1_2, uint16_t abr = 0u) {
  return (static_cast<uint32_t>(depth_0_1_2 & 3u) << 7) |
         (static_cast<uint32_t>(abr & 3u) << 5) |
         (static_cast<uint32_t>(ty_div256 & 1u) << 4) |
         (static_cast<uint32_t>(tx_div64) & 0xFu);
}

void EmitScenePrologue(BiosBuilder& b, uint32_t bg_rgb24 = 0x181410u, uint32_t disp_mode = 0x08000001u,
                       uint32_t width = 320u, uint32_t height = 240u) {
  b.Seek(0x0u);
  b.J(0xBFC00400u);
  b.Nop();
  b.Seek(0x400u);

  // Enable COP0 CU2 so GTE tests work if used
  b.Li32(T0, 0x40400000u);
  b.Mtc0(T0, 12u);
  b.Nop();

  b.Li32(S0, 0xBF801810u);
  Gp1(b, 0x00000000u);  // Reset GPU
  Gp1(b, 0x03000000u);  // Display enable = ON
  Gp1(b, 0x04000000u);  // DMA direction = Off
  Gp1(b, 0x05000000u);  // Display VRAM start = (0, 0)
  Gp1(b, 0x06C60260u);  // Horizontal display range
  Gp1(b, 0x07040010u);  // Vertical display range: 240 lines
  Gp1(b, disp_mode);    // Display mode

  Gp0(b, 0xE1000400u);  // dfe=1, dither off
  Gp0(b, 0xE2000000u);
  Gp0(b, 0xE3000000u);
  Gp0(b, 0xE4000000u | ((height - 1u) << 10) | (width - 1u));
  Gp0(b, 0xE5000000u);
  Gp0(b, 0xE6000000u);

  Gp0(b, 0x02000000u | (bg_rgb24 & 0xFFFFFFu));
  Gp0(b, PackXY(0, 0));
  Gp0(b, PackXY(static_cast<int16_t>(width), static_cast<int16_t>(height)));
  EmitGpuWaitReady(b);
}

void UploadTexturesAndPalettes(BiosBuilder& b) {
  std::vector<uint16_t> pal4(16u);
  for (uint16_t i = 0; i < 16u; i++) {
    uint16_t r = (i * 2u) & 31u;
    uint16_t g = ((15u - i) * 2u) & 31u;
    uint16_t bl = ((i & 3u) * 8u) & 31u;
    uint16_t stp = (i >= 12u) ? 0x8000u : 0x0000u;
    pal4[i] = stp | (bl << 10) | (g << 5) | r;
  }
  pal4[0] = 0x0000u;
  EmitGpuWaitReady(b);
  Gp0(b, 0xA0000000u);
  Gp0(b, PackXY(0, 256));
  Gp0(b, PackXY(16, 1));
  for (size_t i = 0; i < pal4.size(); i += 2) {
    Gp0(b, (static_cast<uint32_t>(pal4[i + 1]) << 16) | pal4[i]);
  }

  std::vector<uint16_t> pal8(256u);
  for (uint16_t i = 0; i < 256u; i++) {
    uint16_t r = (i & 31u);
    uint16_t g = ((i * 3u) >> 3) & 31u;
    uint16_t bl = ((255u - i) >> 3) & 31u;
    pal8[i] = (bl << 10) | (g << 5) | r;
  }
  pal8[0] = 0x0000u;
  EmitGpuWaitReady(b);
  Gp0(b, 0xA0000000u);
  Gp0(b, PackXY(0, 258));
  Gp0(b, PackXY(256, 1));
  for (size_t i = 0; i < pal8.size(); i += 2) {
    Gp0(b, (static_cast<uint32_t>(pal8[i + 1]) << 16) | pal8[i]);
  }

  EmitGpuWaitReady(b);
  Gp0(b, 0xA0000000u);
  Gp0(b, PackXY(512, 0));
  Gp0(b, PackXY(16, 64));
  for (uint32_t y = 0; y < 64u; y++) {
    for (uint32_t hw = 0; hw < 16u; hw += 2u) {
      auto pack4 = [&](uint32_t h) -> uint16_t {
        uint16_t w = 0;
        for (uint32_t nib = 0; nib < 4u; nib++) {
          uint32_t x = h * 4u + nib;
          uint32_t idx = ((x / 4u + y / 4u) & 15u);
          if (idx == 0u && ((x ^ y) & 8u)) idx = 1u;
          w |= static_cast<uint16_t>(idx << (nib * 4u));
        }
        return w;
      };
      Gp0(b, (static_cast<uint32_t>(pack4(hw + 1u)) << 16) | pack4(hw));
    }
  }

  EmitGpuWaitReady(b);
  Gp0(b, 0xA0000000u);
  Gp0(b, PackXY(576, 0));
  Gp0(b, PackXY(32, 64));
  for (uint32_t y = 0; y < 64u; y++) {
    for (uint32_t hw = 0; hw < 32u; hw += 2u) {
      auto pack8 = [&](uint32_t h) -> uint16_t {
        uint8_t lo = static_cast<uint8_t>((h * 4u + y * 3u) | 1u);
        uint8_t hi = static_cast<uint8_t>(((h * 4u + 2u) + y * 5u) | 1u);
        return static_cast<uint16_t>((static_cast<uint16_t>(hi) << 8) | lo);
      };
      Gp0(b, (static_cast<uint32_t>(pack8(hw + 1u)) << 16) | pack8(hw));
    }
  }

  EmitGpuWaitReady(b);
  Gp0(b, 0xA0000000u);
  Gp0(b, PackXY(640, 0));
  Gp0(b, PackXY(64, 64));
  for (uint32_t y = 0; y < 64u; y++) {
    for (uint32_t x = 0; x < 64u; x += 2u) {
      auto rgb15 = [&](uint32_t px) -> uint16_t {
        uint16_t r = (px >> 1) & 31u;
        uint16_t g = (y >> 1) & 31u;
        uint16_t bl = ((px ^ y) >> 1) & 31u;
        uint16_t stp = (((px / 8u) + (y / 8u)) & 1u) ? 0x8000u : 0x0000u;
        return stp | (bl << 10) | (g << 5) | r;
      };
      Gp0(b, (static_cast<uint32_t>(rgb15(x + 1u)) << 16) | rgb15(x));
    }
  }
  EmitGpuWaitReady(b);
}

void EmitDrawRichTextureScene(BiosBuilder& b) {
  UploadTexturesAndPalettes(b);
  const uint32_t pal4 = PackClut(0u, 256u);
  const uint32_t pal8 = PackClut(0u, 258u);
  const uint32_t tp4 = PackTexpage(8u, 0u, 0u);
  const uint32_t tp8 = PackTexpage(9u, 0u, 1u);
  const uint32_t tp15 = PackTexpage(10u, 0u, 2u);

  // Gouraud textured quad (0x3C) 4bpp
  Gp0(b, 0x3C2080FFu); Gp0(b, PackXY(16, 16));  Gp0(b, PackUVPal(0, 0, static_cast<uint16_t>(pal4)));
  Gp0(b, 0x00FF8020u); Gp0(b, PackXY(148, 22)); Gp0(b, PackUVPal(63, 0, static_cast<uint16_t>(tp4)));
  Gp0(b, 0x0020FF80u); Gp0(b, PackXY(20, 118)); Gp0(b, PackUVPal(0, 63, 0));
  Gp0(b, 0x00FFFFFFu); Gp0(b, PackXY(144, 114)); Gp0(b, PackUVPal(63, 63, 0));

  // Gouraud textured quad (0x3C) 8bpp overbright >128 modulation
  Gp0(b, 0x3CE0E040u); Gp0(b, PackXY(164, 18)); Gp0(b, PackUVPal(0, 0, static_cast<uint16_t>(pal8)));
  Gp0(b, 0x0040E0E0u); Gp0(b, PackXY(302, 16)); Gp0(b, PackUVPal(63, 0, static_cast<uint16_t>(tp8)));
  Gp0(b, 0x00E040E0u); Gp0(b, PackXY(168, 116)); Gp0(b, PackUVPal(0, 63, 0));
  Gp0(b, 0x00F8F8F8u); Gp0(b, PackXY(300, 120)); Gp0(b, PackUVPal(63, 63, 0));

  // Gouraud textured semi-transparent quad (0x3E) 15bpp ABR=1
  const uint32_t tp15_abr1 = PackTexpage(10u, 0u, 2u, 1u);
  Gp0(b, 0x3EA040FFu); Gp0(b, PackXY(30, 130)); Gp0(b, PackUVPal(0, 0, 0));
  Gp0(b, 0x00FFA040u); Gp0(b, PackXY(290, 130)); Gp0(b, PackUVPal(63, 0, static_cast<uint16_t>(tp15_abr1)));
  Gp0(b, 0x0040FFA0u); Gp0(b, PackXY(40, 224)); Gp0(b, PackUVPal(0, 63, 0));
  Gp0(b, 0x00C0C0C0u); Gp0(b, PackXY(280, 224)); Gp0(b, PackUVPal(63, 63, 0));
  (void)tp15;
}

// Emit GTE 3D perspective projection of a grid of quads & rotated cube vertices using real MIPS + GTE!
// With own_areas each quad has a drawing area of its own, and the nearest one comes first: the depth starts anew for each.
void EmitGte3DScene(BiosBuilder& b, bool own_areas = false) {
  EmitScenePrologue(b, 0x101824u);
  UploadTexturesAndPalettes(b);

  // Set GTE control registers: rotation matrix (slight pitch + yaw), translation (0, 20, 650), OFX/OFY=(160,120), H=240
  auto SetCtrl = [&](uint32_t reg, uint32_t val) {
    b.Li32(T0, val);
    b.Ctc2(T0, reg);
  };
  SetCtrl(0u, 0x03200E00u);  // R12=0x0320, R11=0x0E00 (~0.875)
  SetCtrl(1u, 0xFD400000u);  // R21=0, R13=-0x02C0
  SetCtrl(2u, 0x01800D00u);  // R23=0x0180, R22=0x0D00
  SetCtrl(3u, 0xFB000400u);  // R32=0x0400, R31=-0x0500
  SetCtrl(4u, 0x00000E80u);  // R33=0x0E80
  SetCtrl(5u, 0u);           // TRX
  SetCtrl(6u, 12u);          // TRY
  SetCtrl(7u, 520u);         // TRZ
  SetCtrl(24u, 160u << 16);  // OFX
  SetCtrl(25u, 120u << 16);  // OFY
  SetCtrl(26u, 220u);        // H
  SetCtrl(27u, 0u);          // DQA
  SetCtrl(28u, 0x01000000u); // DQB
  b.Nop();

  // Base RAM workspace for vertices -> 4 receding quads forming a perspective floor + 3D prism
  struct Vtx3D { int16_t x, y, z; uint32_t col; uint8_t u, v; };
  struct Quad3D { Vtx3D v[4]; uint32_t tex; };
  const uint32_t pal4 = PackClut(0u, 256u);
  const uint32_t tp4 = PackTexpage(8u, 0u, 0u);
  Quad3D quads[] = {
    // Paint strictly back-to-front (far floor, near floor, back wall, side wall) so 1x painter order matches Z-buffer!
    {{{-180,  70, -240, 0xFF8040u, 0, 0}, {  0,  70, -240, 0x40FF80u, 63, 0},
      {-180,  70,  280, 0x4080FFu, 0, 63}, {  0,  70,  280, 0xFFFFFFu, 63, 63}}, tp4},
    {{{   0,  70, -240, 0x40FF80u, 0, 0}, {180,  70, -240, 0xFF40FFu, 63, 0},
      {   0,  70,  280, 0xFFFFFFu, 0, 63}, {180,  70,  280, 0xFFFF40u, 63, 63}}, tp4},
    {{{-100, -90,  140, 0xFFE060u, 0, 0}, {100, -90,  140, 0x60FFE0u, 63, 0},
      {-100,  70,  140, 0x6080FFu, 0, 63}, {100,  70,  140, 0xFFFFFFu, 63, 63}}, tp4},
    {{{-100, -90, -100, 0xFF6080u, 0, 0}, {-100, -90,  140, 0xFFE060u, 63, 0},
      {-100,  70, -100, 0x8060FFu, 0, 63}, {-100,  70,  140, 0x6080FFu, 63, 63}}, tp4},
  };

  if (own_areas) std::reverse(std::begin(quads), std::end(quads));
  uint32_t ram_addr = 0x80020000u, area_right = 319u;
  for (const auto& q : quads) {
    if (own_areas) {
      EmitGpuWaitReady(b);
      Gp0(b, 0xE4000000u | (239u << 10) | area_right--);
    }
    // Store first 3 vertices into GTE V0, V1, V2 via RAM LWC2 (so PGXP-Mem/CPU tracks both RAM & GTE!)
    for (int i = 0; i < 3; i++) {
      b.SwImm32(ram_addr + static_cast<uint32_t>(i * 8), PackXY(q.v[i].x, q.v[i].y));
      b.SwImm32(ram_addr + static_cast<uint32_t>(i * 8 + 4), static_cast<uint16_t>(q.v[i].z));
    }
    b.Li32(S1, ram_addr);
    b.Lwc2(0u, 0, S1);  b.Lwc2(1u, 4, S1);
    b.Lwc2(2u, 8, S1);  b.Lwc2(3u, 12, S1);
    b.Lwc2(4u, 16, S1); b.Lwc2(5u, 20, S1);
    b.Nop();
    b.GteCmd(0x0280030u);  // RTPT (sf=1) -> populates SXY0..SXY2

    // Also project 4th vertex using RTPS on V0
    b.SwImm32(ram_addr + 24u, PackXY(q.v[3].x, q.v[3].y));
    b.SwImm32(ram_addr + 28u, static_cast<uint16_t>(q.v[3].z));
    b.Lwc2(0u, 24, S1);
    b.Lwc2(1u, 28, S1);
    b.Nop();
    b.GteCmd(0x0180001u);  // RTPS -> shifts FIFO: SXY0=v1, SXY1=v2, SXY2=v3; v0 read earlier!
    b.Nop();

    // Save v0..v3 screen coords into RAM via SWC2 BEFORE issuing RTPS (reload v0..v2 or read SXY0/1/2 twice!)
    // Actually: re-emit v0..v2 RTPT, read SXY0..SXY2 -> T1..T3, then RTPS v3 -> T4!
    b.Lwc2(0u, 0, S1);  b.Lwc2(1u, 4, S1);
    b.Lwc2(2u, 8, S1);  b.Lwc2(3u, 12, S1);
    b.Lwc2(4u, 16, S1); b.Lwc2(5u, 20, S1);
    b.Nop();
    b.GteCmd(0x0280030u);
    b.Nop();
    b.Swc2(12u, 32, S1);  // v0 SXY -> [S1+32]
    b.Swc2(13u, 36, S1);  // v1 SXY -> [S1+36]
    b.Swc2(14u, 40, S1);  // v2 SXY -> [S1+40]
    b.Lwc2(0u, 24, S1); b.Lwc2(1u, 28, S1);
    b.Nop();
    b.GteCmd(0x0180001u);
    b.Nop();
    b.Swc2(14u, 44, S1);  // v3 SXY -> [S1+44]

    // Submit GP0 Textured Gouraud Quad (0x3C) reading vertex XY directly from RAM (PGXP Memory tracks [S1+32..44]!)
    EmitGpuWaitReady(b);
    Gp0(b, 0x3C000000u | (q.v[0].col & 0xFFFFFFu));
    b.Lw(T0, 32, S1); b.Nop(); b.Sw(T0, 0, S0);
    Gp0(b, PackUVPal(q.v[0].u, q.v[0].v, static_cast<uint16_t>(pal4)));
    Gp0(b, q.v[1].col & 0xFFFFFFu);
    b.Lw(T0, 36, S1); b.Nop(); b.Sw(T0, 0, S0);
    Gp0(b, PackUVPal(q.v[1].u, q.v[1].v, static_cast<uint16_t>(q.tex)));
    Gp0(b, q.v[2].col & 0xFFFFFFu);
    b.Lw(T0, 40, S1); b.Nop(); b.Sw(T0, 0, S0);
    Gp0(b, PackUVPal(q.v[2].u, q.v[2].v, 0));
    Gp0(b, q.v[3].col & 0xFFFFFFu);
    b.Lw(T0, 44, S1); b.Nop(); b.Sw(T0, 0, S0);
    Gp0(b, PackUVPal(q.v[3].u, q.v[3].v, 0));

    ram_addr += 64u;
  }
  EmitGpuWaitReady(b);
  b.HaltLoop();
}

// Copies a VRAM area through GP0(C0) to RAM and from there to the display, so that what the game reads can be seen.
void EmitShowVramRead(BiosBuilder& b, int16_t x, int16_t y, int16_t w, int16_t h, int16_t to_x, int16_t to_y) {
  constexpr uint32_t BUFFER = 0xA0010000u;
  const uint32_t bytes = static_cast<uint32_t>(w) * static_cast<uint32_t>(h) * 2u;
  EmitGpuWaitReady(b);
  Gp0(b, 0xC0000000u); Gp0(b, PackXY(x, y)); Gp0(b, PackXY(w, h));
  b.Lw(T9, 4, S0);
  b.Lui(T8, 0x0800u);  // GPUSTAT bit 27: there is data to read
  b.And(T9, T9, T8);
  b.Beq(T9, ZERO, -4);
  b.Nop();
  b.Li32(T3, BUFFER);
  b.Li32(T4, BUFFER + bytes);
  b.Lw(T2, 0, S0);
  b.Nop();
  b.Sw(T2, 0, T3);
  b.Addiu(T3, T3, 4);
  b.Bne(T3, T4, -5);
  b.Nop();

  EmitGpuWaitReady(b);
  Gp0(b, 0xE6000000u);
  Gp0(b, 0xA0000000u); Gp0(b, PackXY(to_x, to_y)); Gp0(b, PackXY(w, h));
  b.Li32(T3, BUFFER);
  b.Lw(T2, 0, T3);
  b.Nop();
  b.Sw(T2, 0, S0);
  b.Addiu(T3, T3, 4);
  b.Bne(T3, T4, -5);
  b.Nop();
  EmitGpuWaitReady(b);
}

// Every pixel differs from its neighbours, so data that ends up a pixel away shows.
uint32_t GradientPixel(uint32_t px, uint32_t py, uint32_t seed, bool mask_checks) {
  const uint32_t color = ((px + seed) & 31u) | (((py + px * 3u) & 31u) << 5) | (((py * 5u + seed) & 31u) << 10);
  return color | ((mask_checks && (((px / 4u) + (py / 4u)) & 1u)) ? 0x8000u : 0u);
}

void EmitUploadGradient(BiosBuilder& b, int16_t x, int16_t y, uint32_t w, uint32_t h, uint32_t seed, bool mask_checks) {
  EmitGpuWaitReady(b);
  Gp0(b, 0xA0000000u); Gp0(b, PackXY(x, y));
  Gp0(b, PackXY(static_cast<int16_t>(w), static_cast<int16_t>(h)));
  const auto pixel = [&](uint32_t px, uint32_t py) { return GradientPixel(px, py, seed, mask_checks); };
  for (uint32_t i = 0; i < w * h; i += 2u)
    Gp0(b, pixel(i % w, i / w) | (pixel((i + 1u) % w, (i + 1u) / w) << 16));
  EmitGpuWaitReady(b);
}

void WriteTga(const std::string& path, uint32_t w, uint32_t h, const std::function<uint32_t(uint32_t, uint32_t)>& pixel, uint32_t scale,
              bool transparent_without_mask) {
  std::FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return;
  const uint32_t out_w = w * scale, out_h = h * scale;
  const uint8_t header[18] = {0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, static_cast<uint8_t>(out_w), static_cast<uint8_t>(out_w >> 8),
                              static_cast<uint8_t>(out_h), static_cast<uint8_t>(out_h >> 8), 32, 0x28};
  std::vector<uint8_t> bgra;
  bgra.reserve(static_cast<size_t>(out_w) * out_h * 4u);
  for (uint32_t i = 0; i < out_w * out_h; i++) {
    const uint32_t c = pixel((i % out_w) / scale, (i / out_w) / scale);
    const auto wide = [](uint32_t v) { return static_cast<uint8_t>(((v & 31u) << 3) | ((v & 31u) >> 2)); };
    bgra.insert(bgra.end(), {wide(c >> 10), wide(c >> 5), wide(c),
                             static_cast<uint8_t>((c != 0u && (!transparent_without_mask || (c & 0x8000u))) ? 255 : 0)});
  }
  std::fwrite(header, 1, sizeof(header), f);
  std::fwrite(bgra.data(), 1, bgra.size(), f);
  std::fclose(f);
}

// A texture pack picture for the gradient of one seed that shows the gradient of another, scaled up.
void WritePackPicture(const std::string& dir, uint32_t w, uint32_t h, uint32_t seed, bool mask, uint32_t to_seed, bool to_mask,
                      uint32_t scale) {
  std::vector<uint16_t> pixels;
  for (uint32_t i = 0; i < w * h; i++) pixels.push_back(static_cast<uint16_t>(GradientPixel(i % w, i / w, seed, mask)));
  const XXH128_hash_t hash = XXH3_128bits(pixels.data(), pixels.size() * 2u);
  char name[64];
  std::snprintf(name, sizeof(name), "/vram-write-%016llx%016llx.tga", static_cast<unsigned long long>(hash.high64),
                static_cast<unsigned long long>(hash.low64));
  WriteTga(dir + name, w, h, [&](uint32_t x, uint32_t y) { return GradientPixel(x, y, to_seed, to_mask); }, scale, true);
}

struct GpuScene {
  const char* name;
  int resolution_scale = 1;
  bool is_pgxp = false;
  double min_psnr_db = 25.0;
  double min_within1_pct = 96.0;
  std::function<void(BiosBuilder&)> build;
  // The same picture made another way, for what all renderers could get wrong alike. The software renderer without its thread
  // plays it. With a texture pack it uploads what the pack shows.
  std::function<void(BiosBuilder&)> reference = {};
  std::function<void(const std::string&)> write_pack = {};
  // for the hardware renderers
  std::vector<std::pair<std::string, std::string>> settings = {};
  uint32_t frames = 10;
  // Turns the pack off and on in the middle, which forgets all that was seen, and goes on from a state made before that.
  // Later the renderer has to make all its textures anew.
  bool state_with_pack = false;
  // As fast as a console, for what is read from the disk meanwhile: a phone plays a hundred frames before a picture is read.
  bool real_time = false;
  bool no_dual_source = false;
  uint32_t max_submits = 0;  // of Vulkan, in all frames together
  uint32_t max_draws = 0;
  bool same_with_depth = false;  // for the depth of PGXP: the picture is the one without it, to the bit
};

// Pictures of a pack instead of uploads, with mask checks around them, past the edge of VRAM, and drawn from.
void BuildPackScene(BiosBuilder& b, uint32_t first, bool first_mask, uint32_t second) {
  EmitScenePrologue(b, 0x281820u);
  // The oracle turns the pack on in the second frame.
  b.Li32(T3, 30000);
  b.Addiu(T3, T3, -1);
  b.Bne(T3, ZERO, -2);
  b.Nop();
  const auto rect = [&b](uint32_t color, int16_t x, int16_t y, int16_t w, int16_t h) {
    Gp0(b, 0x60000000u | color); Gp0(b, PackXY(x, y)); Gp0(b, PackXY(w, h));
  };
  EmitUploadGradient(b, 20, 20, 64, 64, first, first_mask);
  Gp0(b, 0xE6000002u);
  rect(0x40C0F0u, 28, 28, 64, 40);
  Gp0(b, 0xE6000000u);
  EmitUploadGradient(b, 120, 20, 64, 64, first, first_mask);  // while the depth buffer is in use
  EmitUploadGradient(b, 220, 20, 64, 64, second, false);
  Gp0(b, 0xE6000002u);
  rect(0xF08040u, 112, 36, 80, 24);
  rect(0x30E060u, 212, 36, 80, 24);
  Gp0(b, 0xE6000000u);
  EmitUploadGradient(b, 992, 480, 64, 64, first, first_mask);  // past both edges
  EmitGpuWaitReady(b);
  Gp0(b, 0x80000000u); Gp0(b, PackXY(992, 480)); Gp0(b, PackXY(20, 120)); Gp0(b, PackXY(32, 32));
  Gp0(b, 0x80000000u); Gp0(b, PackXY(0, 0)); Gp0(b, PackXY(60, 120)); Gp0(b, PackXY(32, 16));
  EmitUploadGradient(b, 640, 0, 64, 64, second, false);
  Gp0(b, 0xE1000400u | 10u | (2u << 7));  // 15 bit from there
  Gp0(b, 0x65808080u); Gp0(b, PackXY(120, 120)); Gp0(b, 0u); Gp0(b, PackXY(64, 64));
  b.HaltLoop();
}

// Pictures of a pack for texture pages: named after a part of the page or after the upload it came from. Without the pack it is
// made with what the pack shows.
struct PagePicture {
  int16_t x, y;                  // where the gradient is uploaded
  uint32_t w, h;                 // in 16 bit words
  uint32_t seed, shown_seed;
  bool by_upload;
};
constexpr PagePicture kPagePictures[] = {
  {640, 0, 64, 64, 3, 17, true},
  {640, 64, 64, 64, 5, 30, false},
  {672, 128, 64, 64, 7, 40, true},   // begins to the left of the page it is drawn from
  {768, 192, 64, 64, 11, 50, true},  // and two with the same content, one over the other
  {768, 192, 32, 32, 11, 59, true},
};
// With 4 bits: indices from 2 to 13, and colours at (0, 256 + i). The names have a part of the palette, or all of it.
uint32_t PageIndex(uint32_t x, uint32_t y, uint32_t which) { return 2u + (x / 2u + y / 3u + which * 5u) % 12u; }
uint32_t PageColour(uint32_t index, uint32_t which, bool shown) { return 0x0421u + index * (shown ? 0x0842u : 0x0403u) + which * 0x1003u; }

void BuildPagePackScene(BiosBuilder& b, bool shown) {
  EmitScenePrologue(b, 0x281820u);
  b.Li32(T3, 60000);  // the oracle turns the pack on in the second frame
  b.Addiu(T3, T3, -1);
  b.Bne(T3, ZERO, -2);
  b.Nop();
  for (const PagePicture& p : kPagePictures) EmitUploadGradient(b, p.x, p.y, p.w, p.h, shown ? p.shown_seed : p.seed, false);
  for (uint32_t which = 0; which < 3u; which++) {
    EmitGpuWaitReady(b);
    Gp0(b, 0xA0000000u); Gp0(b, PackXY(static_cast<int16_t>(512 + which * 16), 0)); Gp0(b, PackXY(16, 64));
    for (uint32_t i = 0; i < 16u * 64u; i += 2u) {
      uint32_t word = 0;
      for (uint32_t n = 0; n < 8u; n++) word |= PageIndex((i % 16u) * 4u + n, i / 16u, which) << (n * 4u);
      Gp0(b, word);
    }
    EmitGpuWaitReady(b);
    Gp0(b, 0xA0000000u); Gp0(b, PackXY(0, static_cast<int16_t>(256 + which))); Gp0(b, PackXY(16, 1));
    for (uint32_t i = 0; i < 16u; i += 2u) Gp0(b, PageColour(i, which, shown) | (PageColour(i + 1u, which, shown) << 16));
  }
  // Many small uploads elsewhere.
  for (uint32_t i = 0; i < 400u; i++) {
    if (i % 8u == 0u) EmitGpuWaitReady(b);
    Gp0(b, 0xA0000000u); Gp0(b, PackXY(static_cast<int16_t>(320 + (i % 32u) * 4u), static_cast<int16_t>(300 + i / 32u)));
    Gp0(b, PackXY(2, 1)); Gp0(b, i);
  }
  // Drawn over and over: the pictures of the pack are read from the disk meanwhile.
  const uint32_t again = b.CurrentAddr();
  const auto draw = [&b](uint32_t page, uint32_t clut, uint32_t u, uint32_t v, int16_t x, int16_t y, int16_t w) {
    Gp0(b, 0xE1000400u | page);
    Gp0(b, 0x65808080u); Gp0(b, PackXY(x, y)); Gp0(b, (clut << 16) | (v << 8) | u); Gp0(b, PackXY(w, 64));
  };
  EmitGpuWaitReady(b);
  draw(PackTexpage(10, 0, 2), 0, 0, 0, 20, 20, 64);
  draw(PackTexpage(10, 0, 2), 0, 0, 64, 90, 20, 64);
  draw(PackTexpage(11, 0, 2), 0, 0, 128, 160, 20, 32);
  draw(PackTexpage(11, 0, 2), 0, 64, 192, 230, 20, 64);
  EmitGpuWaitReady(b);
  for (uint32_t which = 0; which < 3u; which++)
    draw(PackTexpage(8, 0, 0), (256u + which) << 6, which * 64u, 0, static_cast<int16_t>(20 + which * 70), 120, 64);
  b.Li32(T3, 20000);
  b.Addiu(T3, T3, -1);
  b.Bne(T3, ZERO, -2);
  b.Nop();
  b.J(again);
  b.Nop();
}

void WritePagePack(const std::string& dir) {
  char name[128];
  constexpr uint32_t kScale = 12;  // large enough to take a while to read
  for (const PagePicture& p : kPagePictures) {
    std::vector<uint16_t> words;
    for (uint32_t i = 0; i < p.w * p.h; i++) words.push_back(static_cast<uint16_t>(GradientPixel(i % p.w, i / p.w, p.seed, false)));
    // A page of 15 bit colour begins at x = 640 for the one that is named after it.
    std::snprintf(name, sizeof(name), "/%s-C16-%016llx-%ux%u-%u-%u-%ux%u.tga", p.by_upload ? "texupload" : "texpage",
                  static_cast<unsigned long long>(XXH3_64bits(words.data(), words.size() * 2u)), p.w, p.h, 0u,
                  p.by_upload ? 0u : static_cast<uint32_t>(p.y), p.w, p.h);
    WriteTga(dir + name, p.w, p.h, [&p](uint32_t x, uint32_t y) { return GradientPixel(x, y, p.shown_seed, false); }, kScale, false);
  }
  for (uint32_t which = 0; which < 3u; which++) {
    std::vector<uint16_t> words, palette;
    for (uint32_t i = 0; i < 16u * 64u; i++) {
      uint32_t word = 0;
      for (uint32_t n = 0; n < 4u; n++) word |= PageIndex((i % 16u) * 4u + n, i / 16u, which) << (n * 4u);
      words.push_back(static_cast<uint16_t>(word));
    }
    for (uint32_t i = 0; i < 16u; i++) palette.push_back(static_cast<uint16_t>(PageColour(i, which, false)));
    // The whole palette, the entries from 2 to 13, and as many entries but from the first one, as older packs have it.
    const uint32_t min = which == 0 ? 0u : 2u, max = which == 0 ? 15u : 13u, first = which == 1 ? 2u : 0u;
    std::snprintf(name, sizeof(name), "/texpage-P4-%016llx-%016llx-16x64-%u-0-64x64-P%u-%u.tga",
                  static_cast<unsigned long long>(XXH3_64bits(words.data(), words.size() * 2u)),
                  static_cast<unsigned long long>(XXH3_64bits(palette.data() + first, (max - min + 1u) * 2u)), which * 64u, min, max);
    WriteTga(dir + name, 64, 64, [which](uint32_t x, uint32_t y) { return PageColour(PageIndex(x, y, which), which, true); }, kScale, false);
  }
}

// A pack with four pixels in a row for each texel, all of them different from the ones beside them. At a higher resolution they
// have to be on the screen, not only one of them for each texel.
constexpr uint32_t kDetailScale = 4, kDetailSize = 64;
enum : uint32_t { kDetail4Bit, kDetail8Bit, kDetail16Bit, kNumDetails };

// Red in the lowest byte. The second texture is made for semitransparent primitives: every other of its texels has no full alpha,
// which stands for the mask bit.
uint32_t DetailPixel(uint32_t which, uint32_t x, uint32_t y) {
  const uint32_t tx = x / kDetailScale, ty = y / kDetailScale;
  if ((tx + ty) % 5u == 0u && (x & 2u) != 0u && (y & 2u) == 0u) return 0u;  // a hole in a part of a texel
  const uint32_t r = ((x & 2u) ? 200u : 60u) + (x & 1u) * 30u, g = ((y & 2u) ? 180u : 40u) + (y & 1u) * 30u;
  return r | (g << 8) | (((tx * 7u + ty * 13u + which * 50u) & 0xFFu) << 16) | ((which == kDetail8Bit && (tx & 1u) ? 128u : 255u) << 24);
}

// The words of the textures in VRAM and of their palettes.
uint16_t DetailWord(uint32_t which, uint32_t x, uint32_t y) {
  uint32_t word = 0;
  if (which == kDetail4Bit)
    for (uint32_t n = 0; n < 4u; n++) word |= PageIndex(x * 4u + n, y, 1) << (n * 4u);
  else if (which == kDetail8Bit)
    for (uint32_t n = 0; n < 2u; n++) word |= ((x * 2u + n + y * 3u) & 0xFFu) << (n * 8u);
  else
    word = GradientPixel(x, y, 7, false);
  return static_cast<uint16_t>(word);
}
uint16_t DetailPaletteWord(uint32_t which, uint32_t i) { return static_cast<uint16_t>(0x0421u + i * (which == kDetail4Bit ? 0x0403u : 0x0041u)); }
constexpr uint32_t kDetailWords[kNumDetails] = {16, 32, 64};
constexpr uint32_t kDetailPage[kNumDetails] = {8, 9, 10};

void EmitUploadWords(BiosBuilder& b, int16_t x, int16_t y, uint32_t w, uint32_t h, const std::function<uint32_t(uint32_t, uint32_t)>& word) {
  EmitGpuWaitReady(b);
  Gp0(b, 0xA0000000u); Gp0(b, PackXY(x, y)); Gp0(b, PackXY(static_cast<int16_t>(w), static_cast<int16_t>(h)));
  for (uint32_t i = 0; i < w * h; i += 2u) Gp0(b, word(i % w, i / w) | (word((i + 1u) % w, (i + 1u) / w) << 16));
  EmitGpuWaitReady(b);
}

void WriteTga32(const std::string& path, uint32_t w, uint32_t h, const std::function<uint32_t(uint32_t, uint32_t)>& pixel) {
  std::FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return;
  const uint8_t header[18] = {0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, static_cast<uint8_t>(w), static_cast<uint8_t>(w >> 8),
                              static_cast<uint8_t>(h), static_cast<uint8_t>(h >> 8), 32, 0x28};
  std::vector<uint32_t> bgra;
  for (uint32_t i = 0; i < w * h; i++) {
    const uint32_t c = pixel(i % w, i / w);
    bgra.push_back((c & 0xFF00FF00u) | ((c >> 16) & 0xFFu) | ((c & 0xFFu) << 16));
  }
  std::fwrite(header, 1, sizeof(header), f);
  std::fwrite(bgra.data(), 4, bgra.size(), f);
  std::fclose(f);
}

void WriteDetailPack(const std::string& dir) {
  for (uint32_t which = 0; which < kNumDetails; which++) {
    std::vector<uint16_t> words, palette;
    for (uint32_t i = 0; i < kDetailWords[which] * kDetailSize; i++) words.push_back(DetailWord(which, i % kDetailWords[which], i / kDetailWords[which]));
    for (uint32_t i = 0; i < (which == kDetail4Bit ? 16u : 256u); i++) palette.push_back(DetailPaletteWord(which, i));
    const auto hash = static_cast<unsigned long long>(XXH3_64bits(words.data(), words.size() * 2u));
    const auto palette_hash = static_cast<unsigned long long>(XXH3_64bits(palette.data(), palette.size() * 2u));
    char name[128];
    if (which == kDetail16Bit)
      std::snprintf(name, sizeof(name), "/texupload-C16-%016llx-64x64-0-0-64x64.tga", hash);
    else
      std::snprintf(name, sizeof(name), "/texpage-%s-%016llx-%016llx-%ux64-0-0-64x64-P0-%u.tga", which == kDetail4Bit ? "P4" : "STP8", hash,
                    palette_hash, kDetailWords[which], which == kDetail4Bit ? 15u : 255u);
    WriteTga32(dir + name, kDetailSize * kDetailScale, kDetailSize * kDetailScale,
               [which](uint32_t x, uint32_t y) { return DetailPixel(which, x, y); });

    // A damaged file for a part of the same texture: the page is shown without that picture, with all the others.
    if (which == kDetail4Bit) {
      std::vector<uint16_t> part;
      for (uint32_t i = 0; i < 8u * 32u; i++) part.push_back(DetailWord(which, i % 8u, i / 8u));
      std::snprintf(name, sizeof(name), "/texpage-P4-%016llx-%016llx%s",
                    static_cast<unsigned long long>(XXH3_64bits(part.data(), part.size() * 2u)), palette_hash, kDamagedPicture);
      if (std::FILE* f = std::fopen((dir + name).c_str(), "wb")) {
        std::fputs("not a picture", f);
        std::fclose(f);
      }
    }
  }
}

struct DetailDraw {
  uint32_t which;
  int16_t x, y, w, h;
  bool window;  // the lower right quarter of the texture, over and over
  bool copy;    // from where the game has moved the texture to
};
constexpr DetailDraw kDetailDraws[] = {
  {kDetail4Bit, 20, 20, 64, 64, false, false}, {kDetail8Bit, 90, 20, 64, 64, false, false}, {kDetail16Bit, 160, 20, 64, 64, false, false},
  {kDetail4Bit, 20, 90, 64, 64, true, false}, {kDetail16Bit, 100, 90, 128, 64, false, false},
  {kDetail4Bit, 20, 160, 64, 64, false, true}, {kDetail16Bit, 90, 160, 64, 64, false, true},
};
constexpr uint32_t kDetailCopies[kNumDetails] = {3, 0, 2};  // so many pages to the right
constexpr int16_t kMarkerAt = 8;  // a white square that tells where VRAM begins in the picture

void BuildDetailScene(BiosBuilder& b) {
  EmitScenePrologue(b, 0x281820u);
  b.Li32(T3, 60000);  // the oracle turns the pack on in the second frame
  b.Addiu(T3, T3, -1);
  b.Bne(T3, ZERO, -2);
  b.Nop();
  for (uint32_t which = 0; which < kNumDetails; which++) {
    EmitUploadWords(b, static_cast<int16_t>(kDetailPage[which] * 64u), 0, kDetailWords[which], kDetailSize,
                    [which](uint32_t x, uint32_t y) { return DetailWord(which, x, y); });
    if (which != kDetail16Bit)
      EmitUploadWords(b, 0, static_cast<int16_t>(256 + which), which == kDetail4Bit ? 16u : 256u, 1,
                      [which](uint32_t x, uint32_t) { return DetailPaletteWord(which, x); });
  }
  for (const uint32_t which : {kDetail4Bit, kDetail16Bit}) {
    EmitGpuWaitReady(b);
    Gp0(b, 0x80000000u); Gp0(b, PackXY(static_cast<int16_t>(kDetailPage[which] * 64u), 0));
    Gp0(b, PackXY(static_cast<int16_t>((kDetailPage[which] + kDetailCopies[which]) * 64u), 0));
    Gp0(b, PackXY(static_cast<int16_t>(kDetailWords[which]), static_cast<int16_t>(kDetailSize)));
  }
  const uint32_t again = b.CurrentAddr();
  EmitGpuWaitReady(b);
  Gp0(b, 0x02281820u); Gp0(b, PackXY(0, 0)); Gp0(b, PackXY(320, 240));
  Gp0(b, 0x60FFFFFFu); Gp0(b, PackXY(kMarkerAt, kMarkerAt)); Gp0(b, PackXY(4, 4));
  for (const DetailDraw& d : kDetailDraws) {
    EmitGpuWaitReady(b);
    const uint32_t texpage = PackTexpage(static_cast<uint16_t>(kDetailPage[d.which] + (d.copy ? kDetailCopies[d.which] : 0u)), 0, static_cast<uint16_t>(d.which), 1), clut = (256u + d.which) << 6;
    const uint32_t blend = d.which == kDetail8Bit ? 0x02000000u : 0u;
    Gp0(b, 0xE1000400u | texpage);
    Gp0(b, 0xE2000000u | (d.window ? 0x1Cu | (0x1Cu << 5) | (4u << 10) | (4u << 15) : 0u));
    if (d.w == static_cast<int16_t>(kDetailSize)) {
      Gp0(b, 0x65808080u | blend); Gp0(b, PackXY(d.x, d.y)); Gp0(b, clut << 16); Gp0(b, PackXY(d.w, d.h));
    } else {
      Gp0(b, 0x2D808080u | blend);
      Gp0(b, PackXY(d.x, d.y)); Gp0(b, clut << 16);
      Gp0(b, PackXY(static_cast<int16_t>(d.x + d.w), d.y)); Gp0(b, (texpage << 16) | kDetailSize);
      Gp0(b, PackXY(d.x, static_cast<int16_t>(d.y + d.h))); Gp0(b, kDetailSize << 8);
      Gp0(b, PackXY(static_cast<int16_t>(d.x + d.w), static_cast<int16_t>(d.y + d.h))); Gp0(b, (kDetailSize << 8) | kDetailSize);
    }
  }
  b.Li32(T3, 20000);
  b.Addiu(T3, T3, -1);
  b.Bne(T3, ZERO, -2);
  b.Nop();
  b.J(again);
  b.Nop();
}

// Where VRAM begins in the picture. False without the marker.
bool FindMarker(const RgbImage& p, uint32_t scale, uint32_t* left, uint32_t* top) {
  for (size_t i = 0; i < p.rgb.size(); i += 3u) {
    if (p.rgb[i] < 248u || p.rgb[i + 1u] < 248u || p.rgb[i + 2u] < 248u) continue;
    const uint32_t x = static_cast<uint32_t>(i / 3u) % p.width, y = static_cast<uint32_t>(i / 3u) / p.width, at = kMarkerAt * scale;
    if (x < at || y < at) return false;
    *left = x - at;
    *top = y - at;
    return true;
  }
  return false;
}

// Counts the pixels that aren't made of the ones of the pack: with a resolution below its scale of the mean of those they cover.
uint32_t CountWrongDetail(const RgbImage& p, uint32_t scale, const DetailDraw& d, uint32_t left, uint32_t top) {
  const uint32_t page_scale = std::min(scale, kDetailScale);
  const uint8_t* background = &p.rgb[((top + 4u * scale) * p.width + left + 4u * scale) * 3u];
  uint32_t wrong = 0;
  for (uint32_t y = 0; y < d.h * scale; y++) {
    for (uint32_t x = 0; x < d.w * scale; x++) {
      const auto texel = [&](uint32_t at, uint32_t size) {
        // At 1x a pixel shows the texel of its corner, rounded as a console does it.
        uint32_t t = scale == 1u ? (at * kDetailSize * 2u / size + 1u) / 2u :
                                   static_cast<uint32_t>((at + 0.5) * kDetailSize * page_scale / (size * scale));
        if (d.window) t = t % (32u * page_scale) + 32u * page_scale;
        return t;
      };
      const uint32_t tx = texel(x, d.w), ty = texel(y, d.h);
      if (tx >= kDetailSize * page_scale) continue;  // rounded to what is beside the texture
      const uint32_t x0 = tx * kDetailScale / page_scale, x1 = ((tx + 1u) * kDetailScale + page_scale - 1u) / page_scale;
      const uint32_t y0 = ty * kDetailScale / page_scale, y1 = ((ty + 1u) * kDetailScale + page_scale - 1u) / page_scale;
      uint32_t sum[4] = {}, seen = 0;
      for (uint32_t sy = y0; sy < y1; sy++) {
        for (uint32_t sx = x0; sx < x1; sx++) {
          const uint32_t c = DetailPixel(d.which, sx, sy);
          if (c == 0u) continue;
          seen++;
          for (uint32_t i = 0; i < 4u; i++) sum[i] += (c >> (i * 8u)) & 0xFFu;
        }
      }
      const uint8_t* got = &p.rgb[((top + (d.y * scale + y)) * p.width + left + d.x * scale + x) * 3u];
      const bool visible = seen * 2u >= (x1 - x0) * (y1 - y0), blended = visible && sum[3] < 243u * seen;
      for (uint32_t i = 0; i < 3u; i++) {
        double want = visible ? static_cast<double>(sum[i]) / seen : background[i];
        if (blended) want = std::min(255.0, want + background[i]);
        if (std::abs(want - got[i]) > 2.0) {
          wrong++;
          break;
        }
      }
    }
  }
  return wrong;
}

// A texture that is another one every few frames: with a picture in the pack, with another picture, and without any. The square
// beside it has the color of the one that is there now, and no frame may show another.
enum : uint32_t { kChangeRed, kChangeGreen, kChangeBlue };
constexpr uint32_t kChangeOrder[] = {kChangeRed, kChangeBlue, kChangeGreen, kChangeBlue, kChangeRed, kChangeGreen};
uint16_t ChangeWord(uint32_t color, uint32_t x, uint32_t y) {
  uint32_t word = 0;
  for (uint32_t n = 0; n < 4u; n++) word |= PageIndex(x * 4u + n, y, color) << (n * 4u);
  return static_cast<uint16_t>(word);
}
uint16_t ChangePaletteWord(uint32_t color, uint32_t i) { return static_cast<uint16_t>((14u + i) << (color * 5u)); }

void BuildChangesScene(BiosBuilder& b) {
  EmitScenePrologue(b, 0x000000u);
  b.Li32(S1, 0xBF801070u);
  const uint32_t again = b.CurrentAddr();
  const auto wait_vblank = [&b] {
    b.Sw(ZERO, 0, S1);
    b.Lw(T1, 0, S1);
    b.Nop();
    b.Andi(T1, T1, 1u);
    b.Beq(T1, ZERO, -4);
    b.Nop();
  };
  for (const uint32_t color : kChangeOrder) {
    wait_vblank();
    EmitUploadWords(b, 512, 0, 16, 64, [color](uint32_t x, uint32_t y) { return ChangeWord(color, x, y); });
    EmitUploadWords(b, 0, 256, 16, 1, [color](uint32_t x, uint32_t) { return ChangePaletteWord(color, x); });
    Gp0(b, 0x60FFFFFFu); Gp0(b, PackXY(kMarkerAt, kMarkerAt)); Gp0(b, PackXY(4, 4));
    Gp0(b, 0x60000000u | (0xF8u << (color * 8u))); Gp0(b, PackXY(120, 20)); Gp0(b, PackXY(16, 16));
    Gp0(b, 0xE1000400u | PackTexpage(8, 0, 0));
    Gp0(b, 0x65808080u); Gp0(b, PackXY(20, 20)); Gp0(b, 0x40000000u); Gp0(b, PackXY(64, 64));
    for (uint32_t i = 0; i < 3u; i++) {
      wait_vblank();
      Gp0(b, 0x65808080u); Gp0(b, PackXY(20, 20)); Gp0(b, 0x40000000u); Gp0(b, PackXY(64, 64));
    }
  }
  b.J(again);
  b.Nop();
}

// The pictures have the color of the texture too, and some of the next one, by which they are known.
void WriteChangesPack(const std::string& dir) {
  for (const uint32_t color : {kChangeRed, kChangeBlue}) {
    std::vector<uint16_t> words, palette;
    for (uint32_t i = 0; i < 16u * 64u; i++) words.push_back(ChangeWord(color, i % 16u, i / 16u));
    for (uint32_t i = 0; i < 16u; i++) palette.push_back(ChangePaletteWord(color, i));
    char name[128];
    std::snprintf(name, sizeof(name), "/texpage-P4-%016llx-%016llx-16x64-0-0-64x64-P0-15.tga",
                  static_cast<unsigned long long>(XXH3_64bits(words.data(), words.size() * 2u)),
                  static_cast<unsigned long long>(XXH3_64bits(palette.data(), palette.size() * 2u)));
    WriteTga32(dir + name, 256, 256, [color](uint32_t, uint32_t) { return 0xFF000000u | (200u << (color * 8u)) | (90u << ((color + 1u) % 3u * 8u)); });
  }
}

struct ChangesResult {
  uint32_t frames = 0, wrong = 0, from_pack = 0, could_be = 0;
};
ChangesResult CheckChanges(const std::vector<RgbImage>& frames, uint32_t scale) {
  ChangesResult r;
  for (size_t f = 4; f < frames.size(); f++) {
    const RgbImage& p = frames[f];
    uint32_t left = 0, top = 0;
    if (!FindMarker(p, scale, &left, &top)) continue;
    const auto pixel = [&](uint32_t x, uint32_t y) { return &p.rgb[((top + y) * p.width + left + x) * 3u]; };
    const uint8_t* flag = pixel(128u * scale, 28u * scale);
    const uint32_t color = flag[0] > 128u ? 0u : flag[1] > 128u ? 1u : 2u;
    bool same = true, from_pack = true;
    for (uint32_t y = 0; y < 64u * scale; y++) {
      for (uint32_t x = 0; x < 64u * scale; x++) {
        const uint8_t* c = pixel(20u * scale + x, 20u * scale + y);
        same &= c[color] >= 100u && c[(color + 2u) % 3u] < 16u;
        from_pack &= c[(color + 1u) % 3u] > 60u;
      }
    }
    r.frames++;
    r.wrong += !same;
    if (f >= frames.size() / 2u && color != kChangeGreen) {
      r.could_be++;
      r.from_pack += from_pack;
    }
  }
  return r;
}

// The left side is drawn once and has to outlive whatever is made anew, the right side is drawn in every vblank.
bool IsDrawnOnce(int x, int y) {
  return x < 160 || (x < 176 && y >= 60 && y < 160);
}

void BuildSettingsScene(BiosBuilder& b) {
  EmitScenePrologue(b, 0x181828u);
  UploadTexturesAndPalettes(b);
  const auto rect = [&b](uint32_t color, int16_t x, int16_t y, int16_t w, int16_t h) {
    Gp0(b, 0x60000000u | color); Gp0(b, PackXY(x, y)); Gp0(b, PackXY(w, h));
  };
  for (int16_t i = 0; i < 6; i++) rect(0x0830F8u * (i + 1u) & 0xF8F8F8u, 8 + i * 22, 8 + i * 30, 40, 56);
  EmitUploadGradient(b, 24, 170, 64, 48, 0x1234u, false);
  Gp0(b, 0xE6000001u);  // these pixels stay
  rect(0x30C060u, 150, 60, 24, 100);
  Gp0(b, 0xE6000000u);
  EmitGpuWaitReady(b);

  const uint32_t pal4 = PackClut(0u, 256u), pal8 = PackClut(0u, 258u);
  const uint32_t tp4 = PackTexpage(8u, 0u, 0u), tp8 = PackTexpage(9u, 0u, 1u);
  b.Li32(S1, 0xBF801070u);
  BiosBuilder::Label loop;
  b.Bind(loop);
  b.Sw(ZERO, 0, S1);
  b.Lw(T1, 0, S1);  // the vblank
  b.Nop();
  b.Andi(T1, T1, 1u);
  b.Beq(T1, ZERO, -4);
  b.Nop();
  EmitGpuWaitReady(b);
  const auto fill = [&b](int16_t x, int16_t y, int16_t w, int16_t h) {
    Gp0(b, 0x02402010u); Gp0(b, PackXY(x, y)); Gp0(b, PackXY(w, h));
  };
  fill(160, 0, 16, 60);
  fill(160, 160, 16, 80);
  fill(176, 0, 144, 240);
  Gp0(b, 0xE6000002u);
  Gp0(b, 0xE1000600u);
  Gp0(b, 0x38101010u); Gp0(b, PackXY(160, 8)); Gp0(b, 0x00E0F0F8u); Gp0(b, PackXY(312, 8));
  Gp0(b, 0x0020A040u); Gp0(b, PackXY(160, 232)); Gp0(b, 0x00F840C0u); Gp0(b, PackXY(312, 232));
  Gp0(b, 0xE6000000u);
  EmitGpuWaitReady(b);
  Gp0(b, 0x2D000000u);
  Gp0(b, PackXY(196, 20));  Gp0(b, PackUVPal(0, 0, static_cast<uint16_t>(pal4)));
  Gp0(b, PackXY(300, 28));  Gp0(b, PackUVPal(63, 0, static_cast<uint16_t>(tp4)));
  Gp0(b, PackXY(192, 100)); Gp0(b, PackUVPal(0, 63, 0));
  Gp0(b, PackXY(290, 116)); Gp0(b, PackUVPal(63, 63, 0));
  Gp0(b, 0x2CA0D0FFu);
  Gp0(b, PackXY(196, 120)); Gp0(b, PackUVPal(0, 0, static_cast<uint16_t>(pal8)));
  Gp0(b, PackXY(300, 128)); Gp0(b, PackUVPal(63, 0, static_cast<uint16_t>(tp8)));
  Gp0(b, PackXY(192, 200)); Gp0(b, PackUVPal(0, 63, 0));
  Gp0(b, PackXY(290, 220)); Gp0(b, PackUVPal(63, 63, 0));
  EmitGpuWaitReady(b);
  Gp0(b, 0xE1000400u);
  Gp0(b, 0x2A4060A0u);
  Gp0(b, PackXY(180, 70)); Gp0(b, PackXY(312, 64)); Gp0(b, PackXY(176, 160)); Gp0(b, PackXY(306, 172));
  b.Beq(ZERO, ZERO, loop);
  b.Nop();
}

struct SettingsChange {
  const char* name;
  std::vector<std::pair<std::string, std::string>> before, after;
};

// What was drawn once may keep the look from before, as far as 5 bits a color go. The rest is as with the settings from the start.
uint32_t CountWrongAfterChange(const RgbImage& before, const RgbImage& want, const RgbImage& got) {
  if (want.width != got.width || want.height != got.height || want.rgb.size() != got.rgb.size()) return UINT32_MAX;
  const unsigned scale = std::max(1u, got.height / 224u);
  const int left = (static_cast<int>(got.width / scale) - 320) / 2, top = (static_cast<int>(got.height / scale) - 240) / 2;
  const RgbImage& old = (before.width == got.width && before.height == got.height) ? before : want;
  uint32_t wrong = 0;
  for (unsigned y = 0; y < got.height; y++) {
    for (unsigned x = 0; x < got.width; x++) {
      const int nx = static_cast<int>(x / scale) - left, ny = static_cast<int>(y / scale) - top;
      const bool once = IsDrawnOnce(nx, ny);
      if (IsDrawnOnce(nx - 1, ny - 1) != once || IsDrawnOnce(nx + 1, ny + 1) != once) continue;  // smoothed edges
      const size_t at = (static_cast<size_t>(y) * got.width + x) * 3u;
      const auto differs = [&got, at](const RgbImage& expected, int limit) {
        for (size_t c = 0; c < 3u; c++) {
          if (std::abs(static_cast<int>(expected.rgb[at + c]) - static_cast<int>(got.rgb[at + c])) > limit) return true;
        }
        return false;
      };
      if (!differs(want, 0) || (once && !differs(old, 8))) continue;
      if (wrong++ == 0) {
        std::printf("first wrong pixel: %d,%d is %02X%02X%02X, was %02X%02X%02X, has to be %02X%02X%02X\n", nx, ny, got.rgb[at],
                    got.rgb[at + 1u], got.rgb[at + 2u], old.rgb[at], old.rgb[at + 1u], old.rgb[at + 2u], want.rgb[at],
                    want.rgb[at + 1u], want.rgb[at + 2u]);
      }
    }
  }
  return wrong;
}

std::vector<SettingsChange> BuildSettingsChanges() {
  return {
    {"settings_crop", {}, {{"ecr_Display_CropMode", "Overscan"}}},
    {"settings_crop_off", {{"ecr_Display_CropMode", "Borders"}}, {{"ecr_Display_CropMode", "None"}}},
    {"settings_aspect", {}, {{"ecr_Display_AspectRatio", "16:9"}}},
    {"settings_scale_up", {}, {{"ecr_GPU_ResolutionScale", "3"}}},
    {"settings_scale_down", {{"ecr_GPU_ResolutionScale", "3"}}, {{"ecr_GPU_ResolutionScale", "2"}}},
    {"settings_filter", {}, {{"ecr_GPU_TextureFilter", "BilinearBinAlpha"}}},
    {"settings_filter_off", {{"ecr_GPU_TextureFilter", "xBRBinAlpha"}}, {{"ecr_GPU_TextureFilter", "Nearest"}}},
    {"settings_true_color", {}, {{"ecr_GPU_TrueColor", "true"}}},
    {"settings_msaa", {}, {{"ecr_GPU_MSAA", "4"}}},
    {"settings_msaa_off", {{"ecr_GPU_MSAA", "4"}}, {{"ecr_GPU_MSAA", "1"}}},
    {"settings_downsample", {{"ecr_GPU_ResolutionScale", "2"}}, {{"ecr_GPU_DownsampleMode", "Box"}}},
    {"settings_adaptive", {{"ecr_GPU_ResolutionScale", "4"}}, {{"ecr_GPU_DownsampleMode", "Adaptive"}}},
    {"settings_pgxp", {}, {{"ecr_GPU_PGXPEnable", "true"}, {"ecr_GPU_PGXPDepthBuffer", "true"}}},
    {"settings_together", {{"ecr_GPU_ResolutionScale", "2"}, {"ecr_GPU_TextureFilter", "JINC2BinAlpha"}},
     {{"ecr_GPU_ResolutionScale", "4"}, {"ecr_GPU_TextureFilter", "Nearest"}, {"ecr_GPU_TrueColor", "true"},
      {"ecr_Display_CropMode", "Overscan"}}},
  };
}

std::vector<GpuScene> BuildScenes() {
  std::vector<GpuScene> scenes;

  // 1..7 Original core scenes
  scenes.push_back({"shaded_polys_dither_off", 1, false, 25.0, 96.0, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x201410u);
    Gp0(b, 0xE1000400u);
    Gp0(b, 0x2030D0FFu); Gp0(b, PackXY(20, 20)); Gp0(b, PackXY(130, 35)); Gp0(b, PackXY(55, 110));
    Gp0(b, 0x28FF7020u); Gp0(b, PackXY(150, 25)); Gp0(b, PackXY(280, 30)); Gp0(b, PackXY(165, 100)); Gp0(b, PackXY(295, 105));
    Gp0(b, 0x300000F8u); Gp0(b, PackXY(20, 125)); Gp0(b, 0x0000F800u); Gp0(b, PackXY(145, 130)); Gp0(b, 0x00F80000u); Gp0(b, PackXY(80, 225));
    Gp0(b, 0x38F8F810u); Gp0(b, PackXY(160, 120)); Gp0(b, 0x0010F8F8u); Gp0(b, PackXY(300, 125));
    Gp0(b, 0x00F810F8u); Gp0(b, PackXY(170, 225)); Gp0(b, 0x00F8F8F8u); Gp0(b, PackXY(305, 220));
    b.HaltLoop();
  }});

  scenes.push_back({"shaded_polys_dither_on", 1, false, 25.0, 96.0, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x101018u);
    Gp0(b, 0xE1000600u);
    Gp0(b, 0x38101010u); Gp0(b, PackXY(16, 16));
    Gp0(b, 0x00E0F0F8u); Gp0(b, PackXY(304, 16));
    Gp0(b, 0x0020A040u); Gp0(b, PackXY(16, 224));
    Gp0(b, 0x00F840C0u); Gp0(b, PackXY(304, 224));
    b.HaltLoop();
  }});

  scenes.push_back({"textured_clut_4_8_15", 1, false, 25.0, 96.0, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x141824u);
    UploadTexturesAndPalettes(b);
    const uint32_t pal4 = PackClut(0u, 256u);
    const uint32_t pal8 = PackClut(0u, 258u);
    const uint32_t tp4 = PackTexpage(8u, 0u, 0u);
    const uint32_t tp8 = PackTexpage(9u, 0u, 1u);
    const uint32_t tp15 = PackTexpage(10u, 0u, 2u);

    Gp0(b, 0x2D000000u);
    Gp0(b, PackXY(16, 20));  Gp0(b, PackUVPal(0, 0, static_cast<uint16_t>(pal4)));
    Gp0(b, PackXY(104, 20)); Gp0(b, PackUVPal(63, 0, static_cast<uint16_t>(tp4)));
    Gp0(b, PackXY(16, 108)); Gp0(b, PackUVPal(0, 63, 0));
    Gp0(b, PackXY(104, 108)); Gp0(b, PackUVPal(63, 63, 0));

    Gp0(b, 0x2CA0D0FFu);
    Gp0(b, PackXY(116, 20));  Gp0(b, PackUVPal(0, 0, static_cast<uint16_t>(pal8)));
    Gp0(b, PackXY(204, 20));  Gp0(b, PackUVPal(63, 0, static_cast<uint16_t>(tp8)));
    Gp0(b, PackXY(116, 108)); Gp0(b, PackUVPal(0, 63, 0));
    Gp0(b, PackXY(204, 108)); Gp0(b, PackUVPal(63, 63, 0));

    Gp0(b, 0x2D000000u);
    Gp0(b, PackXY(216, 20));  Gp0(b, PackUVPal(0, 0, 0));
    Gp0(b, PackXY(304, 20));  Gp0(b, PackUVPal(63, 0, static_cast<uint16_t>(tp15)));
    Gp0(b, PackXY(216, 108)); Gp0(b, PackUVPal(0, 63, 0));
    Gp0(b, PackXY(304, 108)); Gp0(b, PackUVPal(63, 63, 0));

    Gp0(b, 0xE2000000u | (0x1Du << 0) | (0x1Du << 5));
    Gp0(b, 0x2D000000u);
    Gp0(b, PackXY(40, 124));  Gp0(b, PackUVPal(0, 0, static_cast<uint16_t>(pal4)));
    Gp0(b, PackXY(280, 124)); Gp0(b, PackUVPal(127, 0, static_cast<uint16_t>(tp4)));
    Gp0(b, PackXY(40, 220));  Gp0(b, PackUVPal(0, 63, 0));
    Gp0(b, PackXY(280, 220)); Gp0(b, PackUVPal(127, 63, 0));
    b.HaltLoop();
  }});

  scenes.push_back({"semi_transparency_modes", 1, false, 25.0, 96.0, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x403020u);
    UploadTexturesAndPalettes(b);
    Gp0(b, 0x284080C0u); Gp0(b, PackXY(16, 16)); Gp0(b, PackXY(160, 16)); Gp0(b, PackXY(16, 224)); Gp0(b, PackXY(160, 224));
    Gp0(b, 0x28C06040u); Gp0(b, PackXY(160, 16)); Gp0(b, PackXY(304, 16)); Gp0(b, PackXY(160, 224)); Gp0(b, PackXY(304, 224));
    for (uint32_t abr = 0; abr < 4u; abr++) {
      Gp0(b, 0xE1000400u | (abr << 5));
      int16_t x0 = static_cast<int16_t>(24 + abr * 70);
      Gp0(b, 0x2A5090D0u);
      Gp0(b, PackXY(x0, 32)); Gp0(b, PackXY(x0 + 58, 32));
      Gp0(b, PackXY(x0, 120)); Gp0(b, PackXY(x0 + 58, 120));
    }
    const uint32_t tp15_abr0 = PackTexpage(10u, 0u, 2u, 0u);
    Gp0(b, 0x2F000000u);
    Gp0(b, PackXY(40, 136));  Gp0(b, PackUVPal(0, 0, 0));
    Gp0(b, PackXY(280, 136)); Gp0(b, PackUVPal(63, 0, static_cast<uint16_t>(tp15_abr0)));
    Gp0(b, PackXY(40, 212));  Gp0(b, PackUVPal(0, 63, 0));
    Gp0(b, PackXY(280, 212)); Gp0(b, PackUVPal(63, 63, 0));
    b.HaltLoop();
  }});

  scenes.push_back({"lines_sprites_rects", 1, false, 25.0, 96.0, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x181822u);
    UploadTexturesAndPalettes(b);
    const uint32_t pal4 = PackClut(0u, 256u);
    Gp0(b, 0xE1000400u | PackTexpage(8u, 0u, 0u));
    Gp0(b, 0x4040F0FFu); Gp0(b, PackXY(16, 20)); Gp0(b, PackXY(300, 48));
    Gp0(b, 0x580000F8u); Gp0(b, PackXY(20, 60));
    Gp0(b, 0x0000F800u); Gp0(b, PackXY(120, 32));
    Gp0(b, 0x00F80000u); Gp0(b, PackXY(220, 88));
    Gp0(b, 0x00F8F8F8u); Gp0(b, PackXY(300, 50));
    Gp0(b, 0x55555555u);
    Gp0(b, 0x6030C060u); Gp0(b, PackXY(24, 108)); Gp0(b, PackXY(72, 48));
    Gp0(b, 0x78C040F0u); Gp0(b, PackXY(112, 112));
    Gp0(b, 0x65000000u); Gp0(b, PackXY(150, 108)); Gp0(b, PackUVPal(0, 0, static_cast<uint16_t>(pal4))); Gp0(b, PackXY(64, 64));
    Gp0(b, 0x75000000u); Gp0(b, PackXY(230, 112)); Gp0(b, PackUVPal(0, 0, static_cast<uint16_t>(pal4)));
    Gp0(b, 0x7D000000u); Gp0(b, PackXY(256, 112)); Gp0(b, PackUVPal(8, 8, static_cast<uint16_t>(pal4)));
    b.HaltLoop();
  }});

  scenes.push_back({"vram_blits_mask_bit", 1, false, 25.0, 96.0, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x202020u);
    Gp0(b, 0x022060E0u); Gp0(b, PackXY(32, 32)); Gp0(b, PackXY(64, 48));
    Gp0(b, 0x02E0C030u); Gp0(b, PackXY(96, 32)); Gp0(b, PackXY(48, 48));
    EmitGpuWaitReady(b);
    Gp0(b, 0x80000000u); Gp0(b, PackXY(32, 32)); Gp0(b, PackXY(32, 110)); Gp0(b, PackXY(64, 48));
    EmitGpuWaitReady(b);
    Gp0(b, 0x80000000u); Gp0(b, PackXY(32, 32)); Gp0(b, PackXY(48, 40)); Gp0(b, PackXY(48, 36));
    Gp0(b, 0xE6000001u);
    Gp0(b, 0x6040E040u); Gp0(b, PackXY(176, 40)); Gp0(b, PackXY(96, 96));
    Gp0(b, 0xE6000002u);
    Gp0(b, 0x604040F0u); Gp0(b, PackXY(156, 80)); Gp0(b, PackXY(136, 96));
    Gp0(b, 0xE6000000u);
    b.HaltLoop();
  }});

  scenes.push_back({"clip_and_offset", 1, false, 25.0, 96.0, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x241818u);
    Gp0(b, 0xE3000000u | (32u << 10) | 48u);
    Gp0(b, 0xE4000000u | (207u << 10) | 271u);
    const uint32_t offX = static_cast<uint32_t>(-24) & 0x7FFu;
    const uint32_t offY = static_cast<uint32_t>(16) & 0x7FFu;
    Gp0(b, 0xE5000000u | (offY << 11) | offX);
    Gp0(b, 0x3800F0F0u); Gp0(b, PackXY(10, 0));
    Gp0(b, 0x00F000F0u); Gp0(b, PackXY(340, 0));
    Gp0(b, 0x00F0F000u); Gp0(b, PackXY(10, 230));
    Gp0(b, 0x00FFFFFFu); Gp0(b, PackXY(340, 230));
    Gp0(b, 0x60E05030u); Gp0(b, PackXY(240, 60)); Gp0(b, PackXY(80, 100));
    b.HaltLoop();
  }});

  // 8. Texture Window wrapping with non-zero offsets across 4bpp/8bpp/15bpp + UV flip
  scenes.push_back({"texture_window_wrapping", 1, false, 25.0, 95.0, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x101820u);
    UploadTexturesAndPalettes(b);
    const uint32_t pal4 = PackClut(0u, 256u);
    const uint32_t pal8 = PackClut(0u, 258u);
    const uint32_t tp4 = PackTexpage(8u, 0u, 0u);
    const uint32_t tp8 = PackTexpage(9u, 0u, 1u);
    const uint32_t tp15 = PackTexpage(10u, 0u, 2u);

    // 4bpp with 32x32 window starting at offset (16, 16): mask = ~(3<<3) -> encoded as 0x1C, off = (2,2)
    Gp0(b, 0xE2000000u | (0x1Cu << 0) | (0x1Cu << 5) | (2u << 10) | (2u << 15));
    Gp0(b, 0x2D000000u);
    Gp0(b, PackXY(12, 16));  Gp0(b, PackUVPal(0, 0, static_cast<uint16_t>(pal4)));
    Gp0(b, PackXY(148, 16)); Gp0(b, PackUVPal(127, 0, static_cast<uint16_t>(tp4)));
    Gp0(b, PackXY(12, 112)); Gp0(b, PackUVPal(0, 95, 0));
    Gp0(b, PackXY(148, 112)); Gp0(b, PackUVPal(127, 95, 0));

    // 8bpp mirrored UV + 16x16 window at offset (24, 8)
    Gp0(b, 0xE2000000u | (0x1Eu << 0) | (0x1Eu << 5) | (3u << 10) | (1u << 15));
    Gp0(b, 0x2D000000u);
    Gp0(b, PackXY(168, 16)); Gp0(b, PackUVPal(63, 63, static_cast<uint16_t>(pal8)));
    Gp0(b, PackXY(304, 16)); Gp0(b, PackUVPal(0, 63, static_cast<uint16_t>(tp8)));
    Gp0(b, PackXY(168, 112)); Gp0(b, PackUVPal(63, 0, 0));
    Gp0(b, PackXY(304, 112)); Gp0(b, PackUVPal(0, 0, 0));

    // 15bpp strip window (maskX=0x18=64px, maskY=0x1F=8px, off=(8,16))
    Gp0(b, 0xE2000000u | (0x18u << 0) | (0x1Fu << 5) | (1u << 10) | (2u << 15));
    Gp0(b, 0x2D000000u);
    Gp0(b, PackXY(20, 128));  Gp0(b, PackUVPal(0, 0, 0));
    Gp0(b, PackXY(300, 128)); Gp0(b, PackUVPal(191, 0, static_cast<uint16_t>(tp15)));
    Gp0(b, PackXY(20, 224));  Gp0(b, PackUVPal(0, 63, 0));
    Gp0(b, PackXY(300, 224)); Gp0(b, PackUVPal(191, 63, 0));
    b.HaltLoop();
  }});

  // 9. Gouraud-textured modulation (0x34 / 0x3C / 0x3E) with dither ON and overbright >128
  scenes.push_back({"textured_gouraud_modulation", 1, false, 24.5, 95.0, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x16161Eu);
    Gp0(b, 0xE1000600u);  // dither=1
    EmitDrawRichTextureScene(b);
    b.HaltLoop();
  }});

  // 10. Negative/offscreen coords, CW & CCW winding, needle tris, right/bottom edge clipping
  scenes.push_back({"polygon_winding_clip_edges", 1, false, 25.0, 96.0, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x182018u);
    // Partially offscreen top-left Gouraud quad
    Gp0(b, 0x38FF2020u); Gp0(b, PackXY(-40, -30));
    Gp0(b, 0x0020FF20u); Gp0(b, PackXY(150, -20));
    Gp0(b, 0x002020FFu); Gp0(b, PackXY(-30, 130));
    Gp0(b, 0x00FFFFFFu); Gp0(b, PackXY(140, 110));

    // Counter-clockwise vs clockwise triangles + bottom-right offscreen overflow
    Gp0(b, 0x30F0F020u); Gp0(b, PackXY(180, 30)); Gp0(b, 0x00F020F0u); Gp0(b, PackXY(350, 260)); Gp0(b, 0x0020F0F0u); Gp0(b, PackXY(360, 10));
    // Thin triangle + bowtie-ish non-planar quad
    Gp0(b, 0x20FF8080u); Gp0(b, PackXY(20, 150)); Gp0(b, PackXY(280, 154)); Gp0(b, PackXY(150, 162));
    Gp0(b, 0x2860C0FFu); Gp0(b, PackXY(30, 175)); Gp0(b, PackXY(160, 230)); Gp0(b, PackXY(160, 175)); Gp0(b, PackXY(30, 230));
    b.HaltLoop();
  }});

  // 11. Hi-res 512x240 display mode (horizontal resolution 512, 240p) + thin diagonal lines
  scenes.push_back({"hires_512x240_mode", 1, false, 24.0, 94.0, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x141428u, 0x08000002u, 512u, 240u);
    UploadTexturesAndPalettes(b);
    const uint32_t pal4 = PackClut(0u, 256u);
    const uint32_t tp4 = PackTexpage(8u, 0u, 0u);
    Gp0(b, 0x38FF4020u); Gp0(b, PackXY(20, 20)); Gp0(b, 0x0020FF40u); Gp0(b, PackXY(492, 24));
    Gp0(b, 0x004020FFu); Gp0(b, PackXY(30, 220)); Gp0(b, 0x00FFFFFFu); Gp0(b, PackXY(480, 215));
    Gp0(b, 0x2D000000u);
    Gp0(b, PackXY(160, 48)); Gp0(b, PackUVPal(0, 0, static_cast<uint16_t>(pal4)));
    Gp0(b, PackXY(352, 48)); Gp0(b, PackUVPal(63, 0, static_cast<uint16_t>(tp4)));
    Gp0(b, PackXY(160, 192)); Gp0(b, PackUVPal(0, 63, 0));
    Gp0(b, PackXY(352, 192)); Gp0(b, PackUVPal(63, 63, 0));
    Gp0(b, 0x40F8F8F8u); Gp0(b, PackXY(8, 12)); Gp0(b, PackXY(500, 228));
    b.HaltLoop();
  }});

  // 12. VRAM feedback: render -> VRAM-to-VRAM copy -> sample updated VRAM as texture
  scenes.push_back({"vram_feedback_copy_overlap", 1, false, 24.0, 95.0, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x201818u);
    // Draw colorful pattern into offscreen texpage area (512, 0) in 15-bit direct mode!
    Gp0(b, 0xE3000000u);
    Gp0(b, 0xE4000000u | (511u << 10) | 1023u);
    Gp0(b, 0x38FF0000u); Gp0(b, PackXY(512, 0));
    Gp0(b, 0x0000FF00u); Gp0(b, PackXY(576, 0));
    Gp0(b, 0x000000FFu); Gp0(b, PackXY(512, 64));
    Gp0(b, 0x00FFFF00u); Gp0(b, PackXY(576, 64));
    EmitGpuWaitReady(b);

    // Restore scissor to display (0..319, 0..239)
    Gp0(b, 0xE4000000u | (239u << 10) | 319u);

    // Sample rendered VRAM at (512, 0) as 15bpp texture (TP8, depth=2)
    const uint32_t tp_fb = PackTexpage(8u, 0u, 2u);
    Gp0(b, 0x2D000000u);
    Gp0(b, PackXY(20, 20));  Gp0(b, PackUVPal(0, 0, 0));
    Gp0(b, PackXY(148, 20)); Gp0(b, PackUVPal(63, 0, static_cast<uint16_t>(tp_fb)));
    Gp0(b, PackXY(20, 148)); Gp0(b, PackUVPal(0, 63, 0));
    Gp0(b, PackXY(148, 148)); Gp0(b, PackUVPal(63, 63, 0));

    // Self-copy that drawn display quad (20,20) -> (172, 68) using GP0(0x80)
    EmitGpuWaitReady(b);
    Gp0(b, 0x80000000u); Gp0(b, PackXY(20, 20)); Gp0(b, PackXY(172, 68)); Gp0(b, PackXY(128, 128));
    b.HaltLoop();
  }});

  // Uploads that respect the mask bit: a protected pixel stays, and uses up its data all the same.
  scenes.push_back({"masked_uploads", 1, false, 40.0, 99.5, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x102018u);
    EmitUploadGradient(b, 20, 20, 64, 64, 3, true);
    Gp0(b, 0xE6000002u);
    EmitUploadGradient(b, 20, 20, 64, 64, 17, false);
    Gp0(b, 0xE6000000u);
    EmitUploadGradient(b, 120, 20, 64, 64, 9, true);
    Gp0(b, 0xE6000003u);
    EmitUploadGradient(b, 104, 36, 96, 32, 21, false);
    Gp0(b, 0xE6000000u);
    b.HaltLoop();
  }});

  // Mask bits that arrive or go away with a copy, between draws that check them.
  scenes.push_back({"mask_checks_after_copies", 1, false, 40.0, 99.5, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x182028u);
    const auto rect = [&b](uint32_t color, int16_t x, int16_t y, int16_t w, int16_t h) {
      Gp0(b, 0x60000000u | color); Gp0(b, PackXY(x, y)); Gp0(b, PackXY(w, h));
    };
    const auto copy = [&b](int16_t x, int16_t y, int16_t to_x, int16_t to_y, int16_t w, int16_t h) {
      EmitGpuWaitReady(b);
      Gp0(b, 0x80000000u); Gp0(b, PackXY(x, y)); Gp0(b, PackXY(to_x, to_y)); Gp0(b, PackXY(w, h));
    };
    EmitUploadGradient(b, 640, 0, 64, 64, 3, true);    // with mask bits
    EmitUploadGradient(b, 704, 0, 64, 64, 9, false);   // without
    copy(640, 0, 20, 20, 64, 64);
    Gp0(b, 0xE6000002u);
    rect(0x40C0F0u, 24, 24, 56, 56);     // the first check, long after the copy
    Gp0(b, 0xE6000000u);
    copy(704, 0, 40, 40, 32, 32);        // takes mask bits away
    copy(640, 0, 104, 20, 64, 64);       // brings them
    Gp0(b, 0xE6000002u);
    rect(0xF08040u, 20, 20, 64, 64);
    rect(0x30E060u, 100, 28, 80, 40);
    Gp0(b, 0xE6000001u);
    rect(0x8040F0u, 200, 24, 40, 40);    // all of it protected from now on
    Gp0(b, 0xE6000000u);
    copy(200, 24, 200, 100, 40, 40);
    copy(704, 0, 210, 34, 16, 16);
    Gp0(b, 0xE6000003u);
    rect(0xF0F040u, 190, 16, 60, 60);
    rect(0x40F0F0u, 190, 92, 60, 60);
    Gp0(b, 0xE6000000u);
    EmitUploadGradient(b, 24, 104, 32, 32, 21, false);
    copy(190, 92, 30, 110, 40, 40);
    Gp0(b, 0xE6000002u);
    rect(0x2020F0u, 16, 96, 80, 72);
    EmitUploadGradient(b, 104, 100, 64, 64, 5, true);
    EmitUploadGradient(b, 112, 108, 48, 64, 31, false);
    Gp0(b, 0xE6000000u);
    b.HaltLoop();
  }});

  // Fills that go past the right and the bottom edge of VRAM go on at the left and the top.
  scenes.push_back({"fills_past_the_edge", 1, false, 40.0, 99.5, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x202028u);
    Gp0(b, 0x02000000u); Gp0(b, PackXY(960, 256)); Gp0(b, PackXY(64, 255));
    Gp0(b, 0x0240C0F0u); Gp0(b, PackXY(992, 64)); Gp0(b, PackXY(96, 48));
    Gp0(b, 0x02F08040u); Gp0(b, PackXY(128, 496)); Gp0(b, PackXY(64, 40));
    Gp0(b, 0x0240F080u); Gp0(b, PackXY(1008, 500)); Gp0(b, PackXY(48, 32));
    EmitShowVramRead(b, 960, 40, 64, 96, 80, 100);
    EmitShowVramRead(b, 128, 480, 64, 32, 160, 100);
    EmitShowVramRead(b, 984, 480, 40, 32, 240, 100);
    // Reads may come from the copy of VRAM in memory, so also show what the GPU has.
    const auto copy = [&b](int16_t x, int16_t y, int16_t to_x, int16_t to_y, int16_t w, int16_t h) {
      EmitGpuWaitReady(b);
      Gp0(b, 0x80000000u); Gp0(b, PackXY(x, y)); Gp0(b, PackXY(to_x, to_y)); Gp0(b, PackXY(w, h));
    };
    copy(960, 40, 80, 4, 64, 80);
    copy(128, 480, 160, 200, 64, 32);
    copy(984, 480, 240, 200, 40, 32);
    b.HaltLoop();
  }});

  // Twice and four times as large, also mirrored: each texel has to have as many pixels as the others.
  scenes.push_back({"enlarged_textures", 1, false, 45.0, 99.95, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x181028u);
    UploadTexturesAndPalettes(b);
    const uint32_t pal4 = PackClut(0u, 256u), tp4 = PackTexpage(8u, 0u, 0u), tp15 = PackTexpage(10u, 0u, 2u);
    const auto quad = [&b](int16_t x, int16_t y, int16_t w, int16_t h, uint8_t u0, uint8_t v0, uint8_t u1, uint8_t v1, uint32_t pal, uint32_t tp) {
      EmitGpuWaitReady(b);
      Gp0(b, 0x2D808080u);
      Gp0(b, PackXY(x, y)); Gp0(b, PackUVPal(u0, v0, static_cast<uint16_t>(pal)));
      Gp0(b, PackXY(static_cast<int16_t>(x + w), y)); Gp0(b, PackUVPal(u1, v0, static_cast<uint16_t>(tp)));
      Gp0(b, PackXY(x, static_cast<int16_t>(y + h))); Gp0(b, PackUVPal(u0, v1, 0));
      Gp0(b, PackXY(static_cast<int16_t>(x + w), static_cast<int16_t>(y + h))); Gp0(b, PackUVPal(u1, v1, 0));
    };
    quad(8, 8, 96, 96, 0, 0, 48, 48, pal4, tp4);
    quad(112, 8, 96, 96, 48, 48, 0, 0, pal4, tp4);
    quad(216, 8, 96, 96, 0, 0, 24, 24, 0, tp15);
    quad(8, 120, 128, 96, 0, 0, 64, 24, 0, tp15);
    quad(150, 120, 128, 96, 32, 0, 0, 48, 0, tp15);
    b.HaltLoop();
  }});

  // The same at the end of a page, where the coordinates are the least precise.
  scenes.push_back({"enlarged_textures_end", 1, false, 45.0, 99.95, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x181028u);
    EmitUploadGradient(b, 800, 160, 96, 96, 7, false);
    const uint32_t tp15 = PackTexpage(10u, 0u, 2u);
    const auto quad = [&b](int16_t x, int16_t y, uint8_t u0, uint8_t v0, uint8_t u1, uint8_t v1) {
      EmitGpuWaitReady(b);
      Gp0(b, 0x2D808080u);
      Gp0(b, PackXY(x, y)); Gp0(b, PackUVPal(u0, v0, 0));
      Gp0(b, PackXY(static_cast<int16_t>(x + 144), y)); Gp0(b, PackUVPal(u1, v0, static_cast<uint16_t>(tp15)));
      Gp0(b, PackXY(x, static_cast<int16_t>(y + 96))); Gp0(b, PackUVPal(u0, v1, 0));
      Gp0(b, PackXY(static_cast<int16_t>(x + 144), static_cast<int16_t>(y + 96))); Gp0(b, PackUVPal(u1, v1, 0));
    };
    quad(8, 8, 254, 254, 182, 206);
    quad(160, 8, 182, 206, 254, 254);
    quad(8, 120, 254, 206, 182, 254);
    quad(160, 120, 182, 254, 254, 206);
    b.HaltLoop();
  }});

  for (const int scale : {1, 2}) {
    scenes.push_back({scale == 1 ? "texture_pack_uploads" : "texture_pack_uploads_2x", scale, false, 40.0, 99.0,
                      [](BiosBuilder& b) { BuildPackScene(b, 3, false, 9); },
                      [](BiosBuilder& b) { BuildPackScene(b, 17, true, 26); },
                      [scale](const std::string& dir) {
                        WritePackPicture(dir, 64, 64, 3, false, 17, true, static_cast<uint32_t>(scale));
                        WritePackPicture(dir, 64, 64, 9, false, 26, false, static_cast<uint32_t>(scale));
                      }});
  }

  for (const bool with_state : {false, true}) {
    GpuScene pages{with_state ? "texture_pack_pages_state" : "texture_pack_pages", 1, false, 40.0, 99.0,
                   [](BiosBuilder& b) { BuildPagePackScene(b, false); }, [](BiosBuilder& b) { BuildPagePackScene(b, true); }, WritePagePack,
                   {{"ecr_TextureReplacements_PreloadTextures", "false"}}, 100, with_state, true};
    scenes.push_back(std::move(pages));
  }

  // What the game reads from VRAM after everything that can change it.
  scenes.push_back({"vram_reads", 1, false, 40.0, 99.5, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x181028u);
    EmitUploadGradient(b, 640, 0, 64, 64, 5, true);
    EmitShowVramRead(b, 640, 0, 64, 64, 16, 16);  // uploaded
    Gp0(b, 0x0240A0F8u); Gp0(b, PackXY(656, 16)); Gp0(b, PackXY(32, 24));
    EmitShowVramRead(b, 640, 0, 64, 64, 92, 16);  // filled in part
    Gp0(b, 0xE6000002u);
    EmitUploadGradient(b, 640, 0, 64, 64, 23, false);
    EmitShowVramRead(b, 640, 0, 64, 64, 168, 16);  // uploaded with the mask check
    Gp0(b, 0xE3000000u);
    Gp0(b, 0xE4000000u | (511u << 10) | 1023u);
    Gp0(b, 0x28F800F8u);
    Gp0(b, PackXY(648, 8)); Gp0(b, PackXY(688, 8)); Gp0(b, PackXY(648, 40)); Gp0(b, PackXY(688, 40));
    Gp0(b, 0xE4000000u | (239u << 10) | 319u);
    EmitShowVramRead(b, 640, 0, 64, 64, 244, 16);  // drawn to
    EmitUploadGradient(b, 640, 0, 64, 256, 11, false);
    EmitShowVramRead(b, 640, 0, 64, 64, 16, 96);  // drawn to, then all of the page uploaded
    EmitGpuWaitReady(b);
    Gp0(b, 0x80000000u); Gp0(b, PackXY(24, 24)); Gp0(b, PackXY(648, 16)); Gp0(b, PackXY(40, 32));
    EmitShowVramRead(b, 640, 0, 64, 64, 92, 96);  // copied to
    EmitShowVramRead(b, 640, 0, 64, 64, 168, 96);  // read again
    EmitShowVramRead(b, 632, 4, 66, 50, 244, 96);  // across pages, one of them never written
    b.HaltLoop();
  }});

  // A masked upload over all of a page that was drawn to: the read has parts of both.
  scenes.push_back({"vram_read_masked_page", 1, false, 40.0, 99.5, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x102028u);
    Gp0(b, 0xE6000001u);  // what is drawn gets the mask bit
    Gp0(b, 0xE4000000u | (511u << 10) | 1023u);
    Gp0(b, 0x2840C0F8u);
    Gp0(b, PackXY(648, 8)); Gp0(b, PackXY(688, 8)); Gp0(b, PackXY(648, 40)); Gp0(b, PackXY(688, 40));
    Gp0(b, 0xE4000000u | (239u << 10) | 319u);
    Gp0(b, 0xE6000002u);
    EmitUploadGradient(b, 640, 0, 64, 256, 13, false);
    EmitShowVramRead(b, 640, 0, 64, 64, 60, 40);
    b.HaltLoop();
  }});

  // Textures and palettes that were themselves drawn or copied, each from the one before.
  scenes.push_back({"render_to_texture_chain", 1, false, 40.0, 99.5, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x182810u);
    UploadTexturesAndPalettes(b);
    const auto quad = [&b](int16_t x, int16_t y, uint32_t page, uint16_t clut) {
      Gp0(b, 0x2D000000u);
      Gp0(b, PackXY(x, y)); Gp0(b, PackUVPal(0, 0, clut));
      Gp0(b, PackXY(x + 64, y)); Gp0(b, PackUVPal(64, 0, static_cast<uint16_t>(page)));
      Gp0(b, PackXY(x, y + 64)); Gp0(b, PackUVPal(0, 64, 0));
      Gp0(b, PackXY(x + 64, y + 64)); Gp0(b, PackUVPal(64, 64, 0));
    };
    const auto area = [&b](uint32_t right, uint32_t bottom) { Gp0(b, 0xE4000000u | (bottom << 10) | right); };
    const uint32_t clut = PackClut(0u, 256u), copied_clut = PackClut(0u, 300u);
    const uint32_t tp4 = PackTexpage(8u, 0u, 0u), tp15 = PackTexpage(10u, 0u, 2u);

    area(1023, 511);
    Gp0(b, 0x28F04020u);  // drawn, not flushed before it is a texture
    Gp0(b, PackXY(768, 0)); Gp0(b, PackXY(800, 0)); Gp0(b, PackXY(768, 32)); Gp0(b, PackXY(800, 32));
    Gp0(b, 0x2820F040u);
    Gp0(b, PackXY(800, 32)); Gp0(b, PackXY(832, 32)); Gp0(b, PackXY(800, 64)); Gp0(b, PackXY(832, 64));
    quad(896, 0, PackTexpage(12u, 0u, 2u), 0);  // the first texture drawn to a second one
    quad(960, 0, PackTexpage(14u, 0u, 2u), 0);  // and that one to a third
    area(319, 239);
    quad(16, 16, PackTexpage(15u, 0u, 2u), 0);
    quad(92, 16, PackTexpage(12u, 0u, 2u), 0);
    quad(168, 16, tp15, 0);  // an uploaded one in between

    EmitGpuWaitReady(b);
    Gp0(b, 0x80000000u); Gp0(b, PackXY(0, 256)); Gp0(b, PackXY(0, 300)); Gp0(b, PackXY(16, 1));
    quad(16, 100, tp4, static_cast<uint16_t>(copied_clut));  // palette copied
    area(1023, 511);
    Gp0(b, 0x60F0F020u); Gp0(b, PackXY(4, 300)); Gp0(b, PackXY(6, 1));
    area(319, 239);
    quad(92, 100, tp4, static_cast<uint16_t>(clut));
    quad(168, 100, tp4, static_cast<uint16_t>(copied_clut));  // palette drawn to
    EmitGpuWaitReady(b);
    Gp0(b, 0x02A02060u); Gp0(b, PackXY(512, 16)); Gp0(b, PackXY(16, 16));
    quad(244, 100, tp4, static_cast<uint16_t>(clut));  // texture filled in part
    b.HaltLoop();
  }});

  // A texture that is still waiting to be drawn when it is used. Twice, as the first copy of VRAM takes all of it:
  // once with another texture in between, and once with the same page all along.
  for (const bool same_page : {false, true}) {
    scenes.push_back({same_page ? "texture_drawn_again" : "texture_from_waiting_draws", 1, false, 40.0, 99.5,
                      [same_page](BiosBuilder& b) {
      EmitScenePrologue(b, 0x182010u);
      UploadTexturesAndPalettes(b);
      Gp0(b, 0xE4000000u | (511u << 10) | 1023u);
      // Not enlarged: the software renderer rounds half texels up, the hardware ones do not.
      const auto quad = [&b](int16_t x, int16_t y, uint32_t page, uint32_t clut) {
        Gp0(b, 0x2D000000u);
        Gp0(b, PackXY(x, y)); Gp0(b, PackUVPal(0, 0, static_cast<uint16_t>(clut)));
        Gp0(b, PackXY(x + 64, y)); Gp0(b, PackUVPal(64, 0, static_cast<uint16_t>(page)));
        Gp0(b, PackXY(x, y + 64)); Gp0(b, PackUVPal(0, 64, 0));
        Gp0(b, PackXY(x + 64, y + 64)); Gp0(b, PackUVPal(64, 64, 0));
      };
      static constexpr uint32_t colors[4] = {0x28B848C8u, 0x2858E090u, 0x28F09838u, 0x2870D0A8u};
      for (uint32_t pass = 0; pass < 3; pass++) {
        for (uint32_t i = 0; i < 4; i++) {
          const int16_t x = static_cast<int16_t>(896 + i * 4);
          Gp0(b, colors[(i + pass) % 4u] ^ (pass * 0x183050u));
          Gp0(b, PackXY(x, 256)); Gp0(b, PackXY(x + 4, 256)); Gp0(b, PackXY(x, 320)); Gp0(b, PackXY(x + 4, 320));
        }
        quad(static_cast<int16_t>(24 + pass * 96), 40, PackTexpage(14u, 1u, 0u), PackClut(0u, 256u));
        if (!same_page)
          quad(static_cast<int16_t>(24 + pass * 96), 140, PackTexpage(9u, 0u, 1u), PackClut(0u, 258u));
      }
      b.HaltLoop();
    }});
  }

  // Every one of these reads what the one before it has drawn, on one and the same page all along.
  for (const bool sprites : {false, true}) {
    scenes.push_back({sprites ? "sprites_over_their_own_page" : "polygons_over_their_own_page", 1, false, 40.0, 99.5,
                      [sprites](BiosBuilder& b) {
      EmitScenePrologue(b, 0x182010u);
      const uint32_t page = PackTexpage(0u, 0u, 2u);
      const auto copy = [&](int16_t x, int16_t y, uint8_t u, uint8_t v, int16_t w, int16_t h, uint32_t color = 0x808080u) {
        if (sprites) {
          Gp0(b, 0x64000000u | color); Gp0(b, PackXY(x, y)); Gp0(b, PackUVPal(u, v, 0)); Gp0(b, PackXY(w, h));
          return;
        }
        const auto u2 = static_cast<uint8_t>(u + w), v2 = static_cast<uint8_t>(v + h);
        Gp0(b, 0x2C000000u | color);
        Gp0(b, PackXY(x, y)); Gp0(b, PackUVPal(u, v, 0));
        Gp0(b, PackXY(x + w, y)); Gp0(b, PackUVPal(u2, v, static_cast<uint16_t>(page)));
        Gp0(b, PackXY(x, y + h)); Gp0(b, PackUVPal(u, v2, 0));
        Gp0(b, PackXY(x + w, y + h)); Gp0(b, PackUVPal(u2, v2, 0));
      };
      Gp0(b, 0xE1000000u | page);
      Gp0(b, 0x3820C0F0u); Gp0(b, PackXY(8, 8)); Gp0(b, 0x00F04020u); Gp0(b, PackXY(40, 8));
      Gp0(b, 0x0040F060u); Gp0(b, PackXY(8, 40)); Gp0(b, 0x00F0F0F0u); Gp0(b, PackXY(40, 40));
      for (int16_t i = 0; i < 5; i++)  // a chain to the right, darker each time
        copy(static_cast<int16_t>(48 + i * 40), 8, static_cast<uint8_t>(8 + i * 40), 8, 32, 32, 0x686870u);
      for (int16_t i = 0; i < 24; i++)  // rows that wander, each made of the one above
        copy(static_cast<int16_t>(9 + i), static_cast<int16_t>(56 + i * 4), static_cast<uint8_t>(8 + i), static_cast<uint8_t>(i == 0 ? 20 : 52 + i * 4), 100, 4, 0x7C7E80u);
      for (int16_t i = 0; i < 6; i++)  // down a slope
        copy(static_cast<int16_t>(140 + i * 16), static_cast<int16_t>(60 + i * 16), static_cast<uint8_t>(i == 0 ? 16 : 124 + i * 16), static_cast<uint8_t>(i == 0 ? 16 : 44 + i * 16), 16, 16);
      b.HaltLoop();
    }});
  }

  // The same with four texels in each pixel of VRAM: what is drawn becomes the numbers of colors.
  scenes.push_back({"palette_over_its_own_page", 1, false, 40.0, 99.5, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x182010u);
    UploadTexturesAndPalettes(b);
    Gp0(b, 0xE4000000u | (511u << 10) | 1023u);
    const auto quad = [&b](int16_t x, int16_t y, uint8_t u) {
      Gp0(b, 0x2D000000u);
      Gp0(b, PackXY(x, y)); Gp0(b, PackUVPal(u, 0, static_cast<uint16_t>(PackClut(0u, 256u))));
      Gp0(b, PackXY(x + 16, y)); Gp0(b, PackUVPal(u + 16, 0, static_cast<uint16_t>(PackTexpage(14u, 1u, 0u))));
      Gp0(b, PackXY(x, y + 64)); Gp0(b, PackUVPal(u, 64, 0));
      Gp0(b, PackXY(x + 16, y + 64)); Gp0(b, PackUVPal(u + 16, 64, 0));
    };
    static constexpr uint32_t colors[4] = {0x28B848C8u, 0x2858E090u, 0x28F09838u, 0x2870D0A8u};
    for (uint32_t pass = 0; pass < 3; pass++) {
      for (uint32_t i = 0; i < 4; i++) {
        const int16_t x = static_cast<int16_t>(896 + i);
        Gp0(b, colors[(i + pass) % 4u] ^ (pass * 0x183050u));
        Gp0(b, PackXY(x, 256)); Gp0(b, PackXY(x + 1, 256)); Gp0(b, PackXY(x, 320)); Gp0(b, PackXY(x + 1, 320));
      }
      const int16_t x = static_cast<int16_t>(16 + pass * 96);
      quad(916, 256, 0);
      quad(936, 256, 80);   // 20 pixels to the right
      quad(x, 40, 160);     // 40 pixels
      quad(x + 24, 40, 80);
      quad(x + 48, 40, 0);
    }
    b.HaltLoop();
  }});

  // One texture page written anew between draws of the same frame: every draw must keep the contents it was made with.
  scenes.push_back({"texture_rewritten_in_frame", 1, false, 25.0, 96.0, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x182018u);
    UploadTexturesAndPalettes(b);
    const uint16_t pal4 = static_cast<uint16_t>(PackClut(0u, 256u));
    const uint16_t tp4 = static_cast<uint16_t>(PackTexpage(8u, 0u, 0u));
    for (uint32_t n = 0; n < 12u; n++) {
      EmitGpuWaitReady(b);
      Gp0(b, 0xA0000000u); Gp0(b, PackXY(512, 0)); Gp0(b, PackXY(8, 32));
      for (uint32_t i = 0; i < 128u; i++) {
        const uint32_t row = i / 4u, idx = 1u + ((n + row / 4u + ((i & 1u) ? 5u : 0u)) % 15u);
        Gp0(b, idx * 0x11111111u);
      }
      const int16_t x = static_cast<int16_t>(12 + (n % 4u) * 76u), y = static_cast<int16_t>(12 + (n / 4u) * 74u);
      Gp0(b, 0x2D000000u);
      Gp0(b, PackXY(x, y)); Gp0(b, PackUVPal(0, 0, pal4));
      Gp0(b, PackXY(x + 64, y)); Gp0(b, PackUVPal(32, 0, tp4));
      Gp0(b, PackXY(x, y + 64)); Gp0(b, PackUVPal(0, 32, 0));
      Gp0(b, PackXY(x + 64, y + 64)); Gp0(b, PackUVPal(32, 32, 0));
    }
    b.HaltLoop();
  }});

  // 13. 2x resolution scaling accuracy check (smooth 4bpp/8bpp/Gouraud geometry comparing 2x HW vs 1x-scaled SW)
  scenes.push_back({"resolution_scaling_2x", 2, false, 23.0, 93.0, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x161620u);
    Gp0(b, 0x38FF4020u); Gp0(b, PackXY(20, 20)); Gp0(b, 0x0040FF40u); Gp0(b, PackXY(300, 20));
    Gp0(b, 0x004040FFu); Gp0(b, PackXY(20, 120)); Gp0(b, 0x00FFFFFFu); Gp0(b, PackXY(300, 120));
    Gp0(b, 0x283090E0u); Gp0(b, PackXY(30, 136)); Gp0(b, PackXY(150, 136)); Gp0(b, PackXY(30, 224)); Gp0(b, PackXY(150, 224));
    Gp0(b, 0x60E07040u); Gp0(b, PackXY(170, 136)); Gp0(b, PackXY(120, 88));
    b.HaltLoop();
  }});

  const auto box = [](BiosBuilder& b, uint32_t color, int16_t x, int16_t y, int16_t w, int16_t h) {
    Gp0(b, 0x60000000u | color); Gp0(b, PackXY(x, y)); Gp0(b, PackXY(w, h));
  };

  // The rows of these polygons are far above VRAM, and wrap into the drawing area.
  scenes.push_back({"polygons_above_vram", 1, false, 40.0, 99.0, [box](BiosBuilder& b) {
    EmitScenePrologue(b, 0x182028u);
    box(b, 0x4080C0u, 20, 20, 60, 60);
    Gp0(b, 0xE5000000u | (1024u << 11));  // -1024
    for (int16_t i = 0; i < 3; i++) {
      const int16_t x = static_cast<int16_t>(30 + i * 90), y = static_cast<int16_t>(-1024 + 40 + i * 30);
      Gp0(b, 0x28000000u | (0x3060C0u << (i * 2)  & 0xFFFFFFu));
      Gp0(b, PackXY(x, y)); Gp0(b, PackXY(x + 70, y)); Gp0(b, PackXY(x, y + 50)); Gp0(b, PackXY(x + 70, y + 50));
    }
    Gp0(b, 0xE5000000u);
    box(b, 0xC0C020u, 200, 20, 60, 30);
    b.HaltLoop();
  }});

  // The terminator right after the second vertex, and a command after it.
  scenes.push_back({"polylines_of_two_vertices", 1, false, 25.0, 96.0, [box](BiosBuilder& b) {
    EmitScenePrologue(b, 0x182028u);
    for (int16_t i = 0; i < 4; i++) {
      const int16_t x = static_cast<int16_t>(20 + i * 70);
      Gp0(b, 0x4840C0F0u); Gp0(b, PackXY(x, 20)); Gp0(b, PackXY(x + 50, 60)); Gp0(b, 0x55555555u);
      box(b, 0x4020F0u, x, 80, 30, 30);
      Gp0(b, 0x58F0C040u); Gp0(b, PackXY(x, 130)); Gp0(b, 0x0040F0u); Gp0(b, PackXY(x + 50, 170)); Gp0(b, 0x55555555u);
      box(b, 0xF02040u, x, 190, 30, 30);
    }
    b.HaltLoop();
  }, [box](BiosBuilder& b) {
    EmitScenePrologue(b, 0x182028u);
    for (int16_t i = 0; i < 4; i++) {
      const int16_t x = static_cast<int16_t>(20 + i * 70);
      Gp0(b, 0x4040C0F0u); Gp0(b, PackXY(x, 20)); Gp0(b, PackXY(x + 50, 60));
      box(b, 0x4020F0u, x, 80, 30, 30);
      Gp0(b, 0x50F0C040u); Gp0(b, PackXY(x, 130)); Gp0(b, 0x0040F0u); Gp0(b, PackXY(x + 50, 170));
      box(b, 0xF02040u, x, 190, 30, 30);
    }
    b.HaltLoop();
  }});

  // Resetting the GPU acknowledges its interrupt, so there is another one after it.
  scenes.push_back({"interrupt_after_reset", 1, false, 40.0, 99.0, [box](BiosBuilder& b) {
    EmitScenePrologue(b, 0x182028u);
    b.Li32(S1, 0xBF801070u);
    const auto show = [&](int16_t x) {  // a box as wide as I_STAT says
      EmitGpuWaitReady(b);
      b.Lw(T1, 0, S1);
      b.Nop();
      b.Andi(T1, T1, 2u);
      b.Li32(T2, PackXY(10, 60));
      b.Sll(T1, T1, 4);
      b.Addu(T2, T2, T1);
      Gp0(b, 0x6040C0F0u); Gp0(b, PackXY(x, 40)); b.Sw(T2, 0, S0);
      b.Sw(ZERO, 0, S1);
    };
    b.Sw(ZERO, 0, S1);
    Gp0(b, 0x1F000000u);
    show(20);
    Gp0(b, 0x1F000000u);  // not acknowledged: nothing new
    show(80);
    Gp1(b, 0x00000000u);
    Gp1(b, 0x03000000u);
    Gp1(b, 0x06C60260u);
    Gp1(b, 0x07040010u);
    Gp1(b, 0x08000001u);
    Gp0(b, 0xE1000400u);
    Gp0(b, 0xE3000000u);
    Gp0(b, 0xE4000000u | (239u << 10) | 319u);
    Gp0(b, 0xE5000000u);
    Gp0(b, 0x1F000000u);
    show(140);
    box(b, 0xF02040u, 20, 150, 100, 40);
    b.HaltLoop();
  }, [box](BiosBuilder& b) {
    EmitScenePrologue(b, 0x182028u);
    box(b, 0x40C0F0u, 20, 40, 42, 60);
    box(b, 0x40C0F0u, 80, 40, 10, 60);
    box(b, 0x40C0F0u, 140, 40, 42, 60);
    box(b, 0xF02040u, 20, 150, 100, 40);
    b.HaltLoop();
  }});

  // A texture page that a fill reaches only past the right edge of VRAM.
  scenes.push_back({"fill_over_the_edge_into_texture", 1, false, 40.0, 99.0, [box](BiosBuilder& b) {
    EmitScenePrologue(b, 0x182028u);
    Gp1(b, 0x05000000u | (100u << 10));  // the display starts lower, the page at the top is free
    EmitUploadGradient(b, 0, 0, 64, 64, 3u, false);
    const auto draw = [&b](int16_t x) {
      Gp0(b, 0xE1000400u | (2u << 7));
      Gp0(b, 0x65808080u); Gp0(b, PackXY(x, 120)); Gp0(b, 0u); Gp0(b, PackXY(64, 64));
    };
    draw(20);
    EmitGpuWaitReady(b);
    Gp0(b, 0x02E04020u); Gp0(b, PackXY(992, 0)); Gp0(b, PackXY(64, 32));  // 32 columns of the page
    draw(120);
    Gp0(b, 0x0220E040u); Gp0(b, PackXY(0, 500)); Gp0(b, PackXY(16, 40));  // and rows past the bottom
    draw(220);
    box(b, 0xF02040u, 20, 220, 100, 40);
    b.HaltLoop();
  }});

  // An odd number of columns up to the right edge, down to the last row.
  scenes.push_back({"vram_read_odd_at_the_edge", 1, false, 40.0, 99.0, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x182028u);
    EmitUploadGradient(b, 960, 448, 64, 64, 9u, false);
    EmitUploadGradient(b, 0, 448, 32, 64, 21u, false);
    Gp0(b, 0x80000000u); Gp0(b, PackXY(960, 448)); Gp0(b, PackXY(960, 384)); Gp0(b, PackXY(64, 64));
    Gp0(b, 0x80000000u); Gp0(b, PackXY(0, 448)); Gp0(b, PackXY(0, 384)); Gp0(b, PackXY(32, 64));
    // The left edge is read before and after, as the core keeps what it has read.
    EmitShowVramRead(b, 0, 384, 32, 64, 100, 20);
    EmitShowVramRead(b, 993, 384, 31, 64, 20, 20);
    EmitShowVramRead(b, 0, 384, 32, 64, 180, 20);
    b.HaltLoop();
  }});

  // 24 bit, starting at an odd pixel, with the end of the rows past the right edge of VRAM.
  for (const bool past_edge : {false, true}) {
    scenes.push_back({past_edge ? "display_24_bit_over_the_edge" : "display_24_bit", 1, false, 30.0, 98.0, [past_edge](BiosBuilder& b) {
      EmitScenePrologue(b, 0x182028u, 0x08000011u);
      const int16_t left = past_edge ? 640 : 64;
      Gp0(b, 0x02E08040u); Gp0(b, PackXY(0, 0)); Gp0(b, PackXY(1008, 240));
      for (int16_t i = 0; i < 6; i++) EmitUploadGradient(b, static_cast<int16_t>((left + i * 72) & 1023), static_cast<int16_t>(10 + i * 34), 64, 32, i * 5u, false);
      Gp1(b, 0x05000000u | static_cast<uint32_t>(left));
      Gp1(b, 0x06000000u | (0x260u + 8u * 7u) | ((0xC60u - 8u * 8u) << 12));
      b.HaltLoop();
    }});
  }

  // More primitives than the depth values for mask checks, where the depth is the one from PGXP.
  scenes.push_back({"pgxp_depth_many_primitives", 1, false, 40.0, 99.0, [box](BiosBuilder& b) {
    EmitScenePrologue(b, 0x182028u);
    Gp0(b, 0xE6000002u);
    b.Li32(T1, 0x6AF08040u);
    b.Li32(T2, PackXY(10, 10));
    b.Li32(T3, 66000u);
    b.Sw(T1, 0, S0);
    b.Sw(T2, 0, S0);
    b.Lw(T9, 4, S0);
    b.Lui(T8, 0x0400u);  // GPUSTAT bit 26: ready for a command
    b.And(T9, T9, T8);
    b.Beq(T9, ZERO, -4);
    b.Nop();
    b.Addiu(T3, T3, -1);
    b.Bne(T3, ZERO, -9);
    b.Nop();
    EmitGpuWaitReady(b);
    for (int16_t i = 0; i < 40; i++) box(b, 0x0C1830u * static_cast<uint32_t>(i % 16 + 1) & 0xFFFFFFu, 20 + (i % 10) * 28, 40 + (i / 10) * 45, 20, 35);
    b.HaltLoop();
  }, {}, {}, {{"ecr_GPU_PGXPEnable", "true"}, {"ecr_GPU_PGXPDepthBuffer", "true"}, {"ecr_CPU_ExecutionMode", "Recompiler"}}, 60});

  // 14. PGXP 3D perspective depth & texture correction at 2x resolution
  scenes.push_back({"pgxp_3d_perspective_depth", 2, true, 24.0, 92.0, [](BiosBuilder& b) {
    EmitGte3DScene(b);
  }});

  scenes.push_back({"pgxp_depth_new_areas", 2, true, 24.0, 92.0, [](BiosBuilder& b) {
    EmitGte3DScene(b, true);
  }});
  scenes.back().same_with_depth = true;

  // Sprites made of polygons, as they are and mirrored either way.
  scenes.push_back({"mirrored_quads", 1, false, 40.0, 99.0, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x182028u);
    EmitUploadGradient(b, 640, 0, 64, 64, 3u, false);
    for (uint32_t i = 0; i < 4u; i++) {
      const int16_t x = static_cast<int16_t>(20 + i * 72), y = 30;
      const uint32_t left = (i & 1u) ? 64u : 0u, right = 64u - left, top = (i & 2u) ? 64u : 0u, bottom = 64u - top;
      const auto uv = [](uint32_t u, uint32_t v) { return (v << 8) | u; };
      Gp0(b, 0x2D808080u);
      Gp0(b, PackXY(x, y)); Gp0(b, uv(left, top));
      Gp0(b, PackXY(static_cast<int16_t>(x + 64), y)); Gp0(b, uv(right, top) | (PackTexpage(10, 0, 2) << 16));
      Gp0(b, PackXY(x, y + 64)); Gp0(b, uv(left, bottom));
      Gp0(b, PackXY(static_cast<int16_t>(x + 64), y + 64)); Gp0(b, uv(right, bottom));
    }
    b.HaltLoop();
  }});

  // Half of the texels are transparent, and each one covers a part of the one before it, or only touches it.
  scenes.push_back({"transparent_texels_overlap", 1, false, 30.0, 97.0, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x506050u);
    EmitUploadGradient(b, 640, 0, 64, 64, 7, true);
    for (uint16_t mode = 0; mode < 4; mode++) {
      const uint32_t page = PackTexpage(10u, 0u, 2u, mode);
      const auto y = static_cast<int16_t>(4 + mode * 58);
      Gp0(b, 0xE1000400u | page);
      for (int16_t i = 0; i < 6; i++) {
        Gp0(b, 0x66000000u | (0x605040u + static_cast<uint32_t>(i) * 0x040810u));
        Gp0(b, PackXY(static_cast<int16_t>(6 + i * 9), static_cast<int16_t>(y + i * 2))); Gp0(b, PackUVPal(static_cast<uint8_t>(i * 3), 2, 0)); Gp0(b, PackXY(30, 40));
      }
      for (int16_t i = 0; i < 5; i++) {
        const auto x = static_cast<int16_t>(100 + i * 12);
        Gp0(b, 0x2E606060u);
        Gp0(b, PackXY(x, y)); Gp0(b, PackUVPal(0, 0, 0));
        Gp0(b, PackXY(x + 32, y)); Gp0(b, PackUVPal(32, 0, static_cast<uint16_t>(page)));
        Gp0(b, PackXY(x, y + 48)); Gp0(b, PackUVPal(0, 48, 0));
        Gp0(b, PackXY(x + 32, y + 48)); Gp0(b, PackUVPal(32, 48, 0));
      }
      for (int16_t i = 0; i < 24; i++) {  // side by side, and once more over all of them
        Gp0(b, 0x7E505050u);
        Gp0(b, PackXY(static_cast<int16_t>(200 + (i % 6) * 16 + (i / 18) * 5), static_cast<int16_t>(y + (i / 6 % 3) * 16))); Gp0(b, PackUVPal(static_cast<uint8_t>(i), static_cast<uint8_t>(i), 0));
      }
      for (int16_t i = 0; i < 3; i++) {  // without a texture
        Gp0(b, 0x62302010u); Gp0(b, PackXY(static_cast<int16_t>(300 + i * 4), static_cast<int16_t>(y + i * 8))); Gp0(b, PackXY(10, 20));
      }
    }
    b.HaltLoop();
  }});
  {
    GpuScene without = scenes.back();
    without.name = "transparent_in_two_passes";
    without.no_dual_source = true;
    scenes.push_back(std::move(without));
  }

  // The mask bits that half transparent textures leave, with and without setting them for every texel. A check shows them.
  scenes.push_back({"transparent_texels_mask_bits", 1, false, 30.0, 97.0, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x506050u);
    EmitUploadGradient(b, 640, 0, 64, 64, 7, true);
    for (uint16_t mode = 0; mode < 4; mode++) {
      const auto y = static_cast<int16_t>(4 + mode * 58);
      Gp0(b, 0xE1000400u | PackTexpage(10u, 0u, 2u, mode));
      for (uint32_t set_mask = 0; set_mask < 2; set_mask++) {
        Gp0(b, 0xE6000000u | set_mask);
        for (int16_t i = 0; i < 4; i++) {
          Gp0(b, 0x66000000u | (0x605040u + static_cast<uint32_t>(i) * 0x040810u));
          Gp0(b, PackXY(static_cast<int16_t>(8 + set_mask * 156 + static_cast<uint32_t>(i) * 26), static_cast<int16_t>(y + i * 3)));
          Gp0(b, PackUVPal(static_cast<uint8_t>(i * 3), 2, 0)); Gp0(b, PackXY(40, 40));
        }
      }
      Gp0(b, 0xE6000002u);
      Gp0(b, 0x60F0C040u); Gp0(b, PackXY(0, static_cast<int16_t>(y + 20))); Gp0(b, PackXY(320, 14));
    }
    Gp0(b, 0xE6000000u);
    b.HaltLoop();
  }});
  {
    GpuScene without = scenes.back();
    without.name = "transparent_mask_bits_no_dual";
    without.no_dual_source = true;
    scenes.push_back(std::move(without));
  }

  // The same mask bits after a copy, and as a texture, where they tell which texels are half transparent.
  scenes.push_back({"transparent_texels_copied", 1, false, 40.0, 99.9, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x506050u);
    EmitUploadGradient(b, 640, 0, 64, 64, 7, true);
    for (uint16_t mode = 0; mode < 4; mode++) {
      Gp0(b, 0xE1000400u | PackTexpage(10u, 0u, 2u, mode));
      for (int16_t i = 0; i < 2; i++) {
        Gp0(b, 0x66706050u);
        Gp0(b, PackXY(static_cast<int16_t>(8 + mode * 48 + i * 6), static_cast<int16_t>(8 + i * 6)));
        Gp0(b, PackUVPal(static_cast<uint8_t>(i * 3), 2, 0)); Gp0(b, PackXY(40, 40));
      }
    }
    Gp0(b, 0x80000000u); Gp0(b, PackXY(0, 0)); Gp0(b, PackXY(0, 80)); Gp0(b, PackXY(208, 64));
    Gp0(b, 0xE6000002u);
    Gp0(b, 0x60F0C040u); Gp0(b, PackXY(0, 100)); Gp0(b, PackXY(208, 16));
    // Once mask bits have been checked, a copy has to bring them along.
    Gp0(b, 0xE6000000u);
    EmitGpuWaitReady(b);
    Gp0(b, 0x80000000u); Gp0(b, PackXY(0, 0)); Gp0(b, PackXY(224, 0)); Gp0(b, PackXY(64, 64));
    Gp0(b, 0xE6000002u);
    Gp0(b, 0x60F0C040u); Gp0(b, PackXY(224, 20)); Gp0(b, PackXY(64, 16));
    Gp0(b, 0xE6000000u);
    Gp0(b, 0xE1000400u | PackTexpage(0u, 0u, 2u, 1u));
    Gp0(b, 0x66808080u); Gp0(b, PackXY(0, 160)); Gp0(b, PackUVPal(0, 0, 0)); Gp0(b, PackXY(208, 64));
    b.HaltLoop();
  }});
  {
    GpuScene without = scenes.back();
    without.name = "transparent_copied_no_dual";
    without.no_dual_source = true;
    scenes.push_back(std::move(without));
  }

  // The triangles of a leaning net only touch each other, so all of it can be one batch.
  scenes.push_back({"transparent_net_in_two_passes", 1, false, 30.0, 97.0, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x506050u);
    EmitUploadGradient(b, 640, 0, 64, 64, 7, true);
    const uint32_t page = PackTexpage(10u, 0u, 2u, 2u);  // the only mode that still takes two
    for (int16_t row = 0; row < 7; row++) {
      for (int16_t column = 0; column < 7; column++) {
        const auto point = [&](int16_t i, int16_t j) { return PackXY(static_cast<int16_t>(40 + i * 23 + j * 11), static_cast<int16_t>(20 + j * 19 + i * 9)); };
        Gp0(b, 0x2E606060u);
        Gp0(b, point(column, row)); Gp0(b, PackUVPal(0, 0, 0));
        Gp0(b, point(column + 1, row)); Gp0(b, PackUVPal(32, 0, static_cast<uint16_t>(page)));
        Gp0(b, point(column, row + 1)); Gp0(b, PackUVPal(0, 32, 0));
        Gp0(b, point(column + 1, row + 1)); Gp0(b, PackUVPal(32, 32, 0));
      }
    }
    b.HaltLoop();
  }});
  scenes.back().no_dual_source = true;
  scenes.back().max_draws = 60;

  // Everything that can be in one batch, one over another: with and without a texture, opaque and with each way of blending,
  // with the colours of the texture alone, and lines. The texels are as large as the pixels. The mask bits show in the end.
  const auto mixed = [](BiosBuilder& b, bool with_subtracting, bool show_mask = true, uint32_t same_mode = 1) {
    EmitScenePrologue(b, 0x506050u);
    EmitUploadGradient(b, 640, 0, 64, 64, 7, true);
    EmitUploadGradient(b, 768, 0, 64, 64, 3, true);
    uint32_t seed = 4711u;
    const auto random = [&seed](uint32_t range) { seed = seed * 1103515245u + 12345u; return ((seed >> 16) & 0x7FFFu) % range; };
    uint32_t mode = 0;
    for (uint32_t set_mask = 0; set_mask < 2; set_mask++) {
      Gp0(b, 0xE6000000u | set_mask);
      for (uint32_t i = 0; i < 110; i++) {
        const uint32_t kind = random(8), color = random(256) | (random(256) << 8) | (random(256) << 16);
        const uint32_t transparent = (random(2) != 0) ? 0x02000000u : 0u, raw = (random(3) == 0) ? 0x01000000u : 0u;
        if (const uint32_t next = random(4); (i % same_mode) == 0) mode = next;
        if (mode == 2 && !with_subtracting) mode = 1;
        const uint32_t page = PackTexpage((random(2) != 0 && same_mode == 1) ? 12u : 10u, 0u, 2u, mode);
        const auto x = static_cast<int16_t>(random(280)), y = static_cast<int16_t>(random(200));
        const auto w = static_cast<int16_t>(8 + random(40)), h = static_cast<int16_t>(8 + random(40));
        const uint32_t u = random(16), v = random(16);
        Gp0(b, 0xE1000400u | page);
        if (kind <= 2) {
          Gp0(b, 0x64000000u | transparent | raw | color); Gp0(b, PackXY(x, y)); Gp0(b, PackUVPal(static_cast<uint8_t>(u), static_cast<uint8_t>(v), 0)); Gp0(b, PackXY(w, h));
        } else if (kind == 3) {
          Gp0(b, 0x60000000u | transparent | color); Gp0(b, PackXY(x, y)); Gp0(b, PackXY(w, h));
        } else if (kind == 4) {
          Gp0(b, 0x40000000u | transparent | color); Gp0(b, PackXY(x, y));
          Gp0(b, (random(2) != 0) ? PackXY(static_cast<int16_t>(x + w), y) : PackXY(x, static_cast<int16_t>(y + h)));
        } else if (kind == 5) {
          Gp0(b, 0x28000000u | transparent | color);
          for (int16_t k = 0; k < 4; k++) Gp0(b, PackXY(static_cast<int16_t>(x + (k & 1) * w), static_cast<int16_t>(y + (k >> 1) * h)));
        } else {
          Gp0(b, 0x2C000000u | transparent | raw | color);
          for (int16_t k = 0; k < 4; k++) {
            const auto k_u = static_cast<uint8_t>(u + static_cast<uint32_t>((k & 1) * w)), k_v = static_cast<uint8_t>(v + static_cast<uint32_t>((k >> 1) * h));
            Gp0(b, PackXY(static_cast<int16_t>(x + (k & 1) * w), static_cast<int16_t>(y + (k >> 1) * h)));
            Gp0(b, PackUVPal(k_u, k_v, static_cast<uint16_t>((k == 1) ? page : 0u)));
          }
        }
      }
    }
    Gp0(b, 0xE6000002u);
    for (int16_t i = 0; i < 8 && show_mask; i++) {
      Gp0(b, 0x60F0C040u); Gp0(b, PackXY(0, static_cast<int16_t>(10 + i * 30))); Gp0(b, PackXY(320, 6));
    }
    b.HaltLoop();
  };
  scenes.push_back({"mixed_primitives", 1, false, 40.0, 99.5, [mixed](BiosBuilder& b) { mixed(b, true); }});
  scenes.push_back({"mixed_primitives_no_dual", 1, false, 40.0, 99.5, [mixed](BiosBuilder& b) { mixed(b, true); }});
  scenes.back().no_dual_source = true;
  scenes.push_back({"mixed_primitives_bilinear", 1, false, 40.0, 99.5, [mixed](BiosBuilder& b) { mixed(b, true); }});
  scenes.back().settings = {{"ecr_GPU_TextureFilter", "BilinearBinAlpha"}};
  scenes.push_back({"mixed_primitives_xbr", 1, false, 40.0, 99.5, [mixed](BiosBuilder& b) { mixed(b, true); }});
  scenes.back().settings = {{"ecr_GPU_TextureFilter", "xBRBinAlpha"}};
  scenes.push_back({"mixed_primitives_true_color", 1, false, 30.0, 97.0, [mixed](BiosBuilder& b) { mixed(b, true); }});
  scenes.back().settings = {{"ecr_GPU_TrueColor", "true"}};
  scenes.push_back({"mixed_primitives_msaa", 1, false, 40.0, 99.5, [mixed](BiosBuilder& b) { mixed(b, true); }});
  scenes.back().settings = {{"ecr_GPU_MSAA", "4"}};
  // Many in a row with one way of blending.
  scenes.push_back({"mixed_primitives_in_rows", 1, false, 40.0, 99.5, [mixed](BiosBuilder& b) { mixed(b, true, true, 15); }});
  scenes.push_back({"mixed_primitives_rows_no_dual", 1, false, 40.0, 99.5, [mixed](BiosBuilder& b) { mixed(b, true, true, 15); }});
  scenes.back().no_dual_source = true;
  // There is no buffer left for checking mask bits with the depth of PGXP.
  scenes.push_back({"mixed_primitives_depth", 1, false, 40.0, 99.5, [mixed](BiosBuilder& b) { mixed(b, true, false); }});
  scenes.back().settings = {{"ecr_GPU_PGXPEnable", "true"}, {"ecr_GPU_PGXPDepthBuffer", "true"}};
  // Without the subtracting all of it goes in a few draws.
  scenes.push_back({"mixed_primitives_in_one_batch", 1, false, 40.0, 99.5, [mixed](BiosBuilder& b) { mixed(b, false); }});

  // More decoded pages than the first array has layers, so that it is replaced by a larger one while they are in use, once or
  // twice. They are drawn over and over, as only a few are decoded in a frame.
  const auto many_pages = [](BiosBuilder& b, uint32_t rows) {
    EmitScenePrologue(b, 0x506050u);
    EmitUploadGradient(b, 640, 0, 64, 256, 7, false);
    EmitUploadGradient(b, 0, 256, 320, rows, 3, false);  // 20 palettes in each row
    EmitGpuWaitReady(b);
    const uint32_t again = b.CurrentAddr(), height = 234u / rows;
    Gp0(b, 0xE1000400u | PackTexpage(10u, 0u, 0u));
    for (uint32_t i = 0; i < rows * 20u; i++) {
      const uint32_t column = i % 20u, row = i / 20u;
      Gp0(b, 0x65808080u);
      Gp0(b, PackXY(static_cast<int16_t>(1 + column * 16), static_cast<int16_t>(4 + row * height)));
      // from everywhere in the page
      Gp0(b, PackUVPal(static_cast<uint8_t>((i * 37u) % 242u), static_cast<uint8_t>((i * 59u) % (256u - height)),
                       static_cast<uint16_t>(PackClut(static_cast<uint16_t>(column), static_cast<uint16_t>(256u + row)))));
      Gp0(b, PackXY(14, static_cast<int16_t>(height - 3u)));
      if (i % 8u == 7u) EmitGpuWaitReady(b);
    }
    b.J(again);
    b.Nop();
  };
  scenes.push_back({"more_pages_than_layers", 1, false, 40.0, 99.5, [many_pages](BiosBuilder& b) { many_pages(b, 6); }});
  scenes.back().frames = 60;
  scenes.push_back({"many_more_pages_than_layers", 1, false, 40.0, 99.5, [many_pages](BiosBuilder& b) { many_pages(b, 11); }});
  scenes.back().frames = 110;

  // Texture windows and drawing areas that change from one primitive to the next, as games do for each letter. Some areas cut
  // what is drawn, some are set and taken back, and some primitives reach out of theirs into the next one.
  const auto areas = [](BiosBuilder& b, bool cut, bool drawn_page = false) {
    EmitScenePrologue(b, 0x506050u);
    EmitUploadGradient(b, 640, 0, 64, 64, 7, true);
    uint32_t seed = 815u;
    const auto random = [&seed](uint32_t range) { seed = seed * 1103515245u + 12345u; return ((seed >> 16) & 0x7FFFu) % range; };
    const auto area = [&b](int32_t left, int32_t top, int32_t right, int32_t bottom) {
      const auto pack = [](int32_t x, int32_t y) { return static_cast<uint32_t>(std::clamp(x, 0, 319)) | (static_cast<uint32_t>(std::clamp(y, 0, 239)) << 10); };
      Gp0(b, 0xE3000000u | pack(left, top)); Gp0(b, 0xE4000000u | pack(right, bottom));
    };
    if (drawn_page) {  // so that it is read from the VRAM and not decoded
      Gp0(b, 0xE3000000u); Gp0(b, 0xE4000000u | (511u << 10) | 1023u);
      for (uint32_t i = 0; i < 64; i++) {
        Gp0(b, 0x60000000u | (random(256) << 16) | (random(256) << 8) | random(256));
        Gp0(b, PackXY(static_cast<int16_t>(640 + (i % 8) * 32), static_cast<int16_t>((i / 8) * 32))); Gp0(b, PackXY(static_cast<int16_t>(3 + random(29)), static_cast<int16_t>(3 + random(29))));
      }
      Gp0(b, 0xE4000000u | (239u << 10) | 319u);
    }
    Gp0(b, 0xE1000400u | PackTexpage(10u, 0u, 2u, 1u));
    for (uint32_t i = 0; i < 150; i++) {
      const auto x = static_cast<int16_t>(random(290)), y = static_cast<int16_t>(random(210));
      const auto w = static_cast<int16_t>(6 + random(28)), h = static_cast<int16_t>(6 + random(28));
      const uint32_t kind = random(4), color = 0x404040u + (random(128) | (random(128) << 8) | (random(128) << 16));
      // windows of 8 to 64 texels somewhere in the picture
      const uint32_t mask_x = 0x1Fu & ~((1u << random(4)) - 1u), mask_y = 0x1Fu & ~((1u << random(4)) - 1u);
      Gp0(b, 0xE2000000u | mask_x | (mask_y << 5) | (random(8) << 10) | (random(8) << 15));
      if (cut && random(3) == 0)
        area(x + 3, y + 2, x + w - 4, y + h - 3);
      else if (!cut || random(4) != 0)
        area(x - 1, y - 1, x + w, y + h);
      if (cut && random(4) == 0) {
        area(300, 200, 310, 210);
        area(0, 0, 319, 239);
      }
      if (kind == 0) {
        Gp0(b, 0x60000000u | color); Gp0(b, PackXY(x, y)); Gp0(b, PackXY(w, h));
      } else if (kind == 1) {
        Gp0(b, 0x40000000u | color); Gp0(b, PackXY(x, y)); Gp0(b, PackXY(static_cast<int16_t>(x + w - 1), y));
      } else if (kind == 2) {
        Gp0(b, 0x64000000u | color); Gp0(b, PackXY(x, y)); Gp0(b, PackUVPal(static_cast<uint8_t>(random(200)), static_cast<uint8_t>(random(200)), 0)); Gp0(b, PackXY(w, h));
      } else {
        const uint32_t u = random(200), v = random(200);
        Gp0(b, 0x2C000000u | color);
        for (int16_t k = 0; k < 4; k++) {
          Gp0(b, PackXY(static_cast<int16_t>(x + (k & 1) * w), static_cast<int16_t>(y + (k >> 1) * h)));
          Gp0(b, PackUVPal(static_cast<uint8_t>(u + static_cast<uint32_t>((k & 1) * w)), static_cast<uint8_t>(v + static_cast<uint32_t>((k >> 1) * h)),
                           static_cast<uint16_t>((k == 1) ? PackTexpage(10u, 0u, 2u, 1u) : 0u)));
        }
      }
    }
    b.HaltLoop();
  };
  scenes.push_back({"areas_and_windows", 1, false, 40.0, 99.5, [areas](BiosBuilder& b) { areas(b, true); }});
  scenes.push_back({"areas_and_windows_msaa", 1, false, 40.0, 99.5, [areas](BiosBuilder& b) { areas(b, true); }});
  scenes.back().settings = {{"ecr_GPU_MSAA", "4"}};
  scenes.push_back({"areas_and_windows_bilinear", 1, false, 24.0, 90.0, [areas](BiosBuilder& b) { areas(b, true); }});
  scenes.back().settings = {{"ecr_GPU_TextureFilter", "BilinearBinAlpha"}};
  scenes.push_back({"areas_and_windows_pgxp", 1, false, 40.0, 99.5, [areas](BiosBuilder& b) { areas(b, true); }});
  scenes.back().settings = {{"ecr_GPU_PGXPEnable", "true"}, {"ecr_GPU_PGXPDepthBuffer", "true"}};
  scenes.push_back({"areas_and_windows_drawn_page", 1, false, 40.0, 99.5, [areas](BiosBuilder& b) { areas(b, true, true); }});
  // Nothing sticks out of its area, so all of it is one batch.
  scenes.push_back({"areas_around_letters", 1, false, 40.0, 99.5, [areas](BiosBuilder& b) { areas(b, false); }});
  scenes.back().max_draws = 20;  // with those of uploads and the display

  // To an interlaced mode and back between draws that have all else in common.
  scenes.push_back({"display_mode_between_draws", 1, false, 40.0, 99.5, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x202028u);
    Gp0(b, 0xE1000000u);  // not to the field on the screen
    const auto rect = [&b](uint32_t color, int16_t x, int16_t y) {
      Gp0(b, 0x60000000u | color); Gp0(b, PackXY(x, y)); Gp0(b, PackXY(60, 60));
    };
    for (int16_t i = 0; i < 4; i++) {
      EmitGpuWaitReady(b);
      rect(0x40C0F0u, static_cast<int16_t>(8 + i * 76), 10);
      EmitGpuWaitReady(b);
      Gp1(b, 0x08000025u);
      rect(0xF08040u, static_cast<int16_t>(8 + i * 76), 80);
      EmitGpuWaitReady(b);
      Gp1(b, 0x08000001u);
      rect(0x60F060u, static_cast<int16_t>(8 + i * 76), 150);
    }
    EmitGpuWaitReady(b);
    b.HaltLoop();
  }});

  // Copies with mask bits that go on at the other side of VRAM.
  scenes.push_back({"masked_copies_past_the_edge", 1, false, 40.0, 99.5, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x202028u);
    const auto copy = [&b](int16_t x, int16_t y, int16_t to_x, int16_t to_y, int16_t w, int16_t h) {
      EmitGpuWaitReady(b);
      Gp0(b, 0x80000000u); Gp0(b, PackXY(x, y)); Gp0(b, PackXY(to_x, to_y)); Gp0(b, PackXY(w, h));
    };
    Gp0(b, 0x02000000u); Gp0(b, PackXY(640, 256)); Gp0(b, PackXY(384, 255));
    EmitUploadGradient(b, 640, 0, 64, 64, 3, true);
    EmitUploadGradient(b, 704, 0, 64, 64, 11, false);
    copy(640, 0, 512, 480, 64, 32);    // some of what is there has to stay
    copy(640, 32, 512, 0, 64, 32);
    Gp0(b, 0xE6000002u);
    copy(704, 0, 512, 480, 64, 64);    // to over the bottom edge
    Gp0(b, 0xE6000001u);
    copy(512, 470, 800, 100, 64, 64);  // from over it
    copy(512, 490, 900, 500, 64, 40);  // both
    copy(640, 0, 990, 490, 64, 60);    // and over the corner
    Gp0(b, 0xE6000000u);
    copy(512, 480, 8, 8, 64, 32);
    copy(512, 0, 8, 40, 64, 32);
    copy(800, 100, 80, 8, 64, 64);
    copy(900, 500, 152, 8, 64, 12);
    copy(900, 0, 152, 20, 64, 28);
    copy(990, 490, 8, 100, 34, 22);
    copy(990, 0, 8, 122, 34, 38);
    copy(0, 490, 42, 100, 30, 22);
    copy(0, 0, 100, 122, 30, 38);
    b.HaltLoop();
  }});

  // The last page and a half of a wide texture is at the left edge of VRAM.
  scenes.push_back({"texture_past_the_right_edge", 1, false, 40.0, 99.0, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x202028u);
    EmitUploadGradient(b, 960, 256, 64, 64, 3, false);
    EmitUploadGradient(b, 0, 256, 128, 64, 19, false);
    const uint32_t page = PackTexpage(15u, 1u, 2u);
    Gp0(b, 0xE1000400u | page);
    Gp0(b, 0x65808080u); Gp0(b, PackXY(8, 8)); Gp0(b, PackUVPal(0, 0, 0)); Gp0(b, PackXY(192, 64));
    Gp0(b, 0x2D808080u);
    Gp0(b, PackXY(8, 100)); Gp0(b, PackUVPal(0, 0, 0));
    Gp0(b, PackXY(200, 100)); Gp0(b, PackUVPal(192, 0, static_cast<uint16_t>(page)));
    Gp0(b, PackXY(8, 164)); Gp0(b, PackUVPal(0, 64, 0));
    Gp0(b, PackXY(200, 164)); Gp0(b, PackUVPal(192, 64, 0));
    b.HaltLoop();
  }});

  // A picture that is read in strips has to come from the GPU only once.
  scenes.push_back({"vram_read_in_strips", 1, false, 40.0, 99.5, [](BiosBuilder& b) {
    EmitScenePrologue(b, 0x202028u);
    Gp0(b, 0x3820C0F0u); Gp0(b, PackXY(8, 8)); Gp0(b, 0x00F04020u); Gp0(b, PackXY(120, 12));
    Gp0(b, 0x0040F060u); Gp0(b, PackXY(4, 130)); Gp0(b, 0x00F0F0F0u); Gp0(b, PackXY(112, 140));
    for (int16_t i = 0; i < 36; i++)
      EmitShowVramRead(b, 0, static_cast<int16_t>(i * 4), 128, 4, 192, static_cast<int16_t>(i * 6));
    b.HaltLoop();
  }});
  scenes.back().max_submits = 30;

  // Several samples in a pixel: nothing here has an edge that is not between pixels.
  for (const auto& names : {std::pair{"mirrored_quads", "mirrored_quads_msaa"}, {"textured_clut_4_8_15", "textured_msaa"},
                                        {"masked_uploads", "masked_uploads_msaa"}, {"vram_reads", "vram_reads_msaa"},
                                        {"texture_from_waiting_draws", "texture_from_draws_msaa"}}) {
    const auto it = std::find_if(scenes.begin(), scenes.end(), [&](const GpuScene& s) { return std::strcmp(s.name, names.first) == 0; });
    GpuScene msaa = *it;
    msaa.name = names.second;
    msaa.settings.emplace_back("ecr_GPU_MSAA", "4");
    // Its textures are stretched, and are read in the middle of a pixel now, not in its corner.
    if (std::strcmp(msaa.name, "textured_msaa") == 0) msaa.min_psnr_db = 22.0, msaa.min_within1_pct = 94.0;
    scenes.push_back(std::move(msaa));
  }

  // Texels of one color, some with the mask bit: a filter may only choose where the half transparent ones end, and that is in
  // the middle, whichever way a set mask bit is stored.
  for (const auto& [name, filter] : {std::pair{"transparent_stripes_bilinear", "BilinearBinAlpha"},
                                     {"transparent_stripes_jinc2", "JINC2BinAlpha"}, {"transparent_stripes_xbr", "xBRBinAlpha"}}) {
    scenes.push_back({name, 1, false, 26.0, 95.0, [](BiosBuilder& b) {
      EmitScenePrologue(b, 0x506050u);
      const auto rect = [&b](uint32_t command, int16_t x, int16_t y, int16_t w, int16_t h) {
        Gp0(b, command); Gp0(b, PackXY(x, y)); Gp0(b, PackXY(w, h));
      };
      // Stripes of half transparent texels, drawn over their own color, so that only the mask bits differ. One by one: a
      // filter would mix them with those next to them. Copied, and drawn as a texture themselves.
      Gp0(b, 0xE407FFFFu);
      Gp0(b, 0xE6000001u);
      rect(0x60808080u, 640, 0, 64, 64);
      Gp0(b, 0xE6000000u);
      Gp0(b, 0xE4000000u | (239u << 10) | 319u);
      rect(0x60808080u, 8, 8, 56, 56);
      rect(0x60000000u, 90, 0, 210, 210);
      rect(0x6040C0F0u, 8, 80, 40, 40);
      Gp0(b, 0xE1000400u | PackTexpage(10u, 0u, 2u, 0u));
      for (int16_t x = 8; x < 64; x += 4) {
        Gp0(b, 0x66808080u); Gp0(b, PackXY(x, 8)); Gp0(b, PackUVPal(16, 0, 0)); Gp0(b, PackXY(2, 56));
      }
      EmitGpuWaitReady(b);
      Gp0(b, 0x80000000u); Gp0(b, PackXY(8, 8)); Gp0(b, PackXY(704, 0)); Gp0(b, PackXY(56, 56));
      EmitGpuWaitReady(b);
      const uint32_t page = PackTexpage(11u, 0u, 2u, 0u);
      Gp0(b, 0x2E808080u);
      Gp0(b, PackXY(100, 8)); Gp0(b, PackUVPal(8, 8, 0));
      Gp0(b, PackXY(292, 8)); Gp0(b, PackUVPal(32, 8, static_cast<uint16_t>(page)));
      Gp0(b, PackXY(100, 200)); Gp0(b, PackUVPal(8, 32, 0));
      Gp0(b, PackXY(292, 200)); Gp0(b, PackUVPal(32, 32, 0));
      b.HaltLoop();
    }});
    scenes.back().no_dual_source = true;
    scenes.back().settings = {{"ecr_GPU_TextureFilter", filter}};
  }

  // Texels as large as the pixels: a filter has nothing to do there, and the picture stays sharp. (JINC2 isn't exact there.)
  // The kinds of filters that work without dual source blending: the others become Nearest then.
  for (const auto& [name, filter] : {std::pair{"filter_1to1_bilinear", "BilinearBinAlpha"}, {"filter_1to1_xbr", "xBRBinAlpha"}}) {
    scenes.push_back({name, 1, false, 45.0, 99.9, [](BiosBuilder& b) {
      EmitScenePrologue(b, 0x506050u);
      EmitGpuWaitReady(b);
      Gp0(b, 0xA0000000u); Gp0(b, PackXY(640, 0)); Gp0(b, PackXY(32, 32));
      uint32_t random = 12345u;
      for (uint32_t i = 0; i < 32u * 32u / 2u; i++) {
        random = random * 1103515245u + 12345u;
        Gp0(b, ((random >> 1) & 0x7FFF7FFFu) | 0x00010001u);
      }
      EmitGpuWaitReady(b);
      Gp0(b, 0xE1000400u | PackTexpage(10u, 0u, 2u, 0u));
      for (int16_t y = 0; y < 6; y++) {
        for (int16_t x = 0; x < 9; x++) {
          Gp0(b, 0x65808080u); Gp0(b, PackXY(8 + x * 34, 8 + y * 36)); Gp0(b, PackUVPal(0, 0, 0)); Gp0(b, PackXY(32, 32));
        }
      }
      b.HaltLoop();
    }});
    scenes.back().settings = {{"ecr_GPU_TextureFilter", filter}};
  }

  // The filters that work without dual source blending, on polygons without a texture too.
  for (size_t i = 0; i < scenes.size(); i++) {
    if (std::strcmp(scenes[i].name, "shaded_polys_dither_off") != 0) continue;
    GpuScene filtered = scenes[i];
    filtered.name = "shaded_polys_with_a_filter";
    filtered.settings = {{"ecr_GPU_TextureFilter", "BilinearBinAlpha"}};
    scenes.push_back(std::move(filtered));
    break;
  }

  // With all shaders compiled before the first draw: those for batches with fewer kinds of primitives are used from the start.
  for (const char* const name : {"textured_clut_4_8_15", "texture_window_wrapping", "lines_sprites_rects", "mixed_primitives",
                                 "mixed_primitives_in_rows", "mixed_primitives_true_color", "areas_and_windows"}) {
    static std::deque<std::string> names;
    const auto scene = std::find_if(scenes.begin(), scenes.end(), [name](const GpuScene& s) { return std::strcmp(s.name, name) == 0; });
    GpuScene compiled = *scene;
    compiled.name = names.emplace_back(std::string(name) + "_compiled").c_str();
    compiled.settings.push_back({"ecr_GPU_ShaderPrecompile", "Enabled"});
    scenes.push_back(std::move(compiled));
  }

  return scenes;
}

bool SameAfterState(uint32_t index, const RgbImage& before, const RgbImage& after);

bool CaptureScene(EcrApi& api, const std::string& sys_dir, const GpuScene& scene,
                  const GpuRunOptions& opts, RgbImage* out, const GameRun* game = nullptr,
                  std::vector<RgbImage>* samples = nullptr, bool* state_ok = nullptr) {
  GpuEnv env;
  env.sys_dir = sys_dir;
  env.opts = opts;
  env.res_scale_str = std::to_string(opts.resolution_scale);
  env.capture_enabled = false;
  env.game = game;
  g_gpu = &env;
  g_submits_left = g_lose_device;
  g_no_dual_source = scene.no_dual_source;
  g_submits = 0;
  g_draws = 0;

  const bool is_gl = (opts.renderer == "OpenGL");
  const bool is_vk = (opts.renderer == "Vulkan");
  if (is_gl && !InitHeadlessEgl(env)) {
    g_gpu = nullptr;
    return false;
  }

  BiosBuilder builder;
  const bool with_pack = scene.write_pack && (is_gl || is_vk);
  env.texture_pack = with_pack;
  if (with_pack && scene.state_with_pack) {
    env.opts.change_frame = scene.frames * 3u / 4u;
    env.opts.changed_settings = {{"ecr_GPU_MSAA", "4"}};
  }
  if (with_pack) {
    std::error_code ignored;
    const std::string pack_dir = sys_dir + "/ecr/textures";
    std::filesystem::create_directories(pack_dir, ignored);
    for (const auto& file : std::filesystem::directory_iterator(pack_dir, ignored)) std::filesystem::remove(file.path(), ignored);
    scene.write_pack(pack_dir);
  }
  const bool reference = scene.reference && (scene.write_pack ? !with_pack : (opts.renderer == "Software" && !opts.use_thread));
  if (!game) (reference ? scene.reference : scene.build)(builder);
  if (!game && !builder.WriteFile(sys_dir + "/gpu_oracle_bios.bin")) {
    ShutdownHeadlessEgl(env);
    g_gpu = nullptr;
    return false;
  }

  api.ecr_set_environment(EnvironmentCallback);
  api.ecr_set_video_refresh(VideoCallback);
  api.ecr_set_audio_sample([](int16_t, int16_t) {});
  api.ecr_set_audio_sample_batch([](const int16_t*, size_t n) { return n; });
  api.ecr_set_input_poll([]() {});
  // Start and cross in turns get most games past their menus; left and right after that.
  api.ecr_set_input_state([](unsigned port, unsigned device, unsigned, unsigned id) {
    if (!g_gpu || !g_gpu->game || !g_press_buttons || port != 0 || (device & ECR_DEVICE_MASK) != ECR_DEVICE_JOYPAD) return int16_t(0);
    const uint32_t step = g_gpu->frame / 6u;
    if (id == ECR_DEVICE_ID_JOYPAD_START) return int16_t(step % 10u == 0u);
    if (id == ECR_DEVICE_ID_JOYPAD_B) return int16_t(step % 10u >= 5u && step % 10u < 9u);
    if (id == ECR_DEVICE_ID_JOYPAD_RIGHT) return int16_t(step % 40u >= 25u);
    return int16_t(0);
  });

  api.ecr_init();
  ecr_game_info game_info{};
  if (game) game_info.path = game->path.c_str();
  if (!api.ecr_load_game(game ? &game_info : nullptr)) {
    std::fprintf(stderr, "FAIL [%s] ecr_load_game failed for %s\n", scene.name, opts.renderer.c_str());
    api.ecr_deinit();
    ShutdownHeadlessEgl(env);
    g_gpu = nullptr;
    return false;
  }

  if (is_gl) {
    if (!env.hw_requested || !env.hw_cb.context_reset) {
      std::fprintf(stderr, "FAIL [%s] Core did not negotiate GLES HW render\n", scene.name);
      api.ecr_unload_game();
      api.ecr_deinit();
      ShutdownHeadlessEgl(env);
      g_gpu = nullptr;
      return false;
    }
    eglMakeCurrent(env.egl_display, env.egl_surface, env.egl_surface, env.egl_context);
    env.hw_cb.context_reset();
  } else if (is_vk) {
    if (!env.hw_requested || !env.vk_negotiated || !InitHeadlessVulkanForEnv(env) || !env.hw_cb.context_reset) {
      std::fprintf(stderr, "FAIL [%s] Vulkan headless init/negotiation failed\n", scene.name);
      CleanupVulkanOracleResources(env);
      api.ecr_unload_game();
      api.ecr_deinit();
      DestroyVulkanInstance(env);
      g_gpu = nullptr;
      return false;
    }
    env.hw_cb.context_reset();
  }

  const auto run_frame = [&](bool capture) {
    if (env.capture_enabled != capture) api.SyncRenderer();
    env.capture_enabled = capture;
    if (env.vk_device_lost) {
      env.hw_cb.context_destroy();
      CleanupVulkanOracleResources(env);
      DestroyVulkanInstance(env);
      env.vk_device_lost = env.vk_has_image = env.vk_has_display_texture = false;
      g_devices_lost++;
      // The last frames are drawn on a device that stays, so that there is a picture to look at.
      g_submits_left = game || env.frame + 4u < scene.frames ? g_lose_device : INT_MAX;
      if (InitHeadlessVulkanForEnv(env)) env.hw_cb.context_reset();
      else std::printf("CORE ERROR: no new device\n"), g_core_errors++;
    }
    api.ecr_run();
    if (capture || g_lose_device != 0) api.SyncRenderer();
    if (is_gl) CheckGlErrors();
    env.frame++;
  };

  if (!game) {
    const auto serialize = reinterpret_cast<bool (*)(void*, size_t)>(dlsym(api.handle, "ecr_serialize"));
    const auto unserialize = reinterpret_cast<bool (*)(const void*, size_t)>(dlsym(api.handle, "ecr_unserialize"));
    const auto serialize_size = reinterpret_cast<size_t (*)()>(dlsym(api.handle, "ecr_serialize_size"));
    std::vector<uint8_t> state;
    for (uint32_t f = 0; f < scene.frames; f++) {
      if (scene.state_with_pack && with_pack) {
        const uint32_t half = scene.frames / 2u;
        if (f == half) {
          state.resize(serialize_size());
          if (!serialize(state.data(), state.size())) std::printf("CORE ERROR: no state\n"), g_core_errors++;
        }
        if (f == half || f == half + 1u) {
          env.texture_pack = f != half;
          env.settings_changed = true;
        }
        if (f == half + 3u && !unserialize(state.data(), state.size())) std::printf("CORE ERROR: the state does not load\n"), g_core_errors++;
      }
      if (scene.real_time && with_pack) std::this_thread::sleep_for(std::chrono::milliseconds(16));
      // The pack is on now and its pictures load in the background: a slow device is given the time to have them.
      else if (with_pack && f == 2u) std::this_thread::sleep_for(std::chrono::milliseconds(700));
      run_frame(samples || f == scene.frames - 1u);
      if (samples) samples->push_back(env.capture);
    }
  } else {
    while (env.frame < game->frames) {
      const bool capture = (env.frame % game->every) == game->every - 1u;
      run_frame(capture);
      if (capture) samples->push_back(env.capture);
    }

    // The same frames once more from a state.
    constexpr uint32_t REPLAY = 8;
    const auto serialize_size = reinterpret_cast<size_t (*)()>(dlsym(api.handle, "ecr_serialize_size"));
    const auto serialize = reinterpret_cast<bool (*)(void*, size_t)>(dlsym(api.handle, "ecr_serialize"));
    const auto unserialize = reinterpret_cast<bool (*)(const void*, size_t)>(dlsym(api.handle, "ecr_unserialize"));
    std::vector<uint8_t> state(serialize_size ? serialize_size() : 0u);
    *state_ok = !state.empty() && serialize && serialize(state.data(), state.size());
    // What the game has in memory tells a difference in the machine from one in the drawing.
    const auto memory = reinterpret_cast<void* (*)(unsigned)>(dlsym(api.handle, "ecr_get_memory_data"));
    const auto memory_size = reinterpret_cast<size_t (*)(unsigned)>(dlsym(api.handle, "ecr_get_memory_size"));
    const auto ram_hash = [&]() -> uint64_t {
      const void* ram = (memory && memory_size) ? memory(ECR_MEMORY_SYSTEM_RAM) : nullptr;
      return ram ? XXH3_64bits(ram, memory_size(ECR_MEMORY_SYSTEM_RAM)) : 0u;
    };
    const uint32_t start = env.frame;
    std::vector<RgbImage> first;
    std::vector<uint64_t> first_ram;
    for (uint32_t i = 0; i < REPLAY; i++) {
      run_frame(true);
      first.push_back(env.capture);
      first_ram.push_back(ram_hash());
    }
    *state_ok = *state_ok && unserialize && unserialize(state.data(), state.size());
    // With runahead the machine is saved as many frames ahead, and runs ahead again after the load.
    uint32_t ahead = 0;
    for (const auto& [name, value] : g_option_overrides) {
      if (name == "ecr_Main_RunaheadFrameCount") ahead = std::min<uint32_t>(std::strtoul(value.c_str(), nullptr, 10), REPLAY - 1u);
    }
    env.frame = start + ahead;
    for (uint32_t i = ahead; i < REPLAY; i++) {
      run_frame(true);
      if (ram_hash() != first_ram[i]) {
        std::printf("frame %u after loading the state: the memory of the game is not as before\n", i);
        *state_ok = false;
      }
      if (env.capture.rgb != first[i].rgb && !SameAfterState(i, first[i], env.capture)) *state_ok = false;
    }
  }

  api.PauseRenderer();
  if (is_gl) {
    CheckGlErrors();
    if (env.hw_cb.context_destroy) env.hw_cb.context_destroy();
    api.ecr_unload_game();
    api.ecr_deinit();
    ShutdownHeadlessEgl(env);
  } else if (is_vk) {
    CleanupVulkanOracleResources(env);
    if (env.hw_cb.context_destroy) env.hw_cb.context_destroy();
    api.ecr_unload_game();
    api.ecr_deinit();
    DestroyVulkanInstance(env);
  } else {
    api.ecr_unload_game();
    api.ecr_deinit();
  }
  api.ResumeRenderer();

  if (is_vk && std::getenv("ECR_ORACLE_DRAWS"))
    std::printf("DRAWS %s %u, %u submissions\n", scene.name, g_draws, g_submits);
  if (is_vk && scene.max_draws != 0 && g_draws > scene.max_draws && g_lose_device == 0) {
    std::printf("CORE ERROR: %u draws in %s, not more than %u are needed\n", g_draws, scene.name, scene.max_draws);
    g_core_errors++;
  }
  if (is_vk && scene.max_submits != 0 && g_submits > scene.max_submits && g_lose_device == 0) {
    std::printf("CORE ERROR: %u submissions to the GPU in %s, not more than %u are needed\n", g_submits, scene.name, scene.max_submits);
    g_core_errors++;
  }
  *out = std::move(env.capture);
  g_gpu = nullptr;
  return out->width > 0 && out->height > 0 && !out->rgb.empty();
}

RgbImage ScaleNearest(const RgbImage& src, unsigned target_w, unsigned target_h) {
  if (src.width == target_w && src.height == target_h) return src;
  RgbImage out;
  out.width = target_w;
  out.height = target_h;
  out.rgb.resize(static_cast<size_t>(target_w) * target_h * 3u);
  for (unsigned y = 0; y < target_h; y++) {
    const unsigned sy = (y * src.height) / target_h;
    for (unsigned x = 0; x < target_w; x++) {
      const unsigned sx = (x * src.width) / target_w;
      const size_t si = (static_cast<size_t>(sy) * src.width + sx) * 3u;
      const size_t di = (static_cast<size_t>(y) * target_w + x) * 3u;
      out.rgb[di + 0] = src.rgb[si + 0];
      out.rgb[di + 1] = src.rgb[si + 1];
      out.rgb[di + 2] = src.rgb[si + 2];
    }
  }
  return out;
}

void DumpDiffPng(const std::string& path, const RgbImage& a, const RgbImage& b) {
  if (a.width != b.width || a.height != b.height || a.rgb.size() != b.rgb.size()) return;
  std::vector<uint8_t> diff(a.rgb.size());
  for (size_t i = 0; i < a.rgb.size(); i++) {
    int d = std::abs(static_cast<int>(a.rgb[i]) - static_cast<int>(b.rgb[i])) * 4;
    diff[i] = static_cast<uint8_t>(std::min(255, d));
  }
  WriteRgbPng(path, a.width, a.height, diff.data());
}

struct ImageDiffMetrics {
  bool raw_exact = false;
  double exact5_pct = 0.0;
  double within1lsb5_pct = 0.0;
  double mae_8bit = 0.0;
  int max_diff_8bit = 0;
  double psnr_db = 0.0;
};

ImageDiffMetrics CompareImages(const RgbImage& ref, const RgbImage& cand) {
  ImageDiffMetrics m{};
  m.raw_exact = (!ref.raw_frame.empty() && ref.raw_frame == cand.raw_frame && ref.raw_hash == cand.raw_hash);
  if (ref.width != cand.width || ref.height != cand.height || ref.rgb.size() != cand.rgb.size()) {
    return m;
  }
  const size_t pixels = static_cast<size_t>(ref.width) * ref.height;
  size_t exact5 = 0;
  size_t within1lsb5 = 0;
  double sum_abs = 0.0;
  double sum_sq = 0.0;

  for (size_t i = 0; i < pixels; i++) {
    bool px_exact5 = true;
    bool px_within1 = true;
    for (int c = 0; c < 3; c++) {
      const int a = ref.rgb[i * 3u + c];
      const int b = cand.rgb[i * 3u + c];
      const int diff8 = std::abs(a - b);
      sum_abs += diff8;
      sum_sq += static_cast<double>(diff8) * diff8;
      if (diff8 > m.max_diff_8bit) m.max_diff_8bit = diff8;

      const int d5 = std::abs((a >> 3) - (b >> 3));
      if (d5 != 0) px_exact5 = false;
      if (d5 > 1) px_within1 = false;
    }
    if (px_exact5) exact5++;
    if (px_within1) within1lsb5++;
  }

  const double channels = static_cast<double>(pixels * 3u);
  m.exact5_pct = 100.0 * static_cast<double>(exact5) / static_cast<double>(pixels);
  m.within1lsb5_pct = 100.0 * static_cast<double>(within1lsb5) / static_cast<double>(pixels);
  m.mae_8bit = sum_abs / channels;
  const double mse = sum_sq / channels;
  m.psnr_db = (mse == 0.0) ? 99.99 : (10.0 * std::log10((255.0 * 255.0) / mse));
  return m;
}

// Two builds that draw the same have the same number here, however far both are from the software renderer.
unsigned long long PictureHash(const RgbImage& img) {
  return static_cast<unsigned long long>(Fnv1a64(img.rgb.data(), img.rgb.size()));
}

// A scene that draws nothing would pass everywhere.
bool HasPicture(const RgbImage& img) {
  uint32_t colors[4] = {};
  size_t count = 0;
  for (size_t i = 0; i + 2 < img.rgb.size() && count < 4; i += 3) {
    const uint32_t color = img.rgb[i] | (img.rgb[i + 1] << 8) | (img.rgb[i + 2] << 16);
    if (std::find(colors, colors + count, color) == colors + count) colors[count++] = color;
  }
  return count == 4;
}

// The hardware renderers draw with 8 bits a color, and a state has 5.
bool SameAfterState(uint32_t index, const RgbImage& before, const RgbImage& after) {
  const auto m = CompareImages(before, after);
  if (before.rgb.size() == after.rgb.size() && before.width == after.width && m.max_diff_8bit < 8) return true;
  if (!g_dump_dir.empty()) {
    const std::string name = g_dump_dir + "/state_" + g_gpu->opts.renderer + "_" + std::to_string(index);
    WriteRgbPng(name + "_before.png", before.width, before.height, before.rgb.data());
    WriteRgbPng(name + "_after.png", after.width, after.height, after.rgb.data());
  }
  std::printf("frame %u after loading the state is not the one from before: %ux%u, was %ux%u, max=%d within1=%.2f%% PSNR=%.2f\n",
              index, after.width, after.height, before.width, before.height, m.max_diff_8bit, m.within1lsb5_pct, m.psnr_db);
  return false;
}

double ForegroundRatio(const RgbImage& img, uint8_t bg_r, uint8_t bg_g, uint8_t bg_b) {
  const size_t pixels = static_cast<size_t>(img.width) * img.height;
  size_t fg = 0;
  for (size_t i = 0; i < pixels; i++) {
    const int dr = std::abs(static_cast<int>(img.rgb[i * 3u + 0]) - bg_r);
    const int dg = std::abs(static_cast<int>(img.rgb[i * 3u + 1]) - bg_g);
    const int db = std::abs(static_cast<int>(img.rgb[i * 3u + 2]) - bg_b);
    if (dr > 12 || dg > 12 || db > 12) fg++;
  }
  return 100.0 * static_cast<double>(fg) / static_cast<double>(pixels);
}

}  // namespace

int CompareGame(EcrApi& api, const std::string& sys_dir, const GameRun& game, bool run_gl, bool run_vulkan,
                const std::string& dump_dir) {
  const GpuScene scene{"game", 1, false, 0.0, 0.0, [](BiosBuilder&) {}};
  int failures = 0;
  std::vector<RgbImage> software;
  for (const char* renderer : {"Software", "SoftwareThreaded", "OpenGL", "Vulkan"}) {
    if ((!run_gl && std::strcmp(renderer, "OpenGL") == 0) || (!run_vulkan && std::strcmp(renderer, "Vulkan") == 0))
      continue;
    GpuRunOptions opts;
    const bool threaded = std::strcmp(renderer, "SoftwareThreaded") == 0;
    opts.renderer = threaded ? "Software" : renderer;
    opts.use_thread = threaded;
    opts.cpu_mode = "Recompiler";
    RgbImage last;
    std::vector<RgbImage> samples;
    bool state_ok = false;
    if (!CaptureScene(api, sys_dir, scene, opts, &last, &game, &samples, &state_ok)) {
      std::printf("FAIL game_run     renderer=%s\n", renderer);
      failures++;
      continue;
    }
    std::printf("%s game_state   renderer=%s\n", state_ok ? "PASS" : "FAIL", renderer);
    if (!state_ok) failures++;

    const bool reference = software.empty();
    double worst = 99.99;
    size_t worst_index = 0, bad = 0, pictures = 0;
    uint64_t hash = 0;
    for (size_t i = 0; i < samples.size(); i++) {
      hash = (hash * 1099511628211ull) ^ PictureHash(samples[i]);
      std::printf("  %-8s frame=%u pic=%016llX", renderer, static_cast<unsigned>((i + 1u) * game.every), PictureHash(samples[i]));
      if (HasPicture(samples[i])) pictures++;
      if (!reference && i < software.size()) {
        const auto m = CompareImages(software[i], samples[i]);
        std::printf(" PSNR=%.2f within1=%.2f%%", m.psnr_db, m.within1lsb5_pct);
        if (threaded ? PictureHash(samples[i]) != PictureHash(software[i]) : m.psnr_db < 24.0) bad++;
        if (m.psnr_db < worst) { worst = m.psnr_db; worst_index = i; }
      }
      std::printf("\n");
    }
    const bool ok = bad == 0 && pictures * 5u > samples.size();
    std::printf("%s game_frames  renderer=%-16s frames=%zu with a picture=%zu bad=%zu worst=%.2f dB at %u all=%016llX\n",
                ok ? "PASS" : "FAIL", renderer, samples.size(), pictures, bad, worst,
                static_cast<unsigned>((worst_index + 1u) * game.every), static_cast<unsigned long long>(hash));
    if (!ok) failures++;
    if (!dump_dir.empty() && !reference && worst_index < software.size() && worst_index < samples.size()) {
      const RgbImage& a = software[worst_index];
      const RgbImage& c = samples[worst_index];
      WriteRgbPng(dump_dir + "/game_worst_" + renderer + "_sw.png", a.width, a.height, a.rgb.data());
      WriteRgbPng(dump_dir + "/game_worst_" + renderer + ".png", c.width, c.height, c.rgb.data());
    }
    if (reference) software = std::move(samples);
  }
  return failures;
}

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  setvbuf(stderr, nullptr, _IONBF, 0);
  if (argc < 2) {
    std::fprintf(stderr, "Usage: %s <libecr_android.so> [--no-vulkan] [--no-gl] [--display-texture] [--lose-device <n>] [--dump-dir <dir>] [--shard <i>/<n>] [--scene <name>]\n", argv[0]);
    return 2;
  }

  bool run_vulkan = true, run_gl = true, list = false;
  std::string dump_dir;
  const char* only_scene = nullptr;
  GameRun game;
  std::string bios;
  unsigned shard_index = 0, shard_count = 1;
  for (int i = 2; i < argc; i++) {
    if (std::strcmp(argv[i], "--no-vulkan") == 0) run_vulkan = false;
    else if (std::strcmp(argv[i], "--no-gl") == 0) run_gl = false;
    else if (std::strcmp(argv[i], "--display-texture") == 0) g_take_display_texture = true;
    else if (std::strcmp(argv[i], "--list") == 0) list = true;
    else if (std::strcmp(argv[i], "--dump-dir") == 0 && i + 1 < argc) dump_dir = argv[++i];
    else if (std::strcmp(argv[i], "--game") == 0 && i + 1 < argc) game.path = argv[++i];
    else if (std::strcmp(argv[i], "--bios") == 0 && i + 1 < argc) bios = argv[++i];
    else if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) game.frames = std::strtoul(argv[++i], nullptr, 10);
    else if (std::strcmp(argv[i], "--no-input") == 0) g_press_buttons = false;
    else if (std::strcmp(argv[i], "--every") == 0 && i + 1 < argc) game.every = std::max<uint32_t>(std::strtoul(argv[++i], nullptr, 10), 1u);
    else if (std::strcmp(argv[i], "--scene") == 0 && i + 1 < argc) only_scene = argv[++i];
    else if (std::strcmp(argv[i], "--set") == 0 && i + 1 < argc && std::strchr(argv[i + 1], '=')) {
      const std::string option = argv[++i];
      g_option_overrides.emplace_back(option.substr(0, option.find('=')), option.substr(option.find('=') + 1));
    }
    else if (std::strcmp(argv[i], "--lose-device") == 0 && i + 1 < argc) g_lose_device = std::atoi(argv[++i]);
    else if (std::strcmp(argv[i], "--shard") == 0 && i + 1 < argc) {
      if (std::sscanf(argv[++i], "%u/%u", &shard_index, &shard_count) != 2 || shard_count == 0 ||
          shard_index >= shard_count) {
        std::fprintf(stderr, "Bad --shard, expected <index>/<count>\n");
        return 2;
      }
    } else {
      std::fprintf(stderr, "Unknown option %s\n", argv[i]);
      return 2;
    }
  }

  g_dump_dir = dump_dir;

  EcrApi api;
  if (!api.Load(argv[1])) return 2;

  char tmp_template[] = "/data/local/tmp/ecr-gpu-oracle-XXXXXX";
  char* tmp_dir = mkdtemp(tmp_template);
  if (!tmp_dir) { std::perror("mkdtemp"); return 2; }
  const std::string sys_dir(tmp_dir);

  if (!game.path.empty()) {
    const size_t slash = bios.find_last_of('/');
    const std::string dir = slash == std::string::npos ? "." : bios.substr(0, slash);
    game.bios = slash == std::string::npos ? bios : bios.substr(slash + 1u);
    int failures = CompareGame(api, dir, game, run_gl, run_vulkan, dump_dir);
    if (g_core_errors > 0) failures++;
    if (g_lose_device > 0) std::printf("devices lost: %u\n", g_devices_lost);
    std::printf("Game Summary: %d failures, %d errors from the core or GL\n", failures, g_core_errors);
    std::error_code ignored;
    std::filesystem::remove_all(sys_dir, ignored);
    return failures == 0 ? 0 : 1;
  }

  const auto scenes = BuildScenes();
  if (list) {
    for (const auto& s : scenes) std::printf("%s\n", s.name);
    for (const auto& c : BuildSettingsChanges()) std::printf("%s\n", c.name);
    std::error_code ignored;
    std::filesystem::remove_all(sys_dir, ignored);
    return 0;
  }
  int total_checks = 0;
  int total_failures = 0;

  std::printf("=== EmuCoreR ECR Expanded GPU & PGXP Accuracy Oracle (Golden: Software 1-Thread) ===\n");
  for (size_t scene_index = 0; scene_index < scenes.size(); scene_index++) {
    if (scene_index % shard_count != shard_index) continue;
    const auto& s = scenes[scene_index];
    if (only_scene && std::strcmp(only_scene, s.name) != 0) continue;
    if (s.is_pgxp) {
      // PGXP 3D suite: capture Software (Recompiler, PGXP OFF), GL (PGXP OFF / Mem / CPU / Depth), Vulkan (PGXP CPU + Depth)
      GpuRunOptions sw_opt;
      sw_opt.renderer = "Software"; sw_opt.resolution_scale = s.resolution_scale; sw_opt.cpu_mode = "Recompiler";
      RgbImage sw_1x;
      if (!CaptureScene(api, sys_dir, s, sw_opt, &sw_1x) || !HasPicture(sw_1x)) {
        std::fprintf(stderr, "FAIL %-26s Golden Software failed\n", s.name);
        total_failures++;
        continue;
      }
      if (!dump_dir.empty()) WriteRgbPng(dump_dir + "/" + s.name + "_sw_off.png", sw_1x.width, sw_1x.height, sw_1x.rgb.data());

      struct PgxpVariant { const char* label; const char* renderer; bool pgxp; bool cpu; bool depth; };
      std::vector<PgxpVariant> variants;
      if (run_gl) {
        variants.push_back({"OpenGL_PGXP_OFF", "OpenGL", false, false, false});
        variants.push_back({"OpenGL_PGXP_Mem", "OpenGL", true,  false, false});
        variants.push_back({"OpenGL_PGXP_CPU", "OpenGL", true,  true,  false});
        variants.push_back({"OpenGL_PGXP_Dep", "OpenGL", true,  true,  true});
      }
      if (run_vulkan) {
        variants.push_back({"Vulkan_PGXP_Mem", "Vulkan", true, false, false});
        variants.push_back({"Vulkan_PGXP_CPU", "Vulkan", true, true,  false});
        variants.push_back({"Vulkan_PGXP_Dep", "Vulkan", true, true,  true});
      }

      RgbImage gl_pgxp_cpu, vk_pgxp_cpu;
      for (const auto& v : variants) {
        total_checks++;
        GpuRunOptions opt;
        opt.renderer = v.renderer;
        opt.resolution_scale = s.resolution_scale;
        opt.cpu_mode = "Recompiler";
        opt.pgxp_enable = v.pgxp;
        opt.pgxp_cpu = v.cpu;
        opt.pgxp_depth_buffer = v.depth;
        opt.pgxp_preserve_proj_fp = true;
        opt.pgxp_texture_correction = true;
        opt.pgxp_culling = true;
        RgbImage cand;
        if (!CaptureScene(api, sys_dir, s, opt, &cand)) {
          std::printf("FAIL %-26s variant=%-16s (init/render error)\n", s.name, v.label);
          total_failures++;
          continue;
        }
        if (!dump_dir.empty()) WriteRgbPng(dump_dir + "/" + s.name + "_" + v.label + ".png", cand.width, cand.height, cand.rgb.data());
        const RgbImage ref_scaled = ScaleNearest(sw_1x, cand.width, cand.height);
        const auto m = CompareImages(ref_scaled, cand);
        const double fg_pct = ForegroundRatio(cand, 0x24, 0x18, 0x10);
        const RgbImage& without_depth = (std::strcmp(v.renderer, "OpenGL") == 0) ? gl_pgxp_cpu : vk_pgxp_cpu;
        const bool depth_ok = !v.depth || !s.same_with_depth || PictureHash(cand) == PictureHash(without_depth);
        const bool ok = (cand.width == ref_scaled.width && cand.height == ref_scaled.height && depth_ok &&
                         fg_pct >= 5.0 && m.psnr_db >= 21.0);
        std::printf("%s %-26s variant=%-16s (%ux%u) fg=%.1f%% MAE=%.2f PSNR=%.2f dB pic=%016llX\n",
                    ok ? "PASS" : "FAIL", s.name, v.label, cand.width, cand.height,
                    fg_pct, m.mae_8bit, m.psnr_db, PictureHash(cand));
        if (!ok) total_failures++;
        if (std::strcmp(v.label, "OpenGL_PGXP_CPU") == 0) gl_pgxp_cpu = std::move(cand);
        if (std::strcmp(v.label, "Vulkan_PGXP_CPU") == 0) vk_pgxp_cpu = std::move(cand);
      }

      if (!gl_pgxp_cpu.rgb.empty() && !vk_pgxp_cpu.rgb.empty()) {
        total_checks++;
        const auto cross = CompareImages(gl_pgxp_cpu, vk_pgxp_cpu);
        const bool cross_ok = (gl_pgxp_cpu.width == vk_pgxp_cpu.width &&
                               gl_pgxp_cpu.height == vk_pgxp_cpu.height &&
                               cross.psnr_db >= 26.0 && cross.within1lsb5_pct >= 94.0);
        std::printf("%s %-26s variant=GL_vs_VK_PGXP   (%ux%u) exact5=%.2f%% +/-1LSB5=%.2f%% MAE=%.3f PSNR=%.2f dB\n",
                    cross_ok ? "PASS" : "FAIL", s.name, gl_pgxp_cpu.width, gl_pgxp_cpu.height,
                    cross.exact5_pct, cross.within1lsb5_pct, cross.mae_8bit, cross.psnr_db);
        if (!dump_dir.empty()) DumpDiffPng(dump_dir + "/" + s.name + "_gl_vs_vk_diff4x.png", gl_pgxp_cpu, vk_pgxp_cpu);
        if (!cross_ok) total_failures++;
      }
      continue;
    }

    // Standard SW vs ThreadedSW vs OpenGL vs Vulkan accuracy checks
    GpuRunOptions sw_opt;
    sw_opt.renderer = "Software"; sw_opt.resolution_scale = s.resolution_scale;
    RgbImage golden;
    if (!CaptureScene(api, sys_dir, s, sw_opt, &golden) || !HasPicture(golden)) {
      std::fprintf(stderr, "FAIL %-26s Golden Software failed\n", s.name);
      total_failures++;
      continue;
    }
    if (!dump_dir.empty()) {
      WriteRgbPng(dump_dir + "/" + s.name + "_sw.png", golden.width, golden.height, golden.rgb.data());
    }

    // 1. SoftwareThreaded (only 1x scale differs or same; SW always bit-exact to itself)
    {
      total_checks++;
      GpuRunOptions thr_opt = sw_opt;
      thr_opt.use_thread = true;
      RgbImage thr;
      if (!CaptureScene(api, sys_dir, s, thr_opt, &thr)) {
        std::printf("FAIL %-26s backend=SoftwareThreaded (run error)\n", s.name);
        total_failures++;
      } else {
        const auto m = CompareImages(golden, thr);
        const bool ok = (golden.width == thr.width && golden.height == thr.height && m.raw_exact && m.max_diff_8bit == 0);
        std::printf("%s %-26s backend=SoftwareThreaded (%ux%u) exact=%.2f%% maxDiff=%d hash=0x%016llX\n",
                    ok ? "PASS" : "FAIL", s.name, thr.width, thr.height,
                    m.exact5_pct, m.max_diff_8bit, static_cast<unsigned long long>(thr.raw_hash));
        if (!ok) total_failures++;
      }
    }

    // 2. HardwareOpenGL
    RgbImage gl;
    bool have_gl = false;
    if (run_gl) {
      total_checks++;
      GpuRunOptions gl_opt;
      gl_opt.renderer = "OpenGL";
      gl_opt.resolution_scale = s.resolution_scale;
      gl_opt.settings = s.settings;
      if (!CaptureScene(api, sys_dir, s, gl_opt, &gl)) {
        std::printf("FAIL %-26s backend=HardwareOpenGL   (EGL/GLES error)\n", s.name);
        total_failures++;
      } else {
        have_gl = true;
        const RgbImage ref_scaled = ScaleNearest(golden, gl.width, gl.height);
        const auto m = CompareImages(ref_scaled, gl);
        const bool dims_ok = (gl.width == golden.width * static_cast<unsigned>(s.resolution_scale) &&
                              gl.height == golden.height * static_cast<unsigned>(s.resolution_scale));
        const bool acc_ok = dims_ok && (m.psnr_db >= s.min_psnr_db) && (m.within1lsb5_pct >= s.min_within1_pct);
        std::printf("%s %-26s backend=HardwareOpenGL   (%ux%u) exact5=%.2f%% +/-1LSB5=%.2f%% MAE=%.3f maxDiff=%d PSNR=%.2f dB pic=%016llX\n",
                    acc_ok ? "PASS" : "FAIL", s.name, gl.width, gl.height,
                    m.exact5_pct, m.within1lsb5_pct, m.mae_8bit, m.max_diff_8bit, m.psnr_db, PictureHash(gl));
        if (!dump_dir.empty()) {
          WriteRgbPng(dump_dir + "/" + s.name + "_gl.png", gl.width, gl.height, gl.rgb.data());
          DumpDiffPng(dump_dir + "/" + s.name + "_gl_vs_sw_diff4x.png", ref_scaled, gl);
        }
        if (!acc_ok) total_failures++;
      }
    }

    // 3. HardwareVulkan
    if (run_vulkan) {
      total_checks++;
      GpuRunOptions vk_opt;
      vk_opt.renderer = "Vulkan";
      vk_opt.resolution_scale = s.resolution_scale;
      vk_opt.settings = s.settings;
      RgbImage vk;
      if (!CaptureScene(api, sys_dir, s, vk_opt, &vk)) {
        std::printf("FAIL %-26s backend=HardwareVulkan   (Vulkan headless error)\n", s.name);
        total_failures++;
      } else {
        const RgbImage ref_scaled = ScaleNearest(golden, vk.width, vk.height);
        const auto m = CompareImages(ref_scaled, vk);
        const bool dims_ok = (vk.width == golden.width * static_cast<unsigned>(s.resolution_scale) &&
                              vk.height == golden.height * static_cast<unsigned>(s.resolution_scale));
        const bool acc_ok = dims_ok && (m.psnr_db >= s.min_psnr_db) && (m.within1lsb5_pct >= s.min_within1_pct);
        std::printf("%s %-26s backend=HardwareVulkan   (%ux%u) exact5=%.2f%% +/-1LSB5=%.2f%% MAE=%.3f maxDiff=%d PSNR=%.2f dB pic=%016llX\n",
                    acc_ok ? "PASS" : "FAIL", s.name, vk.width, vk.height,
                    m.exact5_pct, m.within1lsb5_pct, m.mae_8bit, m.max_diff_8bit, m.psnr_db, PictureHash(vk));
        if (!dump_dir.empty()) {
          WriteRgbPng(dump_dir + "/" + s.name + "_vk.png", vk.width, vk.height, vk.rgb.data());
          DumpDiffPng(dump_dir + "/" + s.name + "_vk_vs_sw_diff4x.png", ref_scaled, vk);
        }
        if (!acc_ok) total_failures++;

        if (have_gl && gl.width == vk.width && gl.height == vk.height) {
          total_checks++;
          const auto cross = CompareImages(gl, vk);
          const bool cross_ok = (cross.psnr_db >= 26.0) && (cross.within1lsb5_pct >= 95.0);
          std::printf("%s %-26s backend=GL_vs_Vulkan     (%ux%u) exact5=%.2f%% +/-1LSB5=%.2f%% MAE=%.3f PSNR=%.2f dB\n",
                      cross_ok ? "PASS" : "FAIL", s.name, vk.width, vk.height,
                      cross.exact5_pct, cross.within1lsb5_pct, cross.mae_8bit, cross.psnr_db);
          if (!cross_ok) total_failures++;
        }
      }
    }
  }

  const auto changes = BuildSettingsChanges();
  for (size_t i = 0; i < changes.size(); i++) {
    const SettingsChange& c = changes[i];
    if (i % shard_count != shard_index || (only_scene && std::strcmp(only_scene, c.name) != 0)) continue;
    const GpuScene scene{c.name, 1, false, 0.0, 0.0, BuildSettingsScene};
    for (const char* renderer : {"Software", "OpenGL", "Vulkan"}) {
      if ((!run_gl && std::strcmp(renderer, "OpenGL") == 0) || (!run_vulkan && std::strcmp(renderer, "Vulkan") == 0)) continue;
      total_checks++;
      GpuRunOptions changed;
      changed.renderer = renderer;
      changed.cpu_mode = "Recompiler";
      changed.settings = c.before;
      GpuRunOptions from_start = changed;
      changed.change_frame = 5;
      changed.changed_settings = c.after;
      from_start.settings = c.after;
      from_start.settings.insert(from_start.settings.end(), c.before.begin(), c.before.end());
      RgbImage before, want, got;
      GpuRunOptions unchanged = changed;
      unchanged.change_frame = 0;
      if (!CaptureScene(api, sys_dir, scene, unchanged, &before) || !CaptureScene(api, sys_dir, scene, from_start, &want) ||
          !CaptureScene(api, sys_dir, scene, changed, &got) || !HasPicture(want)) {
        std::printf("FAIL %-26s backend=%s (init/render error)\n", c.name, renderer);
        total_failures++;
        continue;
      }
      const auto m = CompareImages(want, got);
      const uint32_t wrong = CountWrongAfterChange(before, want, got);
      const bool ok = wrong == 0;
      std::printf("%s %-26s backend=%-8s (%ux%u, was %ux%u) wrong=%u maxDiff=%d PSNR=%.2f dB pic=%016llX %s\n", ok ? "PASS" : "FAIL",
                  c.name, renderer, got.width, got.height, before.width, before.height, wrong, m.max_diff_8bit, m.psnr_db,
                  PictureHash(got), before.rgb == want.rgb ? "(the setting changes nothing here)" : "");
      if (!dump_dir.empty()) {
        WriteRgbPng(dump_dir + "/" + c.name + "_" + renderer + "_want.png", want.width, want.height, want.rgb.data());
        WriteRgbPng(dump_dir + "/" + c.name + "_" + renderer + "_got.png", got.width, got.height, got.rgb.data());
      }
      if (!ok) total_failures++;
    }
  }

  // Where the two fields differ, the adaptive way shows the lines of the field of now on all rows: with one color in the
  // even lines and another in the odd ones, a picture has one color, and the next picture the other.
  if (shard_index == 0 && (!only_scene || std::strcmp(only_scene, "adaptive_deinterlacing") == 0)) {
    GpuScene scene{"adaptive_deinterlacing", 1, false, 0.0, 0.0, [](BiosBuilder& b) {
      EmitScenePrologue(b, 0x202028u, 0x08000001u, 640u, 480u);
      for (int16_t y = 0; y < 480; y++) {
        if ((y & 15) == 0) EmitGpuWaitReady(b);
        Gp0(b, (y & 1) ? 0x60C04020u : 0x6020A0E0u);
        Gp0(b, PackXY(0, y));
        Gp0(b, PackXY(640, 1));
      }
      EmitGpuWaitReady(b);
      Gp1(b, 0x08000027u);
      b.HaltLoop();
    }};
    std::vector<RgbImage> of_first;
    for (const char* renderer : {"OpenGL", "Vulkan"}) {
      if ((!run_gl && std::strcmp(renderer, "OpenGL") == 0) || (!run_vulkan && std::strcmp(renderer, "Vulkan") == 0)) continue;
      total_checks++;
      GpuRunOptions options;
      options.renderer = renderer;
      options.settings = {{"ecr_GPU_DeinterlacingMode", "Adaptive"}};
      std::vector<RgbImage> pictures(2);
      bool ok = true;
      uint32_t others = 0;
      for (uint32_t i = 0; i < 2; i++) {
        scene.frames = 20 + i;
        ok &= CaptureScene(api, sys_dir, scene, options, &pictures[i]) && !pictures[i].rgb.empty();
      }
      const auto pixel = [](const RgbImage& p, uint32_t x, uint32_t y) { return &p.rgb[(y * p.width + x) * 3u]; };
      const auto same = [](const uint8_t* a, const uint8_t* b) { return std::memcmp(a, b, 3) == 0; };
      if (ok) {
        for (const RgbImage& p : pictures) {
          const uint32_t x = p.width / 2u, middle = p.height / 2u;
          for (uint32_t y = p.height / 4u; y < p.height * 3u / 4u; y++) others += !same(pixel(p, x, y), pixel(p, x, middle));
        }
        const uint32_t x = pictures[0].width / 2u, y = pictures[0].height / 2u;
        ok = others == 0 && pictures[0].height >= 400u && !same(pixel(pictures[0], x, y), pixel(pictures[1], x, y));
        if (!of_first.empty()) ok &= same(pixel(of_first[0], x, y), pixel(pictures[0], x, y));  // both have the same field
      }
      const auto color = [&pixel](const RgbImage& p) {
        const uint8_t* c = p.rgb.empty() ? nullptr : pixel(p, p.width / 2u, p.height / 2u);
        return c ? (c[0] << 16) | (c[1] << 8) | c[2] : 0;
      };
      std::printf("%s adaptive_deinterlacing     backend=%-8s (%ux%u) rows of another color=%u, colors %06X %06X\n",
                  ok ? "PASS" : "FAIL", renderer, pictures[0].width, pictures[0].height, others, color(pictures[0]),
                  color(pictures[1]));
      if (!ok) total_failures++;
      if (of_first.empty()) of_first = pictures;
    }
  }

  if (shard_index == 0 && (!only_scene || std::strncmp(only_scene, "texture_pack_detail", 19) == 0)) {
    GpuScene scene{"texture_pack_detail", 1, false, 0.0, 0.0, BuildDetailScene};
    scene.write_pack = WriteDetailPack;
    scene.settings = {{"ecr_TextureReplacements_PreloadTextures", "false"}};
    scene.frames = 40;
    scene.real_time = true;
    for (const char* renderer : {"OpenGL", "Vulkan"}) {
      if ((!run_gl && std::strcmp(renderer, "OpenGL") == 0) || (!run_vulkan && std::strcmp(renderer, "Vulkan") == 0)) continue;
      for (const uint32_t scale : {1u, 2u, 3u, 4u, 8u}) {
        total_checks++;
        GpuRunOptions options;
        options.renderer = renderer;
        options.resolution_scale = static_cast<int>(scale);
        options.true_color = true;
        options.settings = scene.settings;
        RgbImage got;
        uint32_t left = 0, top = 0;
        const bool drawn = CaptureScene(api, sys_dir, scene, options, &got) && FindMarker(got, scale, &left, &top) &&
                           left + 320u * scale <= got.width && top + 224u * scale <= got.height;
        uint32_t wrong[std::size(kDetailDraws)] = {}, sum = 0;
        for (size_t i = 0; drawn && i < std::size(kDetailDraws); i++) sum += wrong[i] = CountWrongDetail(got, scale, kDetailDraws[i], left, top);
        const bool ok = drawn && sum == 0;
        std::printf("%s texture_pack_detail        backend=%-8s %ux (%ux%u) wrong pixels: 4 bit %u, 8 bit %u, 16 bit %u, window %u, larger %u, copied %u %u%s\n",
                    ok ? "PASS" : "FAIL", renderer, scale, got.width, got.height, wrong[0], wrong[1], wrong[2], wrong[3], wrong[4], wrong[5], wrong[6],
                    drawn ? "" : " (not drawn)");
        if (!ok) total_failures++;
        if (!dump_dir.empty() && drawn)
          WriteRgbPng(dump_dir + "/texture_pack_detail_" + renderer + std::to_string(scale) + ".png", got.width, got.height, got.rgb.data());
      }
    }
  }

  if (shard_index == 0 && (!only_scene || std::strcmp(only_scene, "texture_pack_changes") == 0)) {
    GpuScene scene{"texture_pack_changes", 2, false, 0.0, 0.0, BuildChangesScene};
    scene.write_pack = WriteChangesPack;
    scene.settings = {{"ecr_TextureReplacements_PreloadTextures", "false"}};
    scene.frames = 96;
    scene.real_time = true;
    for (const char* renderer : {"OpenGL", "Vulkan"}) {
      if ((!run_gl && std::strcmp(renderer, "OpenGL") == 0) || (!run_vulkan && std::strcmp(renderer, "Vulkan") == 0)) continue;
      total_checks++;
      GpuRunOptions options;
      options.renderer = renderer;
      options.resolution_scale = 2;
      options.true_color = true;
      options.settings = scene.settings;
      RgbImage last;
      std::vector<RgbImage> frames;
      ChangesResult r;
      if (CaptureScene(api, sys_dir, scene, options, &last, nullptr, &frames)) r = CheckChanges(frames, 2);
      const bool ok = r.frames >= 80u && r.wrong == 0 && r.could_be != 0 && r.from_pack * 10u >= r.could_be * 9u;
      std::printf("%s texture_pack_changes       backend=%-8s %u frames, %u with another texture, %u of %u with the picture of the pack\n",
                  ok ? "PASS" : "FAIL", renderer, r.frames, r.wrong, r.from_pack, r.could_be);
      if (!ok) total_failures++;
    }
  }

  std::error_code ignored;
  std::filesystem::remove_all(sys_dir, ignored); // the core makes folders of its own in it
  if (total_checks == 0) {
    std::printf("FAIL nothing was checked\n");
    total_failures++;
  }
  if (g_core_errors > 0) {
    std::printf("FAIL %d errors from the core or GL\n", g_core_errors);
    total_failures++;
  }
  if (g_take_display_texture && run_vulkan) {
    std::printf("%d frames were the display texture itself\n", g_display_textures_taken);
    if (g_display_textures_taken == 0) {
      std::printf("FAIL the core never offered its display texture\n");
      total_failures++;
    }
  }
  if (g_lose_device > 0) std::printf("devices lost: %u\n", g_devices_lost);
  std::printf("GPU Oracle Summary: %d comparisons, %d failures\n", total_checks, total_failures);
  return total_failures == 0 ? 0 : 1;
}
