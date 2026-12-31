// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
//
// EmuCoreR ECR Headless Performance Benchmark Suite
// Measures CPU JIT, GTE/PGXP, BIOS, and Real PS1 Game throughput across:
//   - Interpreter / CachedInterpreter / Recompiler (MMap) / Recompiler + PGXP Mem / PGXP CPU
//   - Software / OpenGL ES 3.0 / Vulkan 1.0 (1x and 2x internal resolution)
// Reports: Avg ms/frame, P95 ms/frame, Wall FPS, Emulation % (vs 59.94 fps NTSC), Speedup.
//
//   --in-flight <N>       shown frames the GPU may be behind, 1 by default as in the app; the same for GL and Vulkan.
//                         With 0 each frame waits for the GPU, so that its work counts in full.
//   --loading             where the core says that the game only loads, and that the picture stands still there. With
//                         --set ecr_CDROM_FastLoading=true and the software renderer.
//   --rewind              goes back in the game at the end, state by state, then plays on from there with the same input:
//                         the memory has to be the same in each frame as it was the first time. With
//                         --set ecr_Main_Rewind=true, and --from.
//   --show-every <N>      only every Nth frame is shown, as in the app when it runs faster than the screen.
//   --present <W>x<H>     also draws each hardware frame into an image of that size, as the app does for the screen
//   --set <key>=<value>   gives the core an option
//   --only <text>         only configurations with this in their name
//   --counters            what each thread took of the CPU per frame: the time on one and the time it waited for one,
//                         cycles, instructions and what held them up. Only the measured frames count.
//   --record <file>       a simpleperf profile of the measured frames alone, with the recompiler's code as it was then in
//                         <file>.code: for each area its address and size, 8 bytes each, and the area
//   --record-event <event> what the profile counts, cpu-cycles:u if not given
//   --state               also times saving and loading a state
//
// To measure in the middle of a game, with the same buttons for every build:
//   --pack <dir>          replaces textures with those of the folder, which has one of its own for each game code
//   --from <file>         starts at this state instead of the --warmup frames. The input runs twice, and only the
//                         second time counts, when code and pipelines are there.
//   --before <N>          frames of the BIOS before that, so that pipelines compiled in the background are there, as
//                         they are by the time a player gets into a game
//   --system <dir>        keeps the core's files there, with the compiled pipelines, as between two starts of the app;
//                         without it every run is like the first after the installation
//   --script <text>       what to press, e.g. "x:30 r+x:120 -:10": buttons and for how many frames, from the start again
//                         when it ends. u d l r, x o s t, l1 l2 r1 r2, st, sel. The first digital pad.
//   --lead <text>         the same for the --warmup frames, to walk from the start of the disc into the game: the code is
//                         then as old as in a player's hands, with everything that the menus and the loading did to it
//   --to <file>           writes the state at the end
//   --sheet <file> <N>    a picture with every Nth frame, and the hash of each, to compare what two cores draw
//   --hash-every <N>      the state's hash after every Nth frame, to find where two cores part
// Two more rows show what a player would feel: SLOW has the slowest 1 % of the frames, the slowest one and where it is,
// and how many took longer than the console's. The one named "first" is from the first time, with everything still to
// be compiled. SLOWEST has its ten slowest frames.
// Each run ends with a hash of the state: it has to be the same for builds that differ only in speed.
#include "mips_emitter.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <vulkan/vulkan.h>
#include <ecr_vulkan.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdarg>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <linux/perf_event.h>
#include <mutex>
#include <string>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <unwind.h>
#include <vector>

using namespace ecr_oracle;

namespace {

struct BenchConfig {
  const char* label;
  std::string cpu_mode = "Recompiler";
  std::string fastmem_mode = "MMap";
  std::string renderer = "Software";
  bool use_thread = false;
  int resolution_scale = 1;
  bool pgxp_enable = false;
  bool pgxp_cpu = false;
  bool pgxp_depth = false;
  bool fast_boot = false;
};

struct RgbCapture {
  unsigned width = 0;
  unsigned height = 0;
  std::vector<uint8_t> rgb;
};

struct BenchOptions {
  uint32_t in_flight = 1;
  double fps = 0;  // as fast as a player sees the game, for the work of the CPU per frame; 0 is without a limit
  uint32_t show_every = 1;  // faster than the screen, the app shows only some of the frames
  uint32_t present_width = 0, present_height = 0;
  bool state = false;
  std::string only;
  uint32_t before = 0;
  uint32_t plays = 1;  // with --from: how many times the frames are played before the measured ones
  std::string from, to, sheet, system, pack;
  uint32_t sheet_every = 0;
  bool loading = false;
  bool pictures = false;
  bool rewind = false;
  bool counters = false;
  std::string record;
  std::string record_event = "cpu-cycles:u";
  uint32_t hash_every = 0;
  uint32_t stuck_after = 30;
  std::vector<std::pair<uint16_t, uint32_t>> script, lead;
  std::vector<std::pair<std::string, std::string>> overrides;
};

BenchOptions g_options;
std::atomic<uint32_t> g_progress{0};

// A phone without root shows no stacks of a program that hangs, so this one shows its own.
void PrintOwnStack(int) {
  char name[16] = {};
  FILE* comm = std::fopen(("/proc/self/task/" + std::to_string(gettid()) + "/comm").c_str(), "r");
  if (comm) { if (std::fscanf(comm, "%15[^\n]", name) != 1) name[0] = 0; std::fclose(comm); }
  std::fprintf(stderr, "STUCK thread %d %s\n", gettid(), name);
  int depth = 0;
  _Unwind_Backtrace([](_Unwind_Context* context, void* arg) {
    const uintptr_t pc = _Unwind_GetIP(context);
    int& level = *static_cast<int*>(arg);
    Dl_info info{};
    if (pc && dladdr(reinterpret_cast<void*>(pc), &info) && info.dli_fname) {
      const char* file = std::strrchr(info.dli_fname, '/');
      std::fprintf(stderr, "  #%d %s+0x%zx %s\n", level, file ? file + 1 : info.dli_fname,
                   static_cast<size_t>(pc - reinterpret_cast<uintptr_t>(info.dli_fbase)), info.dli_sname ? info.dli_sname : "");
    } else {
      std::fprintf(stderr, "  #%d %p\n", level, reinterpret_cast<void*>(pc));
    }
    return (++level < 40) ? _URC_NO_REASON : _URC_END_OF_STACK;
  }, &depth);
}

void PrintGpuState();

void WatchProgress() {
  struct sigaction action{};
  action.sa_handler = PrintOwnStack;
  action.sa_flags = SA_RESTART;
  sigaction(SIGUSR2, &action, nullptr);
  const pid_t main_thread = gettid();
  std::thread([main_thread]() {
    uint32_t last = 0, seconds = 0;
    for (;;) {
      sleep(1);
      const uint32_t now = g_progress.load(std::memory_order_relaxed);
      seconds = (now == last) ? seconds + 1 : 0;
      last = now;
      if (seconds < g_options.stuck_after) continue;
      std::fprintf(stderr, "STUCK after %u frames, nothing for %u s\n", now, seconds);
      PrintGpuState();
      std::error_code error;
      const auto show = [](pid_t thread) { syscall(SYS_tgkill, getpid(), thread, SIGUSR2); usleep(200000); };
      show(main_thread);
      for (const auto& entry : std::filesystem::directory_iterator("/proc/self/task", error)) {
        const pid_t thread = static_cast<pid_t>(std::strtol(entry.path().filename().c_str(), nullptr, 10));
        if (thread != main_thread && thread != gettid()) show(thread);
      }
      _exit(99);
    }
  }).detach();
}

uint16_t g_buttons = 0;

bool ParseScript(const char* text, std::vector<std::pair<uint16_t, uint32_t>>& script) {
  static const std::pair<const char*, unsigned> kNames[] = {
    {"x", ECR_DEVICE_ID_JOYPAD_B}, {"s", ECR_DEVICE_ID_JOYPAD_Y}, {"sel", ECR_DEVICE_ID_JOYPAD_SELECT},
    {"st", ECR_DEVICE_ID_JOYPAD_START}, {"u", ECR_DEVICE_ID_JOYPAD_UP}, {"d", ECR_DEVICE_ID_JOYPAD_DOWN},
    {"l", ECR_DEVICE_ID_JOYPAD_LEFT}, {"r", ECR_DEVICE_ID_JOYPAD_RIGHT}, {"o", ECR_DEVICE_ID_JOYPAD_A},
    {"t", ECR_DEVICE_ID_JOYPAD_X}, {"l1", ECR_DEVICE_ID_JOYPAD_L}, {"r1", ECR_DEVICE_ID_JOYPAD_R},
    {"l2", ECR_DEVICE_ID_JOYPAD_L2}, {"r2", ECR_DEVICE_ID_JOYPAD_R2}};
  std::string word;
  for (const char* c = text;; c++) {
    if (*c != ' ' && *c != '\n' && *c != '\0') { word += *c; continue; }
    if (!word.empty()) {
      const size_t colon = word.find(':');
      const uint32_t frames = (colon == std::string::npos) ? 0u : static_cast<uint32_t>(std::strtoul(word.c_str() + colon + 1, nullptr, 10));
      uint16_t buttons = 0;
      for (size_t start = 0; frames != 0u && start < colon;) {
        const size_t end = std::min(word.find('+', start), colon);
        const std::string name = word.substr(start, end - start);
        const auto it = std::find_if(std::begin(kNames), std::end(kNames), [&](const auto& n) { return name == n.first; });
        if (it != std::end(kNames)) buttons |= static_cast<uint16_t>(1u << it->second);
        else if (name != "-") { std::fprintf(stderr, "No button %s\n", name.c_str()); return false; }
        start = end + 1;
      }
      if (frames == 0u) { std::fprintf(stderr, "Not a step: %s\n", word.c_str()); return false; }
      script.emplace_back(buttons, frames);
      word.clear();
    }
    if (*c == '\0') return true;
  }
}

void PressForFrame(uint32_t frame, bool lead = false) {
  const auto& script = lead ? g_options.lead : g_options.script;
  uint32_t total = 0;
  for (const auto& [buttons, frames] : script) total += frames;
  g_buttons = 0;
  if (total == 0u) return;
  frame %= total;
  for (const auto& [buttons, frames] : script) {
    if (frame < frames) { g_buttons = buttons; return; }
    frame -= frames;
  }
}

std::vector<uint8_t> ReadWholeFile(const std::string& path) {
  std::vector<uint8_t> data;
  if (FILE* f = std::fopen(path.c_str(), "rb")) {
    uint8_t buffer[65536];
    for (size_t n; (n = std::fread(buffer, 1, sizeof(buffer), f)) > 0;) data.insert(data.end(), buffer, buffer + n);
    std::fclose(f);
  }
  return data;
}
constexpr uint32_t MAX_IN_FLIGHT = 4;

struct BenchEnv {
  std::string sys_dir;
  std::string bios_file = "bench_bios.bin";
  BenchConfig cfg{"default"};
  std::string res_scale_str = "1";
  bool capture_last = false;
  bool dump_requested = false;
  ecr_pixel_format pixel_format = ECR_PIXEL_FORMAT_RGB565;
  ecr_hw_render_callback hw_cb{};
  bool hw_requested = false;

  // EGL / GLES
  GLuint fbo = 0, color_tex = 0, depth_rb = 0;
  EGLDisplay egl_display = EGL_NO_DISPLAY;
  EGLSurface egl_surface = EGL_NO_SURFACE;
  EGLContext egl_context = EGL_NO_CONTEXT;

  // Vulkan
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

  // Frames the GPU has not finished
  uint32_t slot = 0;
  VkFence vk_fences[MAX_IN_FLIGHT] = {};
  bool vk_fence_used[MAX_IN_FLIGHT] = {};
  VkCommandBuffer vk_present_cmds[MAX_IN_FLIGHT] = {};
  VkImage vk_present_image = VK_NULL_HANDLE;
  VkDeviceMemory vk_present_mem = VK_NULL_HANDLE;
  GLsync gl_fences[MAX_IN_FLIGHT] = {};
  GLuint present_fbo = 0, present_tex = 0;

  RgbCapture capture;
};

BenchEnv* g_env = nullptr;

inline uint8_t Expand5To8(uint32_t v5) {
  return static_cast<uint8_t>((v5 << 3) | (v5 >> 2));
}

bool InitHeadlessEgl(BenchEnv& env) {
  env.egl_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if (env.egl_display == EGL_NO_DISPLAY) return false;
  EGLint major = 0, minor = 0;
  if (eglInitialize(env.egl_display, &major, &minor) != EGL_TRUE) return false;
  const EGLint cfg_attribs[] = {
    EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
    EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR,
    EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
    EGL_DEPTH_SIZE, 24, EGL_NONE
  };
  EGLConfig cfg = nullptr;
  EGLint num_cfg = 0;
  if (eglChooseConfig(env.egl_display, cfg_attribs, &cfg, 1, &num_cfg) != EGL_TRUE || num_cfg < 1) return false;
  const EGLint pb_attribs[] = {EGL_WIDTH, 1280, EGL_HEIGHT, 960, EGL_NONE};
  env.egl_surface = eglCreatePbufferSurface(env.egl_display, cfg, pb_attribs);
  if (env.egl_surface == EGL_NO_SURFACE) return false;
  const EGLint ctx_attribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  env.egl_context = eglCreateContext(env.egl_display, cfg, EGL_NO_CONTEXT, ctx_attribs);
  if (env.egl_context == EGL_NO_CONTEXT) return false;
  if (eglMakeCurrent(env.egl_display, env.egl_surface, env.egl_surface, env.egl_context) != EGL_TRUE) return false;

  glGenTextures(1, &env.color_tex);
  glBindTexture(GL_TEXTURE_2D, env.color_tex);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1280, 960, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glBindTexture(GL_TEXTURE_2D, 0);

  glGenRenderbuffers(1, &env.depth_rb);
  glBindRenderbuffer(GL_RENDERBUFFER, env.depth_rb);
  glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, 1280, 960);
  glBindRenderbuffer(GL_RENDERBUFFER, 0);

  glGenFramebuffers(1, &env.fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, env.fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, env.color_tex, 0);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, env.depth_rb);
  const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  if (g_options.present_width != 0) {
    glGenTextures(1, &env.present_tex);
    glBindTexture(GL_TEXTURE_2D, env.present_tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, static_cast<GLsizei>(g_options.present_width),
                   static_cast<GLsizei>(g_options.present_height));
    glBindTexture(GL_TEXTURE_2D, 0);
    glGenFramebuffers(1, &env.present_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, env.present_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, env.present_tex, 0);
  }
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  return status == GL_FRAMEBUFFER_COMPLETE;
}

void ShutdownHeadlessEgl(BenchEnv& env) {
  if (env.egl_display != EGL_NO_DISPLAY) {
    if (env.egl_context != EGL_NO_CONTEXT && env.egl_surface != EGL_NO_SURFACE) {
      eglMakeCurrent(env.egl_display, env.egl_surface, env.egl_surface, env.egl_context);
      for (GLsync& fence : env.gl_fences) {
        if (fence) glDeleteSync(fence);
        fence = nullptr;
      }
      if (env.present_fbo) glDeleteFramebuffers(1, &env.present_fbo);
      if (env.present_tex) glDeleteTextures(1, &env.present_tex);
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

void VkSetImage(void* handle, const struct ecr_vulkan_image* image, uint32_t, const VkSemaphore*, uint32_t) {
  auto* env = static_cast<BenchEnv*>(handle);
  if (image) { env->vk_current_image = *image; env->vk_has_image = true; }
  else { env->vk_has_image = false; }
}
uint32_t VkGetSyncIndex(void*) { return 0; }
uint32_t VkGetSyncIndexMask(void*) { return 1; }
void VkSetCommandBuffers(void*, uint32_t, const VkCommandBuffer*) {}
void VkWaitSyncIndex(void* handle) {
  auto* env = static_cast<BenchEnv*>(handle);
  if (g_options.in_flight == 0) {
    if (env->vk_ctx.queue != VK_NULL_HANDLE) {
      std::lock_guard<std::mutex> lock(env->vk_queue_mutex);
      vkQueueWaitIdle(env->vk_ctx.queue);
    }
  } else if (env->vk_fence_used[env->slot]) {
    vkWaitForFences(env->vk_ctx.device, 1, &env->vk_fences[env->slot], VK_TRUE, UINT64_MAX);
  }
}
void VkLockQueue(void* handle) { static_cast<BenchEnv*>(handle)->vk_queue_mutex.lock(); }
void VkUnlockQueue(void* handle) { static_cast<BenchEnv*>(handle)->vk_queue_mutex.unlock(); }
void VkSetSignalSemaphore(void*, VkSemaphore) {}

bool CreatePresentImage(BenchEnv& env) {
  VkImageCreateInfo ici{};
  ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  ici.imageType = VK_IMAGE_TYPE_2D;
  ici.format = VK_FORMAT_R8G8B8A8_UNORM;
  ici.extent = {g_options.present_width, g_options.present_height, 1};
  ici.mipLevels = 1;
  ici.arrayLayers = 1;
  ici.samples = VK_SAMPLE_COUNT_1_BIT;
  ici.tiling = VK_IMAGE_TILING_OPTIMAL;
  ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  if (vkCreateImage(env.vk_ctx.device, &ici, nullptr, &env.vk_present_image) != VK_SUCCESS) return false;
  VkMemoryRequirements req{};
  vkGetImageMemoryRequirements(env.vk_ctx.device, env.vk_present_image, &req);
  VkPhysicalDeviceMemoryProperties mp{};
  vkGetPhysicalDeviceMemoryProperties(env.vk_ctx.gpu, &mp);
  for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
    if (!(req.memoryTypeBits & (1u << i)) ||
        !(mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) continue;
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = i;
    return vkAllocateMemory(env.vk_ctx.device, &mai, nullptr, &env.vk_present_mem) == VK_SUCCESS &&
           vkBindImageMemory(env.vk_ctx.device, env.vk_present_image, env.vk_present_mem, 0) == VK_SUCCESS;
  }
  return false;
}

void ImageBarrier(VkCommandBuffer cmd, VkImage image, VkAccessFlags src, VkAccessFlags dst, VkImageLayout from,
                  VkImageLayout to) {
  VkImageMemoryBarrier b{};
  b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  b.srcAccessMask = src;
  b.dstAccessMask = dst;
  b.oldLayout = from;
  b.newLayout = to;
  b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = image;
  b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                       nullptr, 1, &b);
}

// Says whether the GPU still works when nothing goes on: the fences of the frames, then whether it does something new.
void PrintGpuState() {
  if (!g_env || g_env->cfg.renderer != "Vulkan" || g_env->vk_ctx.device == VK_NULL_HANDLE) return;
  const VkDevice device = g_env->vk_ctx.device;
  const auto fences = [device](const char* when) {
    for (uint32_t i = 0; i < std::max(g_options.in_flight, 1u); i++) {
      if (g_env->vk_fence_used[i])
        std::fprintf(stderr, "STUCK fence %u %s: %d (0 done, 1 not done, -4 device lost)\n", i, when, vkGetFenceStatus(device, g_env->vk_fences[i]));
    }
  };
  fences("now");
  VkFenceCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
  VkFence fence = VK_NULL_HANDLE;
  if (!g_env->vk_queue_mutex.try_lock()) { std::fprintf(stderr, "STUCK while the queue is locked\n"); return; }
  VkSubmitInfo si{};
  si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  const VkResult created = vkCreateFence(device, &info, nullptr, &fence);
  const VkResult submitted = (created == VK_SUCCESS) ? vkQueueSubmit(g_env->vk_ctx.queue, 1, &si, fence) : created;
  g_env->vk_queue_mutex.unlock();
  const VkResult waited = (submitted == VK_SUCCESS) ? vkWaitForFences(device, 1, &fence, VK_TRUE, 3000000000ull) : submitted;
  std::fprintf(stderr, "STUCK new submission: %d, its fence after 3 s: %d (2 not done)\n", submitted, waited);
  fences("after it");
}

// What the app does with a frame: it goes to the screen, and the CPU goes on until in_flight frames wait.
void FinishVulkanFrame(BenchEnv& env, unsigned width, unsigned height) {
  if (g_options.in_flight == 0 && env.vk_present_image == VK_NULL_HANDLE) return;
  const uint32_t slot = env.slot;
  if (env.vk_fence_used[slot]) {
    vkWaitForFences(env.vk_ctx.device, 1, &env.vk_fences[slot], VK_TRUE, UINT64_MAX);
    vkResetFences(env.vk_ctx.device, 1, &env.vk_fences[slot]);
  }
  VkSubmitInfo si{};
  si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  if (env.vk_present_image != VK_NULL_HANDLE && env.vk_has_image) {
    VkCommandBuffer cmd = env.vk_present_cmds[slot];
    VkCommandBufferBeginInfo cbbi{};
    cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &cbbi);
    const VkImage source = env.vk_current_image.create_info.image;
    ImageBarrier(cmd, source, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                 env.vk_current_image.image_layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    ImageBarrier(cmd, env.vk_present_image, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit blit{};
    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = {static_cast<int32_t>(width), static_cast<int32_t>(height), 1};
    blit.dstSubresource = blit.srcSubresource;
    blit.dstOffsets[1] = {static_cast<int32_t>(g_options.present_width), static_cast<int32_t>(g_options.present_height), 1};
    vkCmdBlitImage(cmd, source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, env.vk_present_image,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
    ImageBarrier(cmd, source, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                 VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, env.vk_current_image.image_layout);
    vkEndCommandBuffer(cmd);
    si.commandBufferCount = 1;
    si.pCommandBuffers = &env.vk_present_cmds[slot];
  }
  std::lock_guard<std::mutex> lock(env.vk_queue_mutex);
  const VkResult result = vkQueueSubmit(env.vk_ctx.queue, 1, &si, env.vk_fences[slot]);
  if (result != VK_SUCCESS) {
    // Its fence would never be signalled.
    std::fprintf(stderr, "[frame %u] vkQueueSubmit failed: %d\n", g_progress.load(std::memory_order_relaxed), result);
    _exit(98);
  }
  env.vk_fence_used[slot] = true;
  env.slot = (slot + 1u) % std::max(g_options.in_flight, 1u);
}

void FinishGlFrame(BenchEnv& env, unsigned width, unsigned height) {
  if (env.present_fbo) {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, env.fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, env.present_fbo);
    glDisable(GL_SCISSOR_TEST);
    glBlitFramebuffer(0, 0, static_cast<GLint>(width), static_cast<GLint>(height), 0, 0,
                      static_cast<GLint>(g_options.present_width), static_cast<GLint>(g_options.present_height),
                      GL_COLOR_BUFFER_BIT, GL_LINEAR);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
  }
  if (g_options.in_flight == 0) {
    glFinish();
    return;
  }
  GLsync& fence = env.gl_fences[env.slot];
  if (fence) {
    glClientWaitSync(fence, GL_SYNC_FLUSH_COMMANDS_BIT, UINT64_C(1000000000));
    glDeleteSync(fence);
  }
  fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
  glFlush();
  env.slot = (env.slot + 1u) % g_options.in_flight;
}

bool InitHeadlessVulkanForEnv(BenchEnv& env) {
  const VkApplicationInfo* app_info = (env.vk_negotiated && env.vk_neg.get_application_info) ?
                                      env.vk_neg.get_application_info() : nullptr;
  VkApplicationInfo fallback{};
  fallback.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
  if (!app_info) {
    fallback.pApplicationName = "EcrPerfBench";
    fallback.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
    fallback.pEngineName = "EmuCoreR";
    fallback.engineVersion = VK_MAKE_VERSION(1, 0, 0);
    fallback.apiVersion = VK_API_VERSION_1_0;
    app_info = &fallback;
  }
  VkInstanceCreateInfo ici{};
  ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
  ici.pApplicationInfo = app_info;
  if (vkCreateInstance(&ici, nullptr, &env.vk_instance) != VK_SUCCESS) return false;
  if (!env.vk_negotiated || !env.vk_neg.create_device) return false;
  if (!env.vk_neg.create_device(&env.vk_ctx, env.vk_instance, VK_NULL_HANDLE, VK_NULL_HANDLE,
                                vkGetInstanceProcAddr, nullptr, 0, nullptr, 0, nullptr)) return false;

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
  if (vkCreateCommandPool(env.vk_ctx.device, &cpci, nullptr, &env.vk_cmd_pool) != VK_SUCCESS) return false;

  VkCommandBufferAllocateInfo cbai{};
  cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
  cbai.commandPool = env.vk_cmd_pool;
  cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  cbai.commandBufferCount = 1;
  if (vkAllocateCommandBuffers(env.vk_ctx.device, &cbai, &env.vk_cmd_buf) != VK_SUCCESS) return false;
  cbai.commandBufferCount = MAX_IN_FLIGHT;
  if (vkAllocateCommandBuffers(env.vk_ctx.device, &cbai, env.vk_present_cmds) != VK_SUCCESS) return false;
  for (VkFence& fence : env.vk_fences) {
    VkFenceCreateInfo fci{};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    if (vkCreateFence(env.vk_ctx.device, &fci, nullptr, &fence) != VK_SUCCESS) return false;
  }
  return g_options.present_width == 0 || CreatePresentImage(env);
}

void CleanupVulkanOracleResources(BenchEnv& env) {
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
    for (VkFence& fence : env.vk_fences) {
      if (fence != VK_NULL_HANDLE) vkDestroyFence(env.vk_ctx.device, fence, nullptr);
      fence = VK_NULL_HANDLE;
    }
    std::fill(std::begin(env.vk_fence_used), std::end(env.vk_fence_used), false);
    if (env.vk_present_image != VK_NULL_HANDLE) vkDestroyImage(env.vk_ctx.device, env.vk_present_image, nullptr);
    if (env.vk_present_mem != VK_NULL_HANDLE) vkFreeMemory(env.vk_ctx.device, env.vk_present_mem, nullptr);
    env.vk_present_image = VK_NULL_HANDLE;
    env.vk_present_mem = VK_NULL_HANDLE;
    if (env.vk_cmd_pool != VK_NULL_HANDLE) {
      vkDestroyCommandPool(env.vk_ctx.device, env.vk_cmd_pool, nullptr);
      env.vk_cmd_pool = VK_NULL_HANDLE;
    }
  }
}

void DestroyVulkanInstance(BenchEnv& env) {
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

bool ReadbackVulkanFrame(BenchEnv& env, unsigned width, unsigned height) {
  if (!env.vk_has_image || env.vk_current_image.create_info.image == VK_NULL_HANDLE) return false;
  const VkDeviceSize byte_size = static_cast<VkDeviceSize>(width) * height * 4u;
  if (env.vk_staging_buf == VK_NULL_HANDLE || env.vk_staging_size < byte_size) {
    if (env.vk_staging_buf) vkDestroyBuffer(env.vk_ctx.device, env.vk_staging_buf, nullptr);
    if (env.vk_staging_mem) vkFreeMemory(env.vk_ctx.device, env.vk_staging_mem, nullptr);
    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = byte_size;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(env.vk_ctx.device, &bci, nullptr, &env.vk_staging_buf) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(env.vk_ctx.device, env.vk_staging_buf, &req);
    VkPhysicalDeviceMemoryProperties mp{};
    vkGetPhysicalDeviceMemoryProperties(env.vk_ctx.gpu, &mp);
    uint32_t idx = UINT32_MAX;
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
      if ((req.memoryTypeBits & (1u << i)) &&
          (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) {
        idx = i;
        if (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) break;
      }
    }
    if (idx == UINT32_MAX) return false;
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = idx;
    if (vkAllocateMemory(env.vk_ctx.device, &mai, nullptr, &env.vk_staging_mem) != VK_SUCCESS) return false;
    if (vkBindBufferMemory(env.vk_ctx.device, env.vk_staging_buf, env.vk_staging_mem, 0) != VK_SUCCESS) return false;
    env.vk_staging_size = byte_size;
  }

  std::lock_guard<std::mutex> lock(env.vk_queue_mutex);
  vkQueueWaitIdle(env.vk_ctx.queue);
  vkResetCommandBuffer(env.vk_cmd_buf, 0);
  VkCommandBufferBeginInfo cbbi{};
  cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(env.vk_cmd_buf, &cbbi);

  const VkImage img = env.vk_current_image.create_info.image;
  const VkImageLayout old_layout = env.vk_current_image.image_layout;
  VkImageMemoryBarrier b1{};
  b1.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  b1.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
  b1.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  b1.oldLayout = old_layout;
  b1.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  b1.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b1.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b1.image = img;
  b1.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vkCmdPipelineBarrier(env.vk_cmd_buf, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b1);
  VkBufferImageCopy region{};
  region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.imageExtent = {width, height, 1};
  vkCmdCopyImageToBuffer(env.vk_cmd_buf, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                         env.vk_staging_buf, 1, &region);
  b1.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  b1.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  b1.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  b1.newLayout = old_layout;
  vkCmdPipelineBarrier(env.vk_cmd_buf, VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b1);
  vkEndCommandBuffer(env.vk_cmd_buf);

  VkSubmitInfo si{};
  si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  si.commandBufferCount = 1;
  si.pCommandBuffers = &env.vk_cmd_buf;
  vkQueueSubmit(env.vk_ctx.queue, 1, &si, VK_NULL_HANDLE);
  vkQueueWaitIdle(env.vk_ctx.queue);

  void* mapped = nullptr;
  if (vkMapMemory(env.vk_ctx.device, env.vk_staging_mem, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) return false;
  VkMappedMemoryRange rng{};
  rng.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
  rng.memory = env.vk_staging_mem;
  rng.size = VK_WHOLE_SIZE;
  vkInvalidateMappedMemoryRanges(env.vk_ctx.device, 1, &rng);
  const auto* rgba = static_cast<const uint8_t*>(mapped);
  const bool is_bgr = (env.vk_current_image.create_info.format == VK_FORMAT_B8G8R8A8_UNORM);
  env.capture.width = width;
  env.capture.height = height;
  env.capture.rgb.resize(static_cast<size_t>(width) * height * 3u);
  for (size_t i = 0; i < static_cast<size_t>(width) * height; i++) {
    env.capture.rgb[i * 3u + 0u] = rgba[i * 4u + (is_bgr ? 2u : 0u)];
    env.capture.rgb[i * 3u + 1u] = rgba[i * 4u + 1u];
    env.capture.rgb[i * 3u + 2u] = rgba[i * 4u + (is_bgr ? 0u : 2u)];
  }
  vkUnmapMemory(env.vk_ctx.device, env.vk_staging_mem);
  return true;
}

// What the core says went wrong, with the frame.
void LogErrors(ecr_log_level level, const char* format, ...) {
  if (level < ECR_LOG_ERROR) return;
  va_list args;
  va_start(args, format);
  std::fprintf(stderr, "[frame %u] ", g_progress.load(std::memory_order_relaxed));
  std::vfprintf(stderr, format, args);
  va_end(args);
}

bool EnvironmentCallback(unsigned command, void* data) {
  switch (command) {
    case ECR_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
    case ECR_ENVIRONMENT_GET_SAVE_DIRECTORY:
      *static_cast<const char**>(data) = g_env->sys_dir.c_str();
      return true;
    case ECR_ENVIRONMENT_GET_LOG_INTERFACE:
      static_cast<ecr_log_callback*>(data)->log = LogErrors;
      return true;
    case ECR_ENVIRONMENT_GET_VARIABLE: {
      auto* var = static_cast<ecr_variable*>(data);
      const std::string key(var->key ? var->key : "");
      const char* val = nullptr;
      for (const auto& [name, value] : g_options.overrides) {
        if (key == name) {
          var->value = value.c_str();
          return true;
        }
      }
      if (key == "ecr_GPU_Renderer") val = g_env->cfg.renderer.c_str();
      else if (key == "ecr_GPU_UseThread") val = g_env->cfg.use_thread ? "true" : "false";
      else if (key == "ecr_GPU_ResolutionScale") val = g_env->res_scale_str.c_str();
      else if (key == "ecr_GPU_TextureFilter") val = "Nearest";
      else if (key == "ecr_GPU_MSAA") val = "1";
      else if (key == "ecr_GPU_PGXPEnable") val = g_env->cfg.pgxp_enable ? "true" : "false";
      else if (key == "ecr_GPU_PGXPKeepWithSoftware") val = "true";  // PGXP is off in the software renderer otherwise
      else if (key == "ecr_GPU_PGXPCPU") val = g_env->cfg.pgxp_cpu ? "true" : "false";
      else if (key == "ecr_GPU_PGXPCulling") val = "true";
      else if (key == "ecr_GPU_PGXPTextureCorrection") val = "true";
      else if (key == "ecr_GPU_PGXPPreserveProjFP") val = "true";
      else if (key == "ecr_GPU_PGXPDepthBuffer") val = g_env->cfg.pgxp_depth ? "true" : "false";
      else if (key == "ecr_CPU_ExecutionMode") val = g_env->cfg.cpu_mode.c_str();
      else if (key == "ecr_CPU_RecompilerBlockLinking") val = "true";
      else if (key == "ecr_CPU_RecompilerICache") val = "false";
      else if (key == "ecr_CPU_RecompilerMemoryExceptions") val = "false";
      else if (key == "ecr_CPU_FastmemMode") val = g_env->cfg.fastmem_mode.c_str();
      else if (key == "ecr_Console_Region") val = "NTSC-U";
      else if (key == "ecr_BIOS_PathNTSCU") val = g_env->bios_file.c_str();
      else if (key == "ecr_BIOS_PathNTSCJ") val = g_env->bios_file.c_str();
      else if (key == "ecr_BIOS_PathPAL") val = g_env->bios_file.c_str();
      else if (key == "ecr_BIOS_PatchFastBoot") val = g_env->cfg.fast_boot ? "true" : "false";
      else if (key == "ecr_MemoryCards_Card1Type" || key == "ecr_MemoryCards_Card2Type") val = "None";
      else if (key == "ecr_Main_ApplyGameSettings") val = "false";
      else if (key == "ecr_CDROM_ReadThread") val = "false";
      else if (key == "ecr_Audio_FastHook") val = "true";
      // A hash of compressed data says nothing when a single unimportant byte differs. HashState() masks those.
      else if (key == "ecr_Main_SaveStateCompression" && !g_options.state) val = "Uncompressed";
      var->value = val;
      return val != nullptr;
    }
    case ECR_ENVIRONMENT_GET_VARIABLE_UPDATE:
      *static_cast<bool*>(data) = false;
      return true;
    case ECR_ENVIRONMENT_GET_CAN_DUPE:
      *static_cast<bool*>(data) = true;
      return true;
    case ECR_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE:
      *static_cast<int*>(data) = ECR_AV_ENABLE_AUDIO |
                                 ((g_progress.load(std::memory_order_relaxed) % g_options.show_every == 0u) ? ECR_AV_ENABLE_VIDEO : 0);
      return true;
    case ECR_ENVIRONMENT_SET_PIXEL_FORMAT:
      g_env->pixel_format = *static_cast<const ecr_pixel_format*>(data);
      return true;
    case ECR_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
      if (!data) return false;
      if (g_env->cfg.renderer == "Vulkan") { *static_cast<unsigned*>(data) = ECR_HW_CONTEXT_VULKAN; return true; }
      if (g_env->cfg.renderer == "OpenGL") { *static_cast<unsigned*>(data) = ECR_HW_CONTEXT_OPENGLES_VERSION; return true; }
      return false;
    case ECR_ENVIRONMENT_SET_HW_RENDER: {
      if (!data) return false;
      auto* cb = static_cast<ecr_hw_render_callback*>(data);
      if (g_env->cfg.renderer == "OpenGL") {
        cb->get_proc_address = [](const char* sym) -> ecr_proc_address_t {
          return reinterpret_cast<ecr_proc_address_t>(eglGetProcAddress(sym));
        };
        cb->get_current_framebuffer = []() -> uintptr_t { return static_cast<uintptr_t>(g_env->fbo); };
        cb->depth = true;
        g_env->hw_cb = *cb;
        g_env->hw_requested = true;
        return true;
      }
      if (g_env->cfg.renderer == "Vulkan") {
        g_env->hw_cb = *cb;
        g_env->hw_requested = true;
        return true;
      }
      return false;
    }
    case ECR_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE: {
      if (!data || g_env->cfg.renderer != "Vulkan") return false;
      g_env->vk_neg = *static_cast<const ecr_hw_render_context_negotiation_interface_vulkan*>(data);
      g_env->vk_negotiated = true;
      return true;
    }
    case ECR_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
      if (!data || g_env->cfg.renderer != "Vulkan" || g_env->vk_ctx.device == VK_NULL_HANDLE) return false;
      *static_cast<const ecr_hw_render_interface**>(data) =
        reinterpret_cast<const ecr_hw_render_interface*>(&g_env->vk_iface);
      return true;
    case ECR_ENVIRONMENT_SET_SYSTEM_AV_INFO:
    case ECR_ENVIRONMENT_SET_GEOMETRY:
    case ECR_ENVIRONMENT_SET_SUPPORT_NO_GAME:
    case ECR_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
    case ECR_ENVIRONMENT_SET_CONTROLLER_INFO:
    case ECR_ENVIRONMENT_SET_CORE_OPTIONS_V2:
    case ECR_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL:
    case ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY:
    case ECR_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK:
    case ECR_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE:
    case ECR_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE:
      return true;
    default:
      return false;
  }
}

void VideoCallback(const void* data, unsigned width, unsigned height, size_t pitch) {
  if (!g_env) return;
  if (data == ECR_HW_FRAME_BUFFER_VALID && width != 0 && height != 0) {
    if (g_env->cfg.renderer == "Vulkan") FinishVulkanFrame(*g_env, width, height);
    else FinishGlFrame(*g_env, width, height);
  }
  if (!g_env->capture_last || !g_env->dump_requested || !data || width == 0 || height == 0) return;

  if (data == ECR_HW_FRAME_BUFFER_VALID) {
    if (g_env->cfg.renderer == "Vulkan") {
      ReadbackVulkanFrame(*g_env, width, height);
      return;
    }
    glFinish();
    glBindFramebuffer(GL_READ_FRAMEBUFFER, g_env->fbo);
    std::vector<uint8_t> rgba(static_cast<size_t>(width) * height * 4u, 0u);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height),
                 GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    g_env->capture.width = width;
    g_env->capture.height = height;
    g_env->capture.rgb.resize(static_cast<size_t>(width) * height * 3u);
    for (unsigned y = 0; y < height; y++) {
      const unsigned sy = g_env->hw_cb.bottom_left_origin ? (height - 1u - y) : y;
      const uint8_t* sr = rgba.data() + static_cast<size_t>(sy) * width * 4u;
      uint8_t* dr = g_env->capture.rgb.data() + static_cast<size_t>(y) * width * 3u;
      for (unsigned x = 0; x < width; x++) {
        dr[x * 3u + 0u] = sr[x * 4u + 0u];
        dr[x * 3u + 1u] = sr[x * 4u + 1u];
        dr[x * 3u + 2u] = sr[x * 4u + 2u];
      }
    }
    return;
  }

  g_env->capture.width = width;
  g_env->capture.height = height;
  g_env->capture.rgb.resize(static_cast<size_t>(width) * height * 3u);
  const auto* src = static_cast<const uint8_t*>(data);
  for (unsigned y = 0; y < height; y++) {
    const uint8_t* srow = src + y * pitch;
    uint8_t* drow = g_env->capture.rgb.data() + static_cast<size_t>(y) * width * 3u;
    if (g_env->pixel_format == ECR_PIXEL_FORMAT_XRGB8888) {
      for (unsigned x = 0; x < width; x++) {
        const uint32_t px = *reinterpret_cast<const uint32_t*>(srow + x * 4u);
        drow[x * 3u + 0u] = static_cast<uint8_t>((px >> 16) & 0xFFu);
        drow[x * 3u + 1u] = static_cast<uint8_t>((px >> 8) & 0xFFu);
        drow[x * 3u + 2u] = static_cast<uint8_t>(px & 0xFFu);
      }
    } else if (g_env->pixel_format == ECR_PIXEL_FORMAT_0RGB1555) {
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
}

constexpr double CONSOLE_FRAME_MS = 1000.0 / 59.94;

struct SlowFrames {
  double p99_ms = 0.0, max_ms = 0.0;
  std::vector<std::pair<uint32_t, double>> slowest_frames;
  uint32_t max_frame = 0, over = 0, twice_median = 0;
  bool valid = false;

  explicit SlowFrames(const std::vector<double>& frame_ms = {}) {
    if (frame_ms.empty()) return;
    valid = true;
    std::vector<double> sorted = frame_ms;
    std::sort(sorted.begin(), sorted.end());
    const size_t slowest = std::max<size_t>(sorted.size() / 100u, 1u);
    for (size_t i = sorted.size() - slowest; i < sorted.size(); i++) p99_ms += sorted[i] / static_cast<double>(slowest);
    const double median = sorted[sorted.size() / 2u];
    const double tenth = sorted[sorted.size() - std::min<size_t>(sorted.size(), 10u)];
    for (size_t i = 0; i < frame_ms.size(); i++) {
      if (frame_ms[i] > max_ms) { max_ms = frame_ms[i]; max_frame = static_cast<uint32_t>(i); }
      over += frame_ms[i] > CONSOLE_FRAME_MS;
      if (frame_ms[i] >= tenth) slowest_frames.emplace_back(static_cast<uint32_t>(i), frame_ms[i]);
      twice_median += frame_ms[i] > 2.0 * median;
    }
  }
};

// The same for two cores that ran the same: without the fields of the CPU that hold what its last instruction left
// behind, which the recompiler doesn't keep up and nobody reads between two frames.
uint64_t HashState(std::vector<uint8_t> state) {
  static constexpr uint8_t kCpu[] = {3, 0, 0, 0, 'C', 'P', 'U'};
  static constexpr size_t kFirst = 207, kEnd = 235;  // next_instruction to next_load_delay_value in CPU::DoState()
  const auto cpu = std::search(state.begin(), state.end(), std::begin(kCpu), std::end(kCpu));
  if (static_cast<size_t>(state.end() - cpu) < kEnd) return 0;  // compressed
  std::fill(cpu + kFirst, cpu + kEnd, uint8_t{0});
  uint64_t hash = 0;
  for (const uint8_t byte : state) hash = (hash ^ byte) * 0x100000001B3ULL;
  return hash;
}

struct BenchStats {
  bool ok = false;
  bool skipped = false;
  double total_ms = 0.0;
  double avg_ms = 0.0;
  double p95_ms = 0.0;
  double fps = 0.0;
  double thread_cpu_ms = 0.0, process_cpu_ms = 0.0;  // of a frame; what is left of the first one is waiting
  double save_ms = 0.0, load_ms = 0.0;
  uint64_t state_hash = 0;
  SlowFrames slow, slow_first;
  RgbCapture last_frame;
};

double CpuMs(clockid_t clock) {
  timespec t{};
  clock_gettime(clock, &t);
  return static_cast<double>(t.tv_sec) * 1e3 + static_cast<double>(t.tv_nsec) * 1e-6;
}

// The CPU's own counters of all threads, in user code only.
class ThreadCounters {
 public:
  void Start() {
    for (const auto& entry : std::filesystem::directory_iterator("/proc/self/task")) {
      Thread thread;
      const std::string tid = entry.path().filename().string();
      std::ifstream(entry.path() / "comm") >> thread.name;
      thread.times = (entry.path() / "schedstat").string();
      std::ifstream(thread.times) >> thread.on_cpu >> thread.waited;
      for (size_t i = 0; i < std::size(kEvents); i++) {
        perf_event_attr attr{};
        attr.size = sizeof(attr);
        attr.type = kEvents[i].type;
        attr.config = kEvents[i].config;
        attr.exclude_kernel = 1;
        attr.exclude_hv = 1;
        attr.read_format = PERF_FORMAT_TOTAL_TIME_ENABLED | PERF_FORMAT_TOTAL_TIME_RUNNING;
        thread.fds[i] = static_cast<int>(syscall(__NR_perf_event_open, &attr, std::stoi(tid), -1, -1, 0));
      }
      m_threads.push_back(thread);
    }
  }
  void Print(uint32_t frames) {
    std::printf("COUNTERS a frame     ms on CPU  ms for one  k cycles  k instr.  IPC | a thousand instructions:");
    for (size_t i = 2; i < std::size(kEvents); i++) std::printf(" %s", kEvents[i].name);
    std::printf("\n");
    for (Thread& thread : m_threads) {
      double value[std::size(kEvents)] = {};
      for (size_t i = 0; i < std::size(kEvents); i++) {
        uint64_t data[3] = {};  // count, time enabled, time running
        if (thread.fds[i] >= 0 && read(thread.fds[i], data, sizeof(data)) == sizeof(data) && data[2] != 0u)
          value[i] = static_cast<double>(data[0]) * static_cast<double>(data[1]) / static_cast<double>(data[2]);
        if (thread.fds[i] >= 0) close(thread.fds[i]);
      }
      if (value[0] / frames < 5000.0) continue;
      uint64_t on_cpu = 0, waited = 0;
      std::ifstream(thread.times) >> on_cpu >> waited;
      std::printf("COUNTERS %-16s %9.2f %11.2f %9.0f %9.0f %5.2f |", thread.name.c_str(), static_cast<double>(on_cpu - thread.on_cpu) / frames / 1e6,
                  static_cast<double>(waited - thread.waited) / frames / 1e6, value[0] / frames / 1e3, value[1] / frames / 1e3,
                  value[1] / value[0]);
      for (size_t i = 2; i < std::size(kEvents); i++)
        std::printf(" %*.1f", static_cast<int>(std::strlen(kEvents[i].name)), value[i] / value[1] * 1000.0);
      std::printf("\n");
    }
    m_threads.clear();
  }

 private:
  struct Event { const char* name; uint32_t type; uint64_t config; };
  static constexpr Event kEvents[] = {
    {"cycles", PERF_TYPE_HARDWARE, PERF_COUNT_HW_CPU_CYCLES}, {"instructions", PERF_TYPE_HARDWARE, PERF_COUNT_HW_INSTRUCTIONS},
    {"wrong-branches", PERF_TYPE_RAW, 0x10}, {"code-misses", PERF_TYPE_RAW, 0x01}, {"data-misses", PERF_TYPE_RAW, 0x03},
    {"frontend-stalls", PERF_TYPE_RAW, 0x23}, {"backend-stalls", PERF_TYPE_RAW, 0x24}};
  struct Thread { std::string name, times; uint64_t on_cpu = 0, waited = 0; int fds[std::size(kEvents)]; };
  std::vector<Thread> m_threads;
};

void WriteGeneratedCode(const std::string& name) {
  std::ofstream out(name, std::ios::binary);
  std::ifstream maps("/proc/self/maps");
  for (std::string line; std::getline(maps, line);) {
    unsigned long start = 0, end = 0;
    char access[5] = {}, path[256] = {};
    const int fields = std::sscanf(line.c_str(), "%lx-%lx %4s %*s %*s %*s %255s", &start, &end, access, path);
    if (fields < 3 || access[0] != 'r' || access[2] != 'x' || path[0] == '/' || std::strcmp(path, "[vdso]") == 0) continue;
    const char* const code = reinterpret_cast<const char*>(start);
    uint64_t size = end - start;
    while (size >= 4096u && std::all_of(code + size - 4096u, code + size, [](char c) { return c == 0; })) size -= 4096u;
    const uint64_t header[2] = {start, size};
    if (size == 0u) continue;
    out.write(reinterpret_cast<const char*>(header), sizeof(header));
    out.write(code, static_cast<std::streamsize>(size));
  }
}

BenchStats RunBenchmark(EcrApi& api, const std::string& sys_dir, const std::string& bios_name,
                        const std::string& game_path, const BenchConfig& cfg,
                        uint32_t warmup_frames, uint32_t measure_frames, bool want_dump) {
  BenchStats st;
  if (std::strstr(cfg.label, g_options.only.c_str()) == nullptr) {
    st.skipped = true;
    return st;
  }
  BenchEnv env;
  env.sys_dir = sys_dir;
  env.bios_file = bios_name;
  env.cfg = cfg;
  env.res_scale_str = std::to_string(cfg.resolution_scale);
  env.dump_requested = want_dump || g_options.sheet_every != 0u || g_options.loading || g_options.pictures;
  g_env = &env;

  const bool is_gl = (cfg.renderer == "OpenGL");
  const bool is_vk = (cfg.renderer == "Vulkan");
  if (is_gl && !InitHeadlessEgl(env)) { g_env = nullptr; return st; }

  api.ecr_set_environment(EnvironmentCallback);
  api.ecr_set_video_refresh(VideoCallback);
  api.ecr_set_audio_sample([](int16_t, int16_t) {});
  // Sound may come from another thread, but never while a state is saved, which is when the sum is looked at.
  static uint64_t sound_hash;
  sound_hash = 0xCBF29CE484222325ull;
  if (g_options.hash_every != 0u) {
    api.ecr_set_audio_sample_batch([](const int16_t* data, size_t n) {
      for (size_t i = 0; i < n * 2; i++) sound_hash = (sound_hash ^ static_cast<uint16_t>(data[i])) * 0x100000001B3ull;
      return n;
    });
  } else {
    api.ecr_set_audio_sample_batch([](const int16_t*, size_t n) { return n; });
  }
  api.ecr_set_input_poll([]() {});
  api.ecr_set_input_state([](unsigned port, unsigned device, unsigned, unsigned id) {
    return static_cast<int16_t>((port == 0 && device == ECR_DEVICE_JOYPAD && id < 16) ? ((g_buttons >> id) & 1) : 0);
  });

  api.ecr_init();
  ecr_game_info gi{};
  gi.path = game_path.empty() ? nullptr : game_path.c_str();
  if (!api.ecr_load_game(game_path.empty() ? nullptr : &gi)) {
    api.ecr_deinit();
    ShutdownHeadlessEgl(env);
    g_env = nullptr;
    return st;
  }

  if (is_gl) {
    if (!env.hw_requested || !env.hw_cb.context_reset) {
      api.ecr_unload_game(); api.ecr_deinit(); ShutdownHeadlessEgl(env); g_env = nullptr; return st;
    }
    eglMakeCurrent(env.egl_display, env.egl_surface, env.egl_surface, env.egl_context);
    env.hw_cb.context_reset();
  } else if (is_vk) {
    if (!env.hw_requested || !env.vk_negotiated || !InitHeadlessVulkanForEnv(env) || !env.hw_cb.context_reset) {
      CleanupVulkanOracleResources(env); api.ecr_unload_game(); api.ecr_deinit();
      DestroyVulkanInstance(env); g_env = nullptr; return st;
    }
    env.hw_cb.context_reset();
  }

  const auto state_size = reinterpret_cast<size_t (*)()>(dlsym(api.handle, "ecr_serialize_size"));
  const auto save_state = reinterpret_cast<bool (*)(void*, size_t)>(dlsym(api.handle, "ecr_serialize"));
  const auto load_state = reinterpret_cast<bool (*)(const void*, size_t)>(dlsym(api.handle, "ecr_unserialize"));
  const auto run_frame = [&](uint32_t f, bool capture, bool lead = false) {
    PressForFrame(f, lead);
    env.capture_last = capture;
    api.ecr_run();
    g_progress.fetch_add(1, std::memory_order_relaxed);
  };
  if (!g_options.from.empty()) {
    std::vector<uint8_t> state = ReadWholeFile(g_options.from);
    const bool found = !state.empty();
    state.resize(std::max(state.size(), state_size()));  // written without the empty end
    for (uint32_t f = 0; f < std::max(g_options.before, 1u); f++) run_frame(0, false);
    bool loaded = found && load_state(state.data(), state.size());
    if (g_options.sheet_every == 0u) {
      // --plays: the same frames again and again, for what goes wrong only now and then at one place of a game
      for (uint32_t play = 1; loaded && play < g_options.plays; play++) {
        for (uint32_t f = 0; f < measure_frames; f++) run_frame(f, false);
        loaded = load_state(state.data(), state.size());
      }
      std::vector<double> first_ms;
      for (uint32_t f = 0; loaded && f < measure_frames; f++) {
        const auto f0 = std::chrono::steady_clock::now();
        run_frame(f, false);
        first_ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - f0).count());
      }
      st.slow_first = SlowFrames(first_ms);
      loaded = loaded && load_state(state.data(), state.size());
    }
    if (!loaded) {
      // Numbers of something else than the game must not look like those of the game.
      std::fprintf(stderr, "ERR the state %s does not load\n", g_options.from.c_str());
      std::error_code ignored;
      if (g_options.system.empty()) std::filesystem::remove_all(sys_dir, ignored);
      std::_Exit(1);
    }
  } else {
    for (uint32_t f = 0; f < warmup_frames; f++) run_frame(f, false, !g_options.lead.empty());
  }

  // Pictures of 256x192, six in a row.
  constexpr uint32_t SHEET_COLUMNS = 6, SHEET_WIDTH = 256, SHEET_HEIGHT = 192;
  const uint32_t sheet_count = (g_options.sheet_every != 0u) ? measure_frames / g_options.sheet_every : 0u;
  const uint32_t sheet_rows = (sheet_count + SHEET_COLUMNS - 1u) / SHEET_COLUMNS;
  std::vector<uint8_t> sheet(static_cast<size_t>(sheet_rows) * SHEET_HEIGHT * SHEET_COLUMNS * SHEET_WIDTH * 3u);

  const auto is_loading = reinterpret_cast<bool (*)()>(dlsym(api.handle, "EmuCoreRIsLoading"));
  uint32_t loading_frames = 0, moving_frames = 0, loading_since = 0;
  std::vector<uint8_t> last_picture;
  const auto get_picture_count = reinterpret_cast<uint32_t (*)()>(dlsym(api.handle, "EmuCoreRGetGamePictureCount"));
  uint32_t first_picture_count = 0, changed_pictures = 0;

  const auto get_memory = reinterpret_cast<void* (*)(unsigned)>(dlsym(api.handle, "ecr_get_memory_data"));
  const auto get_memory_size = reinterpret_cast<size_t (*)(unsigned)>(dlsym(api.handle, "ecr_get_memory_size"));
  const auto hash_ram = [&]() {
    const auto* ram = static_cast<const uint8_t*>(get_memory(ECR_MEMORY_SYSTEM_RAM));
    uint64_t hash = 0;
    for (size_t i = 0; i < get_memory_size(ECR_MEMORY_SYSTEM_RAM); i += sizeof(uint64_t)) {
      uint64_t value;
      std::memcpy(&value, ram + i, sizeof(value));
      hash = (hash ^ value) * 0x100000001B3ULL;
      hash ^= hash >> 32;
    }
    return hash;
  };
  std::vector<uint64_t> ram_hashes;

  std::vector<double> frame_ms;
  frame_ms.reserve(measure_frames);
  ThreadCounters counters;
  if (g_options.counters) counters.Start();
  pid_t recorder = -1;
  if (!g_options.record.empty()) {
    const std::string pid = std::to_string(getpid());
    recorder = fork();
    if (recorder == 0) {
      execlp("simpleperf", "simpleperf", "record", "-e", g_options.record_event.c_str(), "-f", "4000", "-p", pid.c_str(), "-o", g_options.record.c_str(), nullptr);
      _exit(1);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
  }
  const double thread_cpu = CpuMs(CLOCK_THREAD_CPUTIME_ID), process_cpu = CpuMs(CLOCK_PROCESS_CPUTIME_ID);
  const auto t0 = std::chrono::steady_clock::now();
  for (uint32_t f = 0; f < measure_frames; f++) {
    const bool for_sheet = sheet_count != 0u && (f + 1u) % g_options.sheet_every == 0u;
    PressForFrame(f);
    const bool capture = env.dump_requested && ((f + 1u == measure_frames) || for_sheet || g_options.loading || g_options.pictures);
    if (env.capture_last != capture) api.SyncRenderer();
    env.capture_last = capture;
    if (g_options.fps > 0) std::this_thread::sleep_until(t0 + std::chrono::duration<double>(f / g_options.fps));
    const auto f0 = std::chrono::steady_clock::now();
    api.ecr_run();
    const auto f1 = std::chrono::steady_clock::now();
    frame_ms.push_back(std::chrono::duration<double, std::milli>(f1 - f0).count());
    if (capture) api.SyncRenderer();
    g_progress.fetch_add(1, std::memory_order_relaxed);
    if (g_options.hash_every != 0u && (f + 1u) % g_options.hash_every == 0u) {
      std::vector<uint8_t> state(state_size());
      if (save_state(state.data(), state.size())) {
        while (!state.empty() && state.back() == 0u) state.pop_back();
        std::printf("AT %u %016llX sound %016llX\n", f + 1u, static_cast<unsigned long long>(HashState(state)),
                    static_cast<unsigned long long>(sound_hash));
      }
    }
    if (g_options.rewind) ram_hashes.push_back(hash_ram());
    if (g_options.pictures && get_picture_count) {
      // What has changed on the screen, against what the core says.
      if (env.capture.rgb != last_picture) changed_pictures++;
      last_picture = env.capture.rgb;
      if (f == 0u) first_picture_count = get_picture_count();
      if (f == 0u) changed_pictures = 0;
    }
    if (g_options.loading && is_loading) {
      // A change in the frame that ends the loading is what ends it.
      const bool loading = is_loading();
      const bool moved = env.capture.rgb != last_picture;
      last_picture = env.capture.rgb;
      if (loading && loading_since == 0u) loading_since = f + 1u;
      if (loading) loading_frames++;
      if (loading && moved) {
        moving_frames++;
        std::printf("MOVED at %u while loading\n", f + 1u);
      }
      if (loading_since != 0u && (!loading || f + 1u == measure_frames)) {
        std::printf("LOADING %u to %u\n", loading_since, f + (loading ? 1u : 0u));
        loading_since = 0;
      }
    }
    if (for_sheet && !env.capture.rgb.empty()) {
      uint64_t hash = 0xCBF29CE484222325ULL;
      for (const uint8_t byte : env.capture.rgb) hash = (hash ^ byte) * 0x100000001B3ULL;
      std::printf("PICTURE %u %ux%u %016llX\n", f + 1u, env.capture.width, env.capture.height, static_cast<unsigned long long>(hash));
      const uint32_t index = (f + 1u) / g_options.sheet_every - 1u;
      uint8_t* out = sheet.data() + (static_cast<size_t>(index / SHEET_COLUMNS) * SHEET_HEIGHT * SHEET_COLUMNS + index % SHEET_COLUMNS) * SHEET_WIDTH * 3u;
      for (uint32_t y = 0; y < SHEET_HEIGHT; y++) {
        for (uint32_t x = 0; x < SHEET_WIDTH; x++) {
          const size_t src = (static_cast<size_t>(y * env.capture.height / SHEET_HEIGHT) * env.capture.width + x * env.capture.width / SHEET_WIDTH) * 3u;
          std::memcpy(out + (static_cast<size_t>(y) * SHEET_COLUMNS * SHEET_WIDTH + x) * 3u, env.capture.rgb.data() + src, 3u);
        }
      }
    }
  }
  if (g_options.pictures) {
    std::printf("PICTURES: %u new ones by the core, %u by comparing, in %u frames\n",
                get_picture_count ? get_picture_count() - first_picture_count : 0u, changed_pictures, measure_frames - 1u);
  }
  if (g_options.loading) {
    std::printf("%s: loading in %u of %u frames, the picture moved in %u of them\n",
                (is_loading && moving_frames == 0u) ? "PASS" : "FAIL", loading_frames, measure_frames, moving_frames);
  }
  if (g_options.rewind) {
    // As in system.cpp.
    constexpr uint32_t FRAMES_BETWEEN_STATES = 30, FRAMES_PER_STATE = 6, FRAMES_TO_DRAW = 4;
    const auto set_rewinding = reinterpret_cast<void (*)(bool)>(dlsym(api.handle, "EmuCoreRSetRewinding"));
    uint32_t checked = 0, wrong = 0, steps = 0;
    const auto run = [&](uint32_t f) {
      PressForFrame(f);
      api.ecr_run();
      if (f < measure_frames) {
        checked++;
        if (hash_ram() != ram_hashes[f] && wrong++ < 5u) std::printf("frame %u differs after %u states\n", f + 1u, steps);
      }
    };
    uint32_t at = measure_frames / FRAMES_BETWEEN_STATES * FRAMES_BETWEEN_STATES;
    if (set_rewinding) {
      set_rewinding(true);
      double worst = 0.0;
      while (at >= FRAMES_BETWEEN_STATES * 2u && steps < 8u) {
        if (steps != 0u) at -= FRAMES_BETWEEN_STATES;
        steps++;
        const auto s0 = std::chrono::steady_clock::now();
        for (uint32_t i = 0; i < FRAMES_TO_DRAW; i++) run(at + i);
        worst = std::max(worst, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - s0).count());
        for (uint32_t i = FRAMES_TO_DRAW; i < FRAMES_PER_STATE; i++) api.ecr_run();
      }
      set_rewinding(false);
      for (uint32_t f = at + FRAMES_TO_DRAW; f < measure_frames; f++) run(f);
      // In a game that runs, the memory is another one in nearly every frame.
      std::vector<uint64_t> different = ram_hashes;
      std::sort(different.begin(), different.end());
      different.erase(std::unique(different.begin(), different.end()), different.end());
      std::printf("%s: %u states back, %u of %u frames differ, up to %.2f ms for a state with its frames\n",
                  (steps > 1u && checked > 0u && wrong == 0u && different.size() > ram_hashes.size() / 2u) ? "PASS" : "FAIL", steps, wrong, checked, worst);
    } else {
      std::printf("FAIL: the core has no EmuCoreRSetRewinding\n");
    }
  }
  if (g_options.counters) counters.Print(measure_frames); // while the GPU thread is still there
  api.PauseRenderer();
  if (is_gl) glFinish();
  else if (is_vk && env.vk_ctx.queue != VK_NULL_HANDLE) vkQueueWaitIdle(env.vk_ctx.queue);
  const auto t1 = std::chrono::steady_clock::now();
  if (recorder > 0) {
    kill(recorder, SIGINT);
    waitpid(recorder, nullptr, 0);
    WriteGeneratedCode(g_options.record + ".code");
  }
  api.ResumeRenderer();
  st.thread_cpu_ms = (CpuMs(CLOCK_THREAD_CPUTIME_ID) - thread_cpu) / measure_frames;
  st.process_cpu_ms = (CpuMs(CLOCK_PROCESS_CPUTIME_ID) - process_cpu) / measure_frames;

  if (sheet_rows != 0u) WriteRgbPng(g_options.sheet, SHEET_COLUMNS * SHEET_WIDTH, sheet_rows * SHEET_HEIGHT, sheet.data());
  if (!g_options.from.empty() || !g_options.to.empty()) {
    std::vector<uint8_t> state(state_size());
    if (save_state(state.data(), state.size())) {
      while (!state.empty() && state.back() == 0u) state.pop_back();
      st.state_hash = HashState(state);
      if (FILE* f = g_options.to.empty() ? nullptr : std::fopen(g_options.to.c_str(), "wb")) {
        std::fwrite(state.data(), 1, state.size(), f);
        std::fclose(f);
      }
    }
  }

  if (g_options.state) {
    const auto size = state_size;
    const auto save = save_state;
    const auto load = load_state;
    std::vector<uint8_t> state(size ? size() : 0u);
    constexpr int TIMES = 10;
    for (int i = 0; i < TIMES && save && load; i++) {
      const auto s0 = std::chrono::steady_clock::now();
      const bool saved = save(state.data(), state.size());
      const auto s1 = std::chrono::steady_clock::now();
      if (!saved || !load(state.data(), state.size())) {
        std::fprintf(stderr, "saving or loading a state failed\n");
        break;
      }
      const auto s2 = std::chrono::steady_clock::now();
      st.save_ms += std::chrono::duration<double, std::milli>(s1 - s0).count() / TIMES;
      st.load_ms += std::chrono::duration<double, std::milli>(s2 - s1).count() / TIMES;
      api.ecr_run();
    }
  }

  api.PauseRenderer();
  if (is_gl) {
    if (env.hw_cb.context_destroy) env.hw_cb.context_destroy();
    api.ecr_unload_game(); api.ecr_deinit(); ShutdownHeadlessEgl(env);
  } else if (is_vk) {
    CleanupVulkanOracleResources(env);
    if (env.hw_cb.context_destroy) env.hw_cb.context_destroy();
    api.ecr_unload_game(); api.ecr_deinit(); DestroyVulkanInstance(env);
  } else {
    api.ecr_unload_game(); api.ecr_deinit();
  }
  api.ResumeRenderer();

  st.total_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
  st.avg_ms = st.total_ms / static_cast<double>(measure_frames);
  st.fps = (static_cast<double>(measure_frames) * 1000.0) / st.total_ms;
  st.slow = SlowFrames(frame_ms);
  std::sort(frame_ms.begin(), frame_ms.end());
  st.p95_ms = frame_ms[std::min(frame_ms.size() - 1u, static_cast<size_t>(frame_ms.size() * 0.95))];
  st.last_frame = std::move(env.capture);
  st.ok = true;
  g_env = nullptr;
  return st;
}

void PrintRow(const char* workload, const BenchConfig& cfg, uint32_t frames,
              const BenchStats& st, double base_fps) {
  if (st.skipped) return;
  if (!st.ok) {
    std::printf("ERR  %-22s %-28s FAILED\n", workload, cfg.label);
    return;
  }
  const double pct = (st.fps / 59.94) * 100.0;
  const double speedup = (base_fps > 0.0) ? (st.fps / base_fps) : 1.0;
  std::printf("BENCH %-21s %-28s %4u fr | %6.2f ms (p95 %6.2f) | %7.1f FPS (%6.0f%%) | %5.2fx\n",
              workload, cfg.label, frames, st.avg_ms, st.p95_ms, st.fps, pct, speedup);
  std::printf("CPU %-22s %-28s frame thread %5.2f ms, waits %5.2f ms | whole process %5.2f ms\n", workload, cfg.label,
              st.thread_cpu_ms, st.avg_ms - st.thread_cpu_ms, st.process_cpu_ms);
  for (const auto& [name, slow] : {std::pair("", &st.slow), std::pair(" first", &st.slow_first)}) {
    if (!slow->valid) continue;
    std::printf("SLOW %-21s %-28s slowest 1%% %6.2f ms | longest %6.2f ms at %4u | %u over 16.7 ms | %u over twice the median%s\n",
                workload, cfg.label, slow->p99_ms, slow->max_ms, slow->max_frame, slow->over, slow->twice_median, name);
  }
  if (st.slow_first.valid) {
    std::printf("SLOWEST %s first:", workload);
    for (const auto& [frame, ms] : st.slow_first.slowest_frames) std::printf(" %u:%.1f", frame, ms);
    std::printf("\n");
  }
  if (st.state_hash != 0u) std::printf("HASH %-21s %-28s %016llX\n", workload, cfg.label, static_cast<unsigned long long>(st.state_hash));
  if (g_options.state) std::printf("STATE %-21s %-28s save %6.2f ms | load %6.2f ms\n", workload, cfg.label, st.save_ms, st.load_ms);
}

void BuildCpuAluKernel(BiosBuilder& b) {
  b.Seek(0x0u); b.J(0xBFC00400u); b.Nop();
  b.Seek(0x400u);
  b.Li32(S0, 0x80020000u);
  b.Li32(S1, 0x12345678u);
  b.Li32(T0, 1u);
  b.Li32(T1, 2u);
  b.Li32(T2, 3u);
  b.Li32(T3, 0x9E3779B9u);

  // Hot tight ALU + shift + RAM read/write inner loop repeated forever (driven for N frames)
  BiosBuilder::Label outer, inner;
  b.Bind(outer);
  b.Li32(S2, 500u);
  b.Bind(inner);
  b.Addu(T0, T0, T1);
  b.Xor(T1, T1, T3);
  b.Sll(T4, T0, 5);
  b.Srl(T5, T1, 7);
  b.Subu(T2, T4, T5);
  b.Sw(T2, 0, S0);
  b.Lw(T6, 0, S0);
  b.Addiu(S2, S2, -1);
  b.Bne(S2, ZERO, inner);
  b.Addu(T0, T0, T6);  // branch delay slot does useful work + exercises load delay timing
  b.Beq(ZERO, ZERO, outer);
  b.Nop();
  b.HaltLoop();
}

void BuildGte3DKernel(BiosBuilder& b) {
  b.Seek(0x0u); b.J(0xBFC00400u); b.Nop();
  b.Seek(0x400u);
  b.Li32(T0, 0x40400000u);  // CU2=1
  b.Mtc0(T0, 12u);
  b.Nop();

  b.Li32(S0, 0x80020000u);
  b.SwImm32(0x80020000u, 0xFF800050u);
  b.SwImm32(0x80020004u, 0x00000040u);
  b.SwImm32(0x80020008u, 0x0060FF90u);
  b.SwImm32(0x8002000Cu, 0x00000050u);
  b.SwImm32(0x80020010u, 0x00300040u);
  b.SwImm32(0x80020014u, 0x00000060u);

  auto SetCtrl = [&](uint32_t r, uint32_t v) { b.Li32(T0, v); b.Ctc2(T0, r); };
  SetCtrl(0u, 0x03200E00u); SetCtrl(1u, 0xFD400000u); SetCtrl(2u, 0x01800D00u);
  SetCtrl(3u, 0xFB000400u); SetCtrl(4u, 0x00000E80u);
  SetCtrl(7u, 520u); SetCtrl(24u, 160u << 16); SetCtrl(25u, 120u << 16); SetCtrl(26u, 220u);
  b.Nop();

  BiosBuilder::Label loop;
  b.Bind(loop);
  b.Lwc2(0u, 0, S0); b.Lwc2(1u, 4, S0);
  b.Lwc2(2u, 8, S0); b.Lwc2(3u, 12, S0);
  b.Lwc2(4u, 16, S0); b.Lwc2(5u, 20, S0);
  b.Nop();
  b.GteCmd(0x0280030u);  // RTPT
  b.GteCmd(0x1400006u);  // NCLIP
  b.GteCmd(0x158002Du);  // AVSZ3
  b.Mfc2(V0, 24u);       // MAC0
  b.Swc2(12u, 32, S0);   // SXY0 -> RAM
  b.Swc2(13u, 36, S0);   // SXY1 -> RAM
  b.Swc2(14u, 40, S0);   // SXY2 -> RAM
  b.Lw(T1, 32, S0);
  b.Lw(T2, 36, S0);
  b.Nop();
  b.Addu(V1, T1, T2);
  b.Beq(ZERO, ZERO, loop);
  b.Sw(V1, 44, S0);
}

bool CopyFile(const std::string& src, const std::string& dst) {
  FILE* in = std::fopen(src.c_str(), "rb");
  if (!in) return false;
  FILE* out = std::fopen(dst.c_str(), "wb");
  if (!out) { std::fclose(in); return false; }
  std::vector<uint8_t> buf(64 * 1024);
  size_t n = 0;
  while ((n = std::fread(buf.data(), 1, buf.size(), in)) > 0) std::fwrite(buf.data(), 1, n, out);
  std::fclose(in);
  std::fclose(out);
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  setvbuf(stderr, nullptr, _IONBF, 0);

  if (argc < 2) {
    std::fprintf(stderr, "Usage: %s <libecr_android.so> [--bios <path>] [--game <name=cue>]... [--game-frames <N>] [--warmup <N>] [--dump-dir <dir>] [--skip-interp] [--games-only]\n"
                         "  [--in-flight <N>] [--show-every <N>] [--fps <N>] [--present <W>x<H>] [--set <key>=<value>]... [--only <text>] [--state] [--loading] [--rewind]\n"
                         "  [--from <state>] [--to <state>] [--script <buttons:frames ...>] [--sheet <png> <N>] [--hash-every <N>] [--stuck-after <seconds>]\n", argv[0]);
    return 2;
  }

  std::string bios_path;
  struct GameArg { std::string label; std::string path; };
  std::vector<GameArg> games;
  std::string dump_dir;
  bool skip_interp = false;
  bool games_only = false;
  uint32_t game_frames = 360u, warmup_frames = 560u;

  for (int i = 2; i < argc; i++) {
    if (std::strcmp(argv[i], "--bios") == 0 && i + 1 < argc) bios_path = argv[++i];
    else if (std::strcmp(argv[i], "--dump-dir") == 0 && i + 1 < argc) dump_dir = argv[++i];
    else if (std::strcmp(argv[i], "--skip-interp") == 0) skip_interp = true;
    else if (std::strcmp(argv[i], "--game-frames") == 0 && i + 1 < argc) {
      game_frames = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
      if (game_frames < 60u) game_frames = 60u;
    } else if (std::strcmp(argv[i], "--game") == 0 && i + 1 < argc) {
      std::string s = argv[++i];
      auto eq = s.find('=');
      if (eq != std::string::npos) games.push_back({s.substr(0, eq), s.substr(eq + 1)});
      else games.push_back({"game", s});
    }
    else if (std::strcmp(argv[i], "--warmup") == 0 && i + 1 < argc) warmup_frames = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
    else if (std::strcmp(argv[i], "--games-only") == 0) games_only = true;
    else if (std::strcmp(argv[i], "--state") == 0) g_options.state = true;
    else if (std::strcmp(argv[i], "--loading") == 0) g_options.loading = true;
    else if (std::strcmp(argv[i], "--pictures") == 0) g_options.pictures = true;
    else if (std::strcmp(argv[i], "--rewind") == 0) g_options.rewind = true;
    else if (std::strcmp(argv[i], "--counters") == 0) g_options.counters = true;
    else if (std::strcmp(argv[i], "--record") == 0 && i + 1 < argc) g_options.record = argv[++i];
    else if (std::strcmp(argv[i], "--record-event") == 0 && i + 1 < argc) g_options.record_event = argv[++i];
    else if (std::strcmp(argv[i], "--before") == 0 && i + 1 < argc) g_options.before = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
    else if (std::strcmp(argv[i], "--system") == 0 && i + 1 < argc) g_options.system = argv[++i];
    else if (std::strcmp(argv[i], "--pack") == 0 && i + 1 < argc) g_options.pack = argv[++i];
    else if (std::strcmp(argv[i], "--from") == 0 && i + 1 < argc) g_options.from = argv[++i];
    else if (std::strcmp(argv[i], "--to") == 0 && i + 1 < argc) g_options.to = argv[++i];
    else if (std::strcmp(argv[i], "--plays") == 0 && i + 1 < argc) g_options.plays = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
    else if (std::strcmp(argv[i], "--script") == 0 && i + 1 < argc) { if (!ParseScript(argv[++i], g_options.script)) return 2; }
    else if (std::strcmp(argv[i], "--lead") == 0 && i + 1 < argc) { if (!ParseScript(argv[++i], g_options.lead)) return 2; }
    else if (std::strcmp(argv[i], "--sheet") == 0 && i + 2 < argc) {
      g_options.sheet = argv[++i];
      g_options.sheet_every = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
    }
    else if (std::strcmp(argv[i], "--hash-every") == 0 && i + 1 < argc) g_options.hash_every = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
    else if (std::strcmp(argv[i], "--stuck-after") == 0 && i + 1 < argc) g_options.stuck_after = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
    else if (std::strcmp(argv[i], "--only") == 0 && i + 1 < argc) g_options.only = argv[++i];
    else if (std::strcmp(argv[i], "--in-flight") == 0 && i + 1 < argc)
      g_options.in_flight = std::min<uint32_t>(static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10)), MAX_IN_FLIGHT);
    else if (std::strcmp(argv[i], "--fps") == 0 && i + 1 < argc) g_options.fps = std::strtod(argv[++i], nullptr);
    else if (std::strcmp(argv[i], "--show-every") == 0 && i + 1 < argc)
      g_options.show_every = std::max<uint32_t>(static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10)), 1u);
    else if (std::strcmp(argv[i], "--present") == 0 && i + 1 < argc &&
             std::sscanf(argv[i + 1], "%ux%u", &g_options.present_width, &g_options.present_height) == 2) i++;
    else if (std::strcmp(argv[i], "--set") == 0 && i + 1 < argc && std::strchr(argv[i + 1], '=')) {
      const std::string option = argv[++i];
      g_options.overrides.emplace_back(option.substr(0, option.find('=')), option.substr(option.find('=') + 1));
    }
    else {
      std::fprintf(stderr, "Unknown option %s\n", argv[i]);
      return 2;
    }
  }

  EcrApi api;
  if (!api.Load(argv[1])) return 2;
  if (!g_options.pack.empty()) {
    const auto set_path = reinterpret_cast<void (*)(const char*)>(dlsym(api.handle, "EmuCoreRSetTextureReplacementsPathOverride"));
    if (!set_path) { std::fprintf(stderr, "ERR no texture packs in this core\n"); return 2; }
    set_path(g_options.pack.c_str());
    g_options.overrides.emplace_back("ecr_TextureReplacements_EnableVRAMWriteReplacements", "true");
  }
  if (g_options.stuck_after != 0) WatchProgress();

  // Without its disc or state a game would silently be the console's menu, which is several times faster.
  for (const auto& game : games) {
    if (access(game.path.c_str(), R_OK) == 0) continue;
    std::fprintf(stderr, "ERR no game %s\n", game.path.c_str());
    return 1;
  }
  if (!g_options.from.empty() && access(g_options.from.c_str(), R_OK) != 0) {
    std::fprintf(stderr, "ERR no state %s\n", g_options.from.c_str());
    return 1;
  }

  char tmp_template[] = "/data/local/tmp/ecr-perf-bench-XXXXXX";
  char* tmp_dir = g_options.system.empty() ? mkdtemp(tmp_template) : g_options.system.data();
  if (!tmp_dir) { std::perror("mkdtemp"); return 2; }
  const std::string sys_dir(tmp_dir);
  const std::string synth_bios = sys_dir + "/bench_bios.bin";

  std::printf("=== EmuCoreR ECR Headless Performance Benchmark ===\n");
  std::printf("frames in flight: %u, presented at %ux%u\n", g_options.in_flight, g_options.present_width, g_options.present_height);

  const std::vector<BenchConfig> cpu_cfgs = {
    {"Interp_SW",         "Interpreter",       "Disabled", "Software", false, 1, false, false, false},
    {"Cached_SW",         "CachedInterpreter", "Disabled", "Software", false, 1, false, false, false},
    {"JIT_MMap_SW",       "Recompiler",        "MMap",     "Software", false, 1, false, false, false},
    {"JIT_LUT_SW",        "Recompiler",        "LUT",      "Software", false, 1, false, false, false},
    {"JIT_PGXP_Mem_SW",   "Recompiler",        "MMap",     "Software", false, 1, true,  false, false},
    {"JIT_PGXP_CPU_SW",   "Recompiler",        "MMap",     "Software", false, 1, true,  true,  false},
  };

  // 1. CPU ALU/Mem kernel
  if (!games_only) {
    BiosBuilder b;
    BuildCpuAluKernel(b);
    b.WriteFile(synth_bios);
    double base_fps = 0.0;
    for (const auto& c : cpu_cfgs) {
      if (skip_interp && c.cpu_mode == "Interpreter") continue;
      auto st = RunBenchmark(api, sys_dir, "bench_bios.bin", "", c, 15, 60, false);
      if (base_fps == 0.0 && st.ok) base_fps = st.fps;
      PrintRow("synth_cpu_alu_mem", c, 60, st, base_fps);
    }
  }

  // 2. GTE 3D transform + PGXP load-delay kernel
  if (!games_only) {
    BiosBuilder b;
    BuildGte3DKernel(b);
    b.WriteFile(synth_bios);
    double base_fps = 0.0;
    for (const auto& c : cpu_cfgs) {
      if (skip_interp && c.cpu_mode == "Interpreter") continue;
      auto st = RunBenchmark(api, sys_dir, "bench_bios.bin", "", c, 15, 60, false);
      if (base_fps == 0.0 && st.ok) base_fps = st.fps;
      PrintRow("synth_gte_3d_pgxp", c, 60, st, base_fps);
    }
  }

  // 3. Real BIOS + Real PS1 Games
  if (!bios_path.empty() && CopyFile(bios_path, synth_bios)) {
    const std::vector<BenchConfig> bios_cfgs = {
      {"Cached_SW",         "CachedInterpreter", "Disabled", "Software", false, 1, false, false, false},
      {"JIT_MMap_SW",       "Recompiler",        "MMap",     "Software", false, 1, false, false, false},
      {"JIT_MMap_GL_1x",    "Recompiler",        "MMap",     "OpenGL",   false, 1, false, false, false},
      {"JIT_MMap_VK_1x",    "Recompiler",        "MMap",     "Vulkan",   false, 1, false, false, false},
      {"JIT_PGXP_CPU_VK_2x","Recompiler",        "MMap",     "Vulkan",   false, 2, true,  true,  false},
    };
    double base_fps = 0.0;
    for (const auto& c : bios_cfgs) {
      if (games_only) break;
      auto st = RunBenchmark(api, sys_dir, "bench_bios.bin", "", c, 30, 150, !dump_dir.empty());
      if (base_fps == 0.0 && st.ok) base_fps = st.fps;
      PrintRow("real_bios_boot", c, 150, st, base_fps);
      if (!dump_dir.empty() && st.ok && !st.last_frame.rgb.empty() &&
          std::strcmp(c.label, "JIT_PGXP_CPU_VK_2x") == 0) {
        WriteRgbPng(dump_dir + "/real_bios_boot_vk_2x_pgxp.png", st.last_frame.width, st.last_frame.height,
                    st.last_frame.rgb.data());
      }
    }

    const std::vector<BenchConfig> game_cfgs = {
      {"Cached_SW_1x",       "CachedInterpreter", "Disabled", "Software", false, 1, false, false, false},
      {"JIT_MMap_SW_1x",     "Recompiler", "MMap", "Software", false, 1, false, false, false},
      {"JIT_MMap_SW_Thr_1x", "Recompiler", "MMap", "Software", true,  1, false, false, false},
      {"JIT_MMap_GL_1x",     "Recompiler", "MMap", "OpenGL",   false, 1, false, false, false},
      {"JIT_MMap_GL_2x",     "Recompiler", "MMap", "OpenGL",   false, 2, false, false, false},
      {"JIT_PGXP_M_GL_2x",   "Recompiler", "MMap", "OpenGL",   false, 2, true,  false, false},
      {"JIT_PGXP_C_GL_2x",   "Recompiler", "MMap", "OpenGL",   false, 2, true,  true,  false},
      {"JIT_MMap_VK_1x",     "Recompiler", "MMap", "Vulkan",   false, 1, false, false, false},
      {"JIT_MMap_VK_2x",     "Recompiler", "MMap", "Vulkan",   false, 2, false, false, false},
      {"JIT_PGXP_M_VK_2x",   "Recompiler", "MMap", "Vulkan",   false, 2, true,  false, false},
      {"JIT_PGXP_C_VK_2x",   "Recompiler", "MMap", "Vulkan",   false, 2, true,  true,  false},
    };
    for (const auto& g : games) {
      double g_base = 0.0;
      for (auto c : game_cfgs) {
        c.fast_boot = true;
        auto st = RunBenchmark(api, sys_dir, "bench_bios.bin", g.path, c, warmup_frames, game_frames, !dump_dir.empty());
        if (g_base == 0.0 && st.ok) g_base = st.fps;
        PrintRow(g.label.c_str(), c, game_frames, st, g_base);
        if (!dump_dir.empty() && st.ok && !st.last_frame.rgb.empty() &&
            (!g_options.only.empty() || std::strcmp(c.label, "JIT_MMap_SW_1x") == 0 ||
             std::strcmp(c.label, "JIT_PGXP_C_GL_2x") == 0 ||
             std::strcmp(c.label, "JIT_PGXP_C_VK_2x") == 0)) {
          WriteRgbPng(dump_dir + "/" + g.label + "_" + c.label + ".png",
                      st.last_frame.width, st.last_frame.height, st.last_frame.rgb.data());
        }
      }
    }
  }

  std::error_code ignored;
  if (g_options.system.empty()) std::filesystem::remove_all(sys_dir, ignored); // the core makes folders of its own in it
  return 0;
}
