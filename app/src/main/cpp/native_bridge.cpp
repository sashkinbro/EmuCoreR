// SPDX-FileCopyrightText: 2026 SBRO
// SPDX-License-Identifier: GPL-3.0-or-later
//
// EmuCoreR libecr frontend for the ECR PlayStation 1 core (derived from SwanStation).
//
// The core is linked directly (libecr_android.so) and driven
// through its C interface (ecr_api.h). This file owns:
//   * environment negotiation (options, directories, logging, AV info),
//   * software framebuffer presentation into an ANativeWindow,
//   * PCM capture from ecr_audio_sample_batch, see audio_output.h,
//   * controller state forwarding into ecr_input_state,
//   * save-state (ecr_serialize) file IO.
//
// Hardware renderers (OpenGL ES / Vulkan) are negotiated through
// ECR_ENVIRONMENT_SET_HW_RENDER. When the frontend cannot provide a context
// the core transparently falls back to its software renderer.

#include <jni.h>

#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>

#include <sys/system_properties.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "ecr_api.h"
#include "android_adpf.h"
#include "audio_output.h"
#include "jni_string.h"
#include "shader_chain.h"
#include "vulkan_frontend.h"
#include "archive_disc.h"
#include "native_crash_handler.h"
#include "renderer_pause.h"
#include "software_frame.h"
#include "window_frame_rate.h"

#if defined(EMUCORER_HAVE_LIBRASHADER)
#include <librashader.h>

extern "C" void EmuCoreR_ResetGLProgramCache();
#endif

namespace vulkan = emucorer::vulkan;
namespace crash = emucorer::crash;

#define LOG_TAG "EmuCoreR"
#ifndef NDEBUG
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#else
#define LOGI(...) ((void)0)
#endif
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

// ---------------------------------------------------------------------------
// Core option keys understood by the ECR (libecr) PlayStation 1 core.
// ---------------------------------------------------------------------------
namespace option_key {
constexpr const char* kRenderer = "ecr_GPU_Renderer";
constexpr const char* kAspectRatio = "ecr_Display_AspectRatio";
constexpr const char* kBiosNtscJ = "ecr_BIOS_PathNTSCJ";
constexpr const char* kBiosNtscU = "ecr_BIOS_PathNTSCU";
constexpr const char* kBiosPal = "ecr_BIOS_PathPAL";
}  // namespace option_key

// The core only recognizes the DualShock subclass of ECR_DEVICE_ANALOG; the
// bare ECR_DEVICE_ANALOG value is unknown to it and disconnects the port.
#define ECR_DEVICE_PS_DUALSHOCK ECR_DEVICE_SUBCLASS(ECR_DEVICE_ANALOG, 0)

// GTK/desktop style renderer integer used by the Kotlin layer.
namespace core_renderer {
constexpr int kSoftware = 0;
constexpr int kVulkan = 1;
constexpr int kOpenGl = 2;
}  // namespace core_renderer

namespace {

// PlayStation memory card image geometry (128 KiB = 1024 frames of 128 bytes).
constexpr size_t kMemoryCardSize = 128 * 1024;
constexpr size_t kMemoryCardFrameSize = 128;

uint8_t MemoryCardFrameChecksum(const uint8_t* frame) {
    uint8_t checksum = frame[0];
    for (size_t i = 1; i < kMemoryCardFrameSize - 1; i++) checksum ^= frame[i];
    return checksum;
}

/** Builds a formatted card identical to the core's MemoryCardImage::Format. */
std::vector<uint8_t> BuildFormattedMemoryCard() {
    std::vector<uint8_t> data(kMemoryCardSize, 0xFF);
    // First block: header, directory and broken-sector list (16 frames).
    for (size_t frame = 0; frame < 16; frame++) {
        uint8_t* fptr = data.data() + frame * kMemoryCardFrameSize;
        std::fill_n(fptr, kMemoryCardFrameSize, uint8_t(0x00));
        if (frame == 0) {
            fptr[0] = 'M';
            fptr[1] = 'C';
        } else {
            fptr[0] = 0xA0;  // free directory entry
            fptr[8] = 0xFF;
            fptr[9] = 0xFF;
        }
        fptr[0x7F] = MemoryCardFrameChecksum(fptr);
    }
    for (size_t frame = 16; frame < 36; frame++) {
        uint8_t* fptr = data.data() + frame * kMemoryCardFrameSize;
        std::fill_n(fptr, kMemoryCardFrameSize, uint8_t(0x00));
        fptr[0] = 0xFF;
        fptr[1] = 0xFF;
        fptr[2] = 0xFF;
        fptr[3] = 0xFF;
        fptr[8] = 0xFF;
        fptr[9] = 0xFF;
        fptr[0x7F] = MemoryCardFrameChecksum(fptr);
    }
    for (size_t frame = 36; frame < 63; frame++) {
        uint8_t* fptr = data.data() + frame * kMemoryCardFrameSize;
        std::fill_n(fptr, kMemoryCardFrameSize, uint8_t(0x00));
    }
    // Write test frame mirrors the header frame.
    std::memcpy(data.data() + 63 * kMemoryCardFrameSize, data.data(), kMemoryCardFrameSize);
    return data;
}

constexpr uint32_t kSaveStateMagic = 0x43435544;
constexpr size_t kSaveStateHeaderSize = 216;

uint32_t LoadLe32(const uint8_t* data) {
    return static_cast<uint32_t>(data[0]) | (static_cast<uint32_t>(data[1]) << 8) |
           (static_cast<uint32_t>(data[2]) << 16) | (static_cast<uint32_t>(data[3]) << 24);
}

size_t SerializedStatePayloadSize(const uint8_t* data, size_t size) {
    constexpr size_t kCompressionTypeField = 200;
    constexpr size_t kCompressedSizeField = 204;
    constexpr size_t kUncompressedSizeField = 208;
    constexpr size_t kDataOffsetField = 212;
    if (size < kSaveStateHeaderSize || LoadLe32(data) != kSaveStateMagic) return size;

    const uint32_t compression_type = LoadLe32(data + kCompressionTypeField);
    const uint32_t compressed_size = LoadLe32(data + kCompressedSizeField);
    const uint32_t uncompressed_size = LoadLe32(data + kUncompressedSizeField);
    const uint32_t data_offset = LoadLe32(data + kDataOffsetField);
    const uint64_t payload_size =
        static_cast<uint64_t>(compression_type == 0 ? uncompressed_size : compressed_size);
    if (data_offset < kSaveStateHeaderSize || payload_size == 0) return size;

    const uint64_t total_size = static_cast<uint64_t>(data_offset) + payload_size;
    if (total_size > size) return size;

    return static_cast<size_t>(total_size);
}

// ---------------------------------------------------------------------------
// Frontend state. The ECR core is a process singleton, so this state is
// global and only accessed from the emulation thread plus short JNI calls.
// ---------------------------------------------------------------------------
struct FrontendState {
    std::mutex mutex;
    // Serialises ecr_init/ecr_deinit/ecr_load_game. Never taken by the
    // environment callback, so core-initiated environment queries cannot
    // deadlock against a caller that owns [mutex].
    std::mutex core_mutex;

    // Directories handed to the core through the environment callback.
    std::string system_dir;
    std::string save_dir;
    std::string core_assets_dir;

    // Presentation surface.
    ANativeWindow* window = nullptr;
    int requested_renderer = core_renderer::kSoftware;
    int current_window_width = 0;
    int current_window_height = 0;
    // Bumped on every attach/detach so the frame thread can rebuild its EGL
    // surface on the correct thread.
    uint32_t window_generation = 0;
    // Rate the game is shown at, 0 while it is paused or runs without a limit.
    std::atomic<float> window_frame_rate{0.0f};
    // Something changed how the last frame looks, and a paused game makes no new one.
    std::atomic<bool> redraw_wanted{false};
    bool redrawing = false;  // only the frame thread uses these two, and the renderer while a frame is redrawn
    bool redrawn = false;

    // Core options (overrides only). GET_VARIABLE falls back to the core default
    // when a key is absent, which is what we want for untouched settings.
    std::unordered_map<std::string, std::string> options;
    // The core gets pointers to option values and directories, and reads them after the lock is released. The text
    // they point to stays here, where nothing changes or moves it.
    std::unordered_set<std::string> strings_given_to_core;
    // Set whenever an option changes after boot so the core re-reads them
    // through GET_VARIABLE_UPDATE on its next frame.
    std::atomic<bool> options_dirty{false};

    // Last frame geometry reported by the core.
    unsigned frame_width = 0;
    unsigned frame_height = 0;
    unsigned present_source_width = 0;
    unsigned present_source_height = 0;

    // Presentation aspect ratio taken from the core's AV info. The core is
    // only queried when it announces new geometry or when an option that can
    // alter the frame aspect changes, instead of on every presented frame.
    // Written by the thread that runs the core, while the renderer has nothing to do, and read by others with the lock.
    double aspect_ratio = 4.0 / 3.0;
    double frames_per_second = 60.0;
    std::atomic<bool> av_info_refresh_pending{true};

    // Software frame format requested through SET_PIXEL_FORMAT.
    int pixel_format = ECR_PIXEL_FORMAT_0RGB1555;

    // Frontend frame skip: 0 = present every rendered frame.
    std::atomic<int> frame_skip{0};

    // Display crop in source pixels, trimmed before aspect-ratio scaling.
    std::atomic<int> crop_left{0};
    std::atomic<int> crop_top{0};
    std::atomic<int> crop_right{0};
    std::atomic<int> crop_bottom{0};

    // Input: active-high bitmask per port plus analog axes.
    std::atomic<uint16_t> pad_buttons[2]{{0xFFFF}, {0xFFFF}};
    std::atomic<int16_t> pad_analog[2][4]{};  // lx, ly, rx, ry in -32768..32767
    std::atomic<bool> pad_analog_mode[2]{{false}, {false}};

    std::atomic<bool> core_initialized{false};
    std::atomic<bool> game_loaded{false};

    // Rumble latched from the core, read back by the UI.
    std::atomic<uint8_t> rumble_strong[2]{{0}, {0}};
    std::atomic<uint8_t> rumble_weak[2]{{0}, {0}};
};

FrontendState g_frontend;

// Call with g_frontend.mutex held.
const char* StringForCoreLocked(const std::string& value) {
    return g_frontend.strings_given_to_core.insert(value).first->c_str();
}

// The window with a reference to it, or null. The caller releases it.
ANativeWindow* AcquireWindow() {
    std::lock_guard<std::mutex> lock(g_frontend.mutex);
    if (g_frontend.window != nullptr) ANativeWindow_acquire(g_frontend.window);
    return g_frontend.window;
}

// ---------------------------------------------------------------------------
// OpenGL ES hardware renderer state. Created and changed on the frame worker
// thread while the renderer is paused, and used by the thread that draws, which
// has the EGL context in between.
// ---------------------------------------------------------------------------
struct GlRenderState {
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLConfig config = nullptr;
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface surface = EGL_NO_SURFACE;
    ecr_hw_render_callback* callback = nullptr;
    bool pending = false;
    bool ready = false;
    bool failed = false;
    int swap_failures = 0;
    bool has_window = false;  // else [surface] is a small one off the screen, which only keeps the context usable
    uint32_t window_generation = 0;

    // Offscreen framebuffer the core renders into. The frontend then blits the
    // active region to the window, scaled and letterboxed.
    GLuint fbo = 0;
    GLuint fbo_texture = 0;
    GLsizei fbo_width = 0;
    GLsizei fbo_height = 0;
};

GlRenderState g_gl;
std::atomic<bool> g_gl_context_lost{false};  // the thread that draws finds out

// Frontend post-processing effect selected from the RetroArch shader preset.
// 0 = off, 1 = CRT, 2 = LCD, 3 = sharp bilinear, 4 = nearest, 5 = bilinear.
std::atomic<int> g_shader_effect{0};

struct GlEffectState {
    GLuint program = 0;
    GLuint vao = 0;
    GLint u_dst_rect = -1;
    GLint u_src_rect = -1;
    GLint u_out_size = -1;
    GLint u_effect = -1;
    GLint u_texture = -1;
    bool failed = false;
};

GlEffectState g_gl_effect;

#if defined(EMUCORER_HAVE_LIBRASHADER)
struct GlShaderChainState {
    void* chain = nullptr;
    std::string preset;
    uint64_t generation = 0;
    uint64_t history = 0;
    bool failed = false;
    uint64_t frame_count = 0;
    GLuint input_texture = 0;
    GLuint input_fbo = 0;
    GLsizei input_width = 0;
    GLsizei input_height = 0;
    GLuint target_texture = 0;
    GLuint target_fbo = 0;
    GLsizei target_width = 0;
    GLsizei target_height = 0;
};

GlShaderChainState g_gl_chain;

const void* GlShaderChainLoader(const char* name) {
    return reinterpret_cast<const void*>(eglGetProcAddress(name));
}

void ReportGlShaderChainError(const char* what, libra_error_t err) {
    char* message = nullptr;
    if (libra_error_write(err, &message) == 0 && message != nullptr) {
        LOGE("librashader GL: %s failed: %s", what, message);
        libra_error_free_string(&message);
    } else {
        LOGE("librashader GL: %s failed (errno %d)", what, static_cast<int>(libra_error_errno(err)));
    }
    libra_error_free(&err);
}

void DestroyGlShaderChain() {
    if (g_gl_chain.chain != nullptr) {
        libra_gl_filter_chain_t chain = static_cast<libra_gl_filter_chain_t>(g_gl_chain.chain);
        libra_gl_filter_chain_free(&chain);
        g_gl_chain.chain = nullptr;
    }
    if (g_gl_chain.input_fbo != 0) glDeleteFramebuffers(1, &g_gl_chain.input_fbo);
    if (g_gl_chain.input_texture != 0) glDeleteTextures(1, &g_gl_chain.input_texture);
    if (g_gl_chain.target_fbo != 0) glDeleteFramebuffers(1, &g_gl_chain.target_fbo);
    if (g_gl_chain.target_texture != 0) glDeleteTextures(1, &g_gl_chain.target_texture);
    g_gl_chain = GlShaderChainState{};
}

bool EnsureGlChainTexture(GLuint* texture, GLuint* fbo, GLsizei* current_width, GLsizei* current_height,
                          GLsizei width, GLsizei height) {
    if (width <= 0 || height <= 0) return false;
    if (*texture != 0 && *current_width == width && *current_height == height) return true;
    if (*fbo != 0) {
        glDeleteFramebuffers(1, fbo);
        *fbo = 0;
    }
    if (*texture != 0) {
        glDeleteTextures(1, texture);
        *texture = 0;
    }

    glGenTextures(1, texture);
    glBindTexture(GL_TEXTURE_2D, *texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);

    glGenFramebuffers(1, fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, *fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *texture, 0);
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        LOGE("librashader GL: framebuffer incomplete (0x%x)", status);
        if (*fbo != 0) {
            glDeleteFramebuffers(1, fbo);
            *fbo = 0;
        }
        if (*texture != 0) {
            glDeleteTextures(1, texture);
            *texture = 0;
        }
        return false;
    }
    *current_width = width;
    *current_height = height;
    return true;
}

bool EnsureGlShaderChainInput(GLsizei width, GLsizei height) {
    return EnsureGlChainTexture(&g_gl_chain.input_texture, &g_gl_chain.input_fbo, &g_gl_chain.input_width,
                                &g_gl_chain.input_height, width, height);
}

bool EnsureGlShaderChainTarget(GLsizei width, GLsizei height) {
    return EnsureGlChainTexture(&g_gl_chain.target_texture, &g_gl_chain.target_fbo, &g_gl_chain.target_width,
                                &g_gl_chain.target_height, width, height);
}

void RestoreGlStateAfterShaderChain() {
    // librashader leaves clobbered GL state behind. The core does not use
    // sampler objects, so in particular any sampler it left bound on a texture
    // unit would make the core's own textures sample as black next frame.
    for (GLuint unit = 0; unit < 16; ++unit) {
        glActiveTexture(GL_TEXTURE0 + unit);
        glBindTexture(GL_TEXTURE_2D, 0);
        glBindSampler(unit, 0);
    }
    glActiveTexture(GL_TEXTURE0);
    glUseProgram(0);
    glBindVertexArray(0);
    EmuCoreR_ResetGLProgramCache();
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
}

bool EnsureGlShaderChain() {
    if (!emucorer::shader_chain::IsEnabled()) return false;
    const std::string path = emucorer::shader_chain::PresetPath();
    if (path.empty()) return false;

    const uint64_t generation = emucorer::shader_chain::Generation();
    if (g_gl_chain.failed && g_gl_chain.preset == path && g_gl_chain.generation == generation) {
        return false;
    }
    if (g_gl_chain.chain != nullptr && g_gl_chain.preset == path && g_gl_chain.generation == generation) {
        return true;
    }

    DestroyGlShaderChain();
    g_gl_chain.preset = path;
    g_gl_chain.generation = generation;

    libra_shader_preset_t preset = nullptr;
    libra_preset_opt_t preset_options{};
    preset_options.version = LIBRASHADER_CURRENT_VERSION;
    preset_options.original_aspect_uniforms = true;
    preset_options.frametime_uniforms = true;
    if (libra_error_t err = libra_preset_create_with_options(path.c_str(), nullptr, &preset_options, &preset)) {
        ReportGlShaderChainError("preset load", err);
        g_gl_chain.failed = true;
        return false;
    }

    filter_chain_gl_opt_t options = {};
    options.version = LIBRASHADER_CURRENT_VERSION;
    options.glsl_version = 0;
    options.use_dsa = false;
    options.force_no_mipmaps = false;
    options.disable_cache = false;

    libra_gl_filter_chain_t chain = nullptr;
    if (libra_error_t err = libra_gl_filter_chain_create(&preset, &GlShaderChainLoader, &options, &chain)) {
        ReportGlShaderChainError("chain create", err);
        g_gl_chain.failed = true;
        return false;
    }
    g_gl_chain.chain = chain;
    g_gl_chain.history = emucorer::shader_chain::HistoryGeneration();
    g_gl_chain.frame_count = 0;
    LOGI("librashader GL: loaded preset '%s'", path.c_str());
    return true;
}
#endif  // EMUCORER_HAVE_LIBRASHADER

constexpr const char* kEffectVertexSource = R"(#version 300 es
precision highp float;
uniform vec4 u_dst_rect;
uniform vec4 u_src_rect;
out vec2 v_uv;
void main() {
    vec2 uv = vec2(float(gl_VertexID & 1), float((gl_VertexID >> 1) & 1)) * 2.0;
    vec2 pos = u_dst_rect.xy + uv * u_dst_rect.zw;
    gl_Position = vec4(pos.x * 2.0 - 1.0, 1.0 - pos.y * 2.0, 0.0, 1.0);
    // FBO textures use a bottom-left origin, so flip V while keeping the
    // destination rect anchored to the top-left.
    v_uv = vec2(u_src_rect.x + uv.x * u_src_rect.z,
                u_src_rect.y + (1.0 - uv.y) * u_src_rect.w);
}
)";

constexpr const char* kEffectFragmentSource = R"(#version 300 es
precision highp float;
in vec2 v_uv;
out vec4 o_color;
uniform sampler2D u_tex;
uniform vec4 u_dst_rect;
uniform vec4 u_src_rect;
uniform vec2 u_out_size;
uniform int u_effect;

const float PI = 3.14159265358979323846;

vec3 sample_sharp(vec2 uv) {
    vec2 tex_size = vec2(textureSize(u_tex, 0));
    vec2 pixels = uv * tex_size;
    vec2 center = floor(pixels) + 0.5;
    vec2 out_px = max(u_dst_rect.zw * u_out_size, vec2(1.0));
    vec2 scale = max(out_px / max(u_src_rect.zw * tex_size, vec2(1.0)), vec2(1.0));
    vec2 offset = clamp((pixels - center) * scale, vec2(-0.5), vec2(0.5));
    return texture(u_tex, (center + offset) / tex_size).rgb;
}

vec3 apply_crt(vec2 uv, vec2 out_pix) {
    vec3 c = texture(u_tex, uv).rgb;
    // One bright line for each of the 240 a television shows, however many pixels it takes.
    float line = (uv.y - u_src_rect.y) / u_src_rect.w * 240.0;
    float scan = 0.82 - 0.18 * cos(line * 2.0 * PI);
    float phase = mod(out_pix.x, 3.0);
    vec3 mask = vec3(1.0);
    if (phase < 1.0)
        mask = vec3(1.22, 0.86, 0.86);
    else if (phase < 2.0)
        mask = vec3(0.86, 1.22, 0.86);
    else
        mask = vec3(0.86, 0.86, 1.22);
    return c * scan * mask;
}

vec3 apply_lcd(vec2 uv, vec2 out_pix) {
    vec3 c = texture(u_tex, uv).rgb;
    float phase = mod(out_pix.x, 3.0);
    vec3 mask = phase < 1.0 ? vec3(1.15, 0.4, 0.4) : (phase < 2.0 ? vec3(0.4, 1.15, 0.4) : vec3(0.4, 0.4, 1.15));
    float grid = mod(out_pix.y, 3.0) < 1.0 ? 1.0 : 0.62;
    return c * mask * grid;
}

void main() {
    // The picture may be a part of the texture, and what lies beside it must not be mixed in at the edges.
    vec2 half_texel = 0.5 / vec2(textureSize(u_tex, 0));
    vec2 uv = clamp(v_uv, u_src_rect.xy + half_texel, u_src_rect.xy + u_src_rect.zw - half_texel);
    vec3 color;
    if (u_effect == 3) {
        color = sample_sharp(uv);
    } else if (u_effect == 1) {
        color = apply_crt(uv, gl_FragCoord.xy);
    } else if (u_effect == 2) {
        color = apply_lcd(uv, gl_FragCoord.xy);
    } else {
        color = texture(u_tex, uv).rgb;
    }
    o_color = vec4(color, 1.0);
}
)";

bool CompileGlShader(GLenum type, const char* source, GLuint* out_shader) {
    const GLuint shader = glCreateShader(type);
    if (shader == 0) return false;
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint compiled = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (compiled != GL_TRUE) {
        char log[512];
        GLsizei length = 0;
        glGetShaderInfoLog(shader, sizeof(log), &length, log);
        LOGE("Shader compile failed: %s", log);
        glDeleteShader(shader);
        return false;
    }
    *out_shader = shader;
    return true;
}

bool EnsureGlEffectProgram() {
    if (g_gl_effect.program != 0) return true;
    if (g_gl_effect.failed) return false;

    GLuint vertex_shader = 0;
    GLuint fragment_shader = 0;
    if (!CompileGlShader(GL_VERTEX_SHADER, kEffectVertexSource, &vertex_shader) ||
        !CompileGlShader(GL_FRAGMENT_SHADER, kEffectFragmentSource, &fragment_shader)) {
        if (vertex_shader != 0) glDeleteShader(vertex_shader);
        g_gl_effect.failed = true;
        return false;
    }

    const GLuint program = glCreateProgram();
    glAttachShader(program, vertex_shader);
    glAttachShader(program, fragment_shader);
    glLinkProgram(program);
    glDeleteShader(vertex_shader);
    glDeleteShader(fragment_shader);

    GLint linked = GL_FALSE;
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (linked != GL_TRUE) {
        char log[512];
        GLsizei length = 0;
        glGetProgramInfoLog(program, sizeof(log), &length, log);
        LOGE("Shader link failed: %s", log);
        glDeleteProgram(program);
        g_gl_effect.failed = true;
        return false;
    }

    g_gl_effect.program = program;
    g_gl_effect.u_dst_rect = glGetUniformLocation(program, "u_dst_rect");
    g_gl_effect.u_src_rect = glGetUniformLocation(program, "u_src_rect");
    g_gl_effect.u_out_size = glGetUniformLocation(program, "u_out_size");
    g_gl_effect.u_effect = glGetUniformLocation(program, "u_effect");
    g_gl_effect.u_texture = glGetUniformLocation(program, "u_tex");
    glGenVertexArrays(1, &g_gl_effect.vao);
    LOGI("GL shader effect program ready");
    return true;
}

void DestroyGlEffectProgram() {
    if (g_gl_effect.vao != 0) glDeleteVertexArrays(1, &g_gl_effect.vao);
    if (g_gl_effect.program != 0) glDeleteProgram(g_gl_effect.program);
    g_gl_effect = GlEffectState{};
}


// True when the user selected the frontend "Stretch" (fill) mode. The
// ECR core does not understand this value and falls back to Auto, so
// the presenter honours it directly by disabling aspect correction.
bool AspectRatioStretchRequested() {
    std::lock_guard<std::mutex> lock(g_frontend.mutex);
    const auto it = g_frontend.options.find(option_key::kAspectRatio);
    return it != g_frontend.options.end() && it->second == "Stretch";
}

struct PresentRect {
    int x;
    int y;
    int width;
    int height;
};

// Aspect-corrected fit of a display of [display_aspect] inside [win_width] x
// [win_height], letterboxed or pillarboxed and centred.
PresentRect FitDisplayRect(int win_width, int win_height, double display_aspect) {
    if (display_aspect <= 0.0 || !std::isfinite(display_aspect)) display_aspect = 4.0 / 3.0;
    const double window_aspect = static_cast<double>(win_width) / static_cast<double>(win_height);
    int width;
    int height;
    if (window_aspect > display_aspect) {
        height = win_height;
        width = static_cast<int>(win_height * display_aspect + 0.5);
    } else {
        width = win_width;
        height = static_cast<int>(win_width / display_aspect + 0.5);
    }
    if (width < 1) width = 1;
    if (height < 1) height = 1;
    if (width > win_width) width = win_width;
    if (height > win_height) height = win_height;
    PresentRect rect{};
    rect.x = (win_width - width) / 2;
    rect.y = (win_height - height) / 2;
    rect.width = width;
    rect.height = height;
    return rect;
}

// User-requested display crop, in source pixels.
struct DisplayCropRect {
    int left;
    int top;
    int right;
    int bottom;
};

DisplayCropRect CurrentDisplayCrop() {
    return {g_frontend.crop_left.load(std::memory_order_relaxed),
            g_frontend.crop_top.load(std::memory_order_relaxed),
            g_frontend.crop_right.load(std::memory_order_relaxed),
            g_frontend.crop_bottom.load(std::memory_order_relaxed)};
}

// Drops pixel rows/columns from the source frame while keeping at least one
// pixel in each direction, so the scaler never receives an empty frame.
DisplayCropRect ClampDisplayCrop(DisplayCropRect crop, unsigned width, unsigned height) {
    if (crop.left < 0) crop.left = 0;
    if (crop.top < 0) crop.top = 0;
    if (crop.right < 0) crop.right = 0;
    if (crop.bottom < 0) crop.bottom = 0;
    if (width > 0) {
        if (crop.left >= static_cast<int>(width)) crop.left = static_cast<int>(width) - 1;
        if (crop.right > static_cast<int>(width) - 1 - crop.left) {
            crop.right = static_cast<int>(width) - 1 - crop.left;
        }
    }
    if (height > 0) {
        if (crop.top >= static_cast<int>(height)) crop.top = static_cast<int>(height) - 1;
        if (crop.bottom > static_cast<int>(height) - 1 - crop.top) {
            crop.bottom = static_cast<int>(height) - 1 - crop.top;
        }
    }
    return crop;
}

bool IsCropActive(const DisplayCropRect& crop) {
    return crop.left > 0 || crop.top > 0 || crop.right > 0 || crop.bottom > 0;
}

void PresentHardwareFrameEffect(int effect, int win_width, int win_height, const PresentRect& dst,
                                int src_x, int src_y, int src_width, int src_height) {
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    // The oversize fullscreen triangle is only clipped to the destination rect
    // by the scissor, so enable it around the draw. Without this the extra
    // rasterized pixels sample the source rect's edge (CLAMP_TO_EDGE) and paint
    // the letterbox bars with the frame's edge colours instead of leaving them
    // black. The viewport is anchored to the rect in GL's bottom-left space so
    // the vertex shader can work with a unit destination rectangle.
    const int dst_gl_y = win_height - dst.y - dst.height;
    glEnable(GL_SCISSOR_TEST);
    glScissor(dst.x, dst_gl_y, dst.width, dst.height);
    glViewport(dst.x, dst_gl_y, dst.width, dst.height);

    glUseProgram(g_gl_effect.program);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, g_gl.fbo_texture);
    const GLint filter = (effect == 4) ? GL_NEAREST : GL_LINEAR;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glUniform1i(g_gl_effect.u_texture, 0);
    glUniform4f(g_gl_effect.u_dst_rect, 0.0f, 0.0f, 1.0f, 1.0f);
    glUniform4f(g_gl_effect.u_src_rect,
                g_gl.fbo_width > 0 ? static_cast<float>(src_x) / static_cast<float>(g_gl.fbo_width) : 0.0f,
                g_gl.fbo_height > 0 ? static_cast<float>(src_y) / static_cast<float>(g_gl.fbo_height) : 0.0f,
                g_gl.fbo_width > 0 ? static_cast<float>(src_width) / static_cast<float>(g_gl.fbo_width) : 1.0f,
                g_gl.fbo_height > 0 ? static_cast<float>(src_height) / static_cast<float>(g_gl.fbo_height) : 1.0f);
    glUniform2f(g_gl_effect.u_out_size, static_cast<float>(dst.width), static_cast<float>(dst.height));
    glUniform1i(g_gl_effect.u_effect, effect);
    glBindVertexArray(g_gl_effect.vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    glUseProgram(0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glDisable(GL_SCISSOR_TEST);
}

bool CreatePresentFramebuffer() {
    ecr_system_av_info info{};
    ecr_get_system_av_info(&info);
    GLsizei width = static_cast<GLsizei>(info.geometry.max_width > 0 ? info.geometry.max_width : 1024);
    GLsizei height = static_cast<GLsizei>(info.geometry.max_height > 0 ? info.geometry.max_height : 512);

    // The core caps the display pass to the surface size before reporting the
    // frame, so the backing FBO never needs to be larger than the surface.
    // Sizing it to the VRAM maximum instead allocated hundreds of megabytes at
    // high internal scales (16384x8192 at 16x).
    int window_width = 0;
    int window_height = 0;
    if (ANativeWindow* window = AcquireWindow()) {
        window_width = ANativeWindow_getWidth(window);
        window_height = ANativeWindow_getHeight(window);
        ANativeWindow_release(window);
    } else if (g_gl.fbo != 0) {
        return true;  // nothing is shown now, and the next window tells the size
    }
    if (window_width > 0 && window_height > 0) {
        width = std::min(width, static_cast<GLsizei>(window_width));
        height = std::min(height, static_cast<GLsizei>(window_height));
    }
    if (width < 16) width = 16;
    if (height < 16) height = 16;

    if (g_gl.fbo != 0 && g_gl.fbo_width == width && g_gl.fbo_height == height) return true;

    if (g_gl.fbo != 0) { glDeleteFramebuffers(1, &g_gl.fbo); g_gl.fbo = 0; }
    if (g_gl.fbo_texture != 0) { glDeleteTextures(1, &g_gl.fbo_texture); g_gl.fbo_texture = 0; }

    glGenTextures(1, &g_gl.fbo_texture);
    glBindTexture(GL_TEXTURE_2D, g_gl.fbo_texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glGenFramebuffers(1, &g_gl.fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, g_gl.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_gl.fbo_texture, 0);
    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        LOGE("EGL: present framebuffer incomplete (0x%x)", status);
        return false;
    }
    g_gl.fbo_width = width;
    g_gl.fbo_height = height;
    LOGI("Present framebuffer %dx%d (internal render %ux%u)", width, height,
         info.geometry.base_width, info.geometry.base_height);
    return true;
}

void PresentHardwareFrame(int frame_width, int frame_height) {
    if (g_gl.fbo == 0 || !g_gl.has_window) return;
    ANativeWindow* window = AcquireWindow();
    if (window == nullptr) return;
    const int win_width = ANativeWindow_getWidth(window);
    const int win_height = ANativeWindow_getHeight(window);
    ANativeWindow_release(window);
    if (win_width <= 0 || win_height <= 0) return;

    // The core reports the size of the frame it actually rendered into the
    // FBO (the display pass is capped to the surface).
    GLsizei src_width = static_cast<GLsizei>(frame_width);
    GLsizei src_height = static_cast<GLsizei>(frame_height);
    if (src_width <= 0) src_width = g_gl.fbo_width;
    if (src_height <= 0) src_height = g_gl.fbo_height;
    if (src_width > g_gl.fbo_width) src_width = g_gl.fbo_width;
    if (src_height > g_gl.fbo_height) src_height = g_gl.fbo_height;

    // Crop trims source pixels before scaling. The core puts the active region
    // in the bottom-left of the padded FBO, so the user-facing "top" crop trims
    // the high-V edge and "bottom" trims the low-V edge.
    const DisplayCropRect crop = ClampDisplayCrop(
        CurrentDisplayCrop(), static_cast<unsigned>(src_width), static_cast<unsigned>(src_height));
    const bool crop_active = IsCropActive(crop);
    const int cropped_width = src_width - crop.left - crop.right;
    const int cropped_height = src_height - crop.top - crop.bottom;
    const int src_x0 = crop.left;
    const int src_y0 = crop.bottom;
    const int src_x1 = src_width - crop.right;
    const int src_y1 = src_height - crop.top;

    double display_aspect = g_frontend.aspect_ratio;
    if (crop_active && cropped_width > 0 && cropped_height > 0) {
        // The core reports the aspect of the full active region; recompute it
        // for the trimmed region so the fit stays undistorted.
        display_aspect *= (static_cast<double>(cropped_width) / static_cast<double>(src_width)) /
                          (static_cast<double>(cropped_height) / static_cast<double>(src_height));
    }

    const PresentRect dst = AspectRatioStretchRequested()
        ? PresentRect{0, 0, win_width, win_height}
        : FitDisplayRect(win_width, win_height, display_aspect);

#if defined(EMUCORER_HAVE_LIBRASHADER)
    if (emucorer::shader_chain::IsEnabled() && !emucorer::shader_chain::PresetPath().empty() &&
        EnsureGlShaderChain() && EnsureGlShaderChainInput(cropped_width, cropped_height) &&
        EnsureGlShaderChainTarget(dst.width, dst.height)) {
        // The core renders the active display region into the bottom-left of a
        // larger padded FBO, so crop that region into the exact-size chain input
        // before librashader sees it.
        glBindFramebuffer(GL_READ_FRAMEBUFFER, g_gl.fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_gl_chain.input_fbo);
        glDisable(GL_SCISSOR_TEST);
        glBlitFramebuffer(src_x0, src_y0, src_x1, src_y1, 0, 0, cropped_width, cropped_height,
                          GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);

        const libra_image_gl_t in = {g_gl_chain.input_texture, GL_RGBA8,
                                     static_cast<uint32_t>(cropped_width),
                                     static_cast<uint32_t>(cropped_height)};
        const libra_image_gl_t out = {g_gl_chain.target_texture, GL_RGBA8,
                                      static_cast<uint32_t>(g_gl_chain.target_width),
                                      static_cast<uint32_t>(g_gl_chain.target_height)};
        const libra_viewport_t viewport = {0.0f, 0.0f, static_cast<uint32_t>(g_gl_chain.target_width),
                                           static_cast<uint32_t>(g_gl_chain.target_height)};
        libra_gl_filter_chain_t chain = static_cast<libra_gl_filter_chain_t>(g_gl_chain.chain);
        frame_gl_opt_t frame_options{};
        frame_options.version = LIBRASHADER_CURRENT_VERSION;
        frame_options.frame_direction = 1;
        frame_options.total_subframes = 1;
        frame_options.current_subframe = 1;
        frame_options.aspect_ratio = static_cast<float>(display_aspect);
        const double core_fps = g_frontend.frames_per_second;
        const double fps = std::isfinite(core_fps) && core_fps > 0.0 ? core_fps : 60.0;
        frame_options.frames_per_second = static_cast<float>(fps);
        frame_options.frametime_delta = static_cast<uint32_t>(std::lround(1000.0 / fps));
        frame_options.brightness_nits = 200.0f;
        if (const uint64_t history = emucorer::shader_chain::HistoryGeneration(); history != g_gl_chain.history) {
            g_gl_chain.history = history;
            g_gl_chain.frame_count = 0;
            frame_options.clear_history = true;
        }
        libra_error_t chain_error =
            libra_gl_filter_chain_frame(&chain, g_gl_chain.frame_count, in, out, &viewport, nullptr, &frame_options);
        RestoreGlStateAfterShaderChain();
        if (!chain_error) {
            ++g_gl_chain.frame_count;
            glBindFramebuffer(GL_READ_FRAMEBUFFER, g_gl_chain.target_fbo);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
            glViewport(0, 0, win_width, win_height);
            glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            glBlitFramebuffer(0, 0, g_gl_chain.target_width, g_gl_chain.target_height,
                              dst.x, dst.y, dst.x + dst.width, dst.y + dst.height,
                              GL_COLOR_BUFFER_BIT, GL_LINEAR);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            return;
        }
        ReportGlShaderChainError("frame", chain_error);
        g_gl_chain.failed = true;
    }
#endif

    int effect = g_shader_effect.load(std::memory_order_relaxed);
    if (effect == 0) {
        effect = 5; // Fallback to Bilinear shader quad for reliable linear upscaling
    }
    if (effect != 0 && EnsureGlEffectProgram()) {
        PresentHardwareFrameEffect(effect, win_width, win_height, dst, src_x0, src_y0, cropped_width,
                                   cropped_height);
        return;
    }

    glBindFramebuffer(GL_READ_FRAMEBUFFER, g_gl.fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glViewport(0, 0, win_width, win_height);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    // Linear filtering keeps unevenly scaled text from shimmering when the
    // native PS1 resolution is upscaled to a non-integer screen size.
    glBlitFramebuffer(src_x0, src_y0, src_x1, src_y1,
                      dst.x, dst.y, dst.x + dst.width, dst.y + dst.height,
                      GL_COLOR_BUFFER_BIT, GL_LINEAR);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

// Makes the context current on the window, or without one on a small surface off the screen: the core still draws
// and reads its memory back for a save state then.
bool CreateEglContext(ANativeWindow* window) {
    if (g_gl.context == EGL_NO_CONTEXT) {
        g_gl.display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (g_gl.display == EGL_NO_DISPLAY || eglInitialize(g_gl.display, nullptr, nullptr) != EGL_TRUE) {
            LOGE("EGL: eglInitialize failed (0x%x)", eglGetError());
            g_gl.display = EGL_NO_DISPLAY;
            return false;
        }
        const EGLint config_attribs[] = {
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
            EGL_SURFACE_TYPE, EGL_WINDOW_BIT | EGL_PBUFFER_BIT,
            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
            EGL_NONE,
        };
        EGLint config_count = 0;
        if (eglChooseConfig(g_gl.display, config_attribs, &g_gl.config, 1, &config_count) != EGL_TRUE ||
            config_count < 1) {
            LOGE("EGL: eglChooseConfig failed (0x%x)", eglGetError());
            return false;
        }
        const EGLint context_attribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        g_gl.context = eglCreateContext(g_gl.display, g_gl.config, EGL_NO_CONTEXT, context_attribs);
        if (g_gl.context == EGL_NO_CONTEXT) {
            LOGE("EGL: eglCreateContext failed (0x%x)", eglGetError());
            return false;
        }
    }
    if (g_gl.surface != EGL_NO_SURFACE) {
        eglMakeCurrent(g_gl.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroySurface(g_gl.display, g_gl.surface);
        g_gl.surface = EGL_NO_SURFACE;
    }
    g_gl.has_window = false;
    if (window != nullptr) {
        g_gl.surface = eglCreateWindowSurface(g_gl.display, g_gl.config, window, nullptr);
        g_gl.has_window = g_gl.surface != EGL_NO_SURFACE;
        if (!g_gl.has_window) LOGE("EGL: eglCreateWindowSurface failed (0x%x)", eglGetError());
    }
    if (g_gl.surface == EGL_NO_SURFACE) {
        const EGLint attribs[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
        g_gl.surface = eglCreatePbufferSurface(g_gl.display, g_gl.config, attribs);
    }
    if (g_gl.surface == EGL_NO_SURFACE) {
        LOGE("EGL: eglCreatePbufferSurface failed (0x%x)", eglGetError());
        return false;
    }
    if (eglMakeCurrent(g_gl.display, g_gl.surface, g_gl.surface, g_gl.context) != EGL_TRUE) {
        LOGE("EGL: eglMakeCurrent failed (0x%x)", eglGetError());
        return false;
    }
    return true;
}

// 0 if OpenGL ES doesn't work. For a thread without a context.
uint32_t GetMaxGlTextureSize() {
    const EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (display == EGL_NO_DISPLAY || eglInitialize(display, nullptr, nullptr) != EGL_TRUE) return 0;

    const EGLint config_attribs[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_NONE};
    const EGLint context_attribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    const EGLint surface_attribs[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    EGLConfig config = nullptr;
    EGLint config_count = 0;
    GLint size = 0;
    if (eglChooseConfig(display, config_attribs, &config, 1, &config_count) == EGL_TRUE && config_count > 0) {
        const EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attribs);
        const EGLSurface surface = eglCreatePbufferSurface(display, config, surface_attribs);
        if (eglMakeCurrent(display, surface, surface, context) == EGL_TRUE) {
            glGetIntegerv(GL_MAX_TEXTURE_SIZE, &size);
            eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        }
        if (surface != EGL_NO_SURFACE) eglDestroySurface(display, surface);
        if (context != EGL_NO_CONTEXT) eglDestroyContext(display, context);
    }
    eglTerminate(display);
    return static_cast<uint32_t>(size);
}

void ReleaseEglSurface() {
    if (g_gl.surface == EGL_NO_SURFACE) return;
    eglMakeCurrent(g_gl.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroySurface(g_gl.display, g_gl.surface);
    g_gl.surface = EGL_NO_SURFACE;
    g_gl.has_window = false;
}

void DestroyHardwareRendererContext();
void DestroyHardwareContext();

// Everything in a lost context is gone. The core draws with its software renderer until it gets another one.
void LeaveLostGlContext() {
    ecr_hw_render_callback* const callback = g_gl.callback;
    DestroyHardwareRendererContext();
    DestroyHardwareContext();
    g_gl.callback = callback;
    g_gl.pending = true;

    static constexpr int kMaxLosses = 3;
    static constexpr std::chrono::seconds kLossesTime{60};
    static int losses = 0;
    static std::chrono::steady_clock::time_point first_loss{};
    const auto now = std::chrono::steady_clock::now();
    if (losses == 0 || now - first_loss > kLossesTime) {
        losses = 0;
        first_loss = now;
    }
    if (++losses <= kMaxLosses) return;
    LOGE("The OpenGL context was lost %d times in a minute", losses);
    losses = 0;
    std::lock_guard<std::mutex> lock(g_frontend.mutex);
    g_gl.failed = true;
    g_gl.window_generation = g_frontend.window_generation;
}

void HandleFailedSwap() {
    static constexpr int kMaxSwapFailures = 3;
    const EGLint error = eglGetError();
    LOGE("EGL: eglSwapBuffers failed (0x%x)", error);
    g_frontend.redrawn = false;
    if (error == EGL_CONTEXT_LOST) {
        g_gl_context_lost = true;
    } else if (++g_gl.swap_failures <= kMaxSwapFailures) {
        // Counts as another window, so the next frame makes the surface anew.
        std::lock_guard<std::mutex> lock(g_frontend.mutex);
        g_gl.window_generation = g_frontend.window_generation - 1;
    }
}

// Runs on the frame worker thread. Creates the EGL surface for the current
// window and, the first time, tells the core its context is ready. The context
// and all the core has in it stay when the window goes away or another comes.
bool EnsureHardwareContext() {
    if (vulkan::IsRequested()) {
        ANativeWindow* window = nullptr;
        uint32_t generation = 0;
        {
            std::lock_guard<std::mutex> lock(g_frontend.mutex);
            window = g_frontend.window;
            generation = g_frontend.window_generation;
            if (window != nullptr) ANativeWindow_acquire(window);
        }
        if (window == nullptr) return false;
        const bool ready = vulkan::EnsureContext(window, generation);
        ANativeWindow_release(window);
        return ready;
    }

    if (g_gl.callback == nullptr) return false;
    if (g_gl_context_lost) {
        const emucorer::RendererPause pause;
        LeaveLostGlContext();
    }

    const bool first = !g_gl.ready || g_gl.pending;
    ANativeWindow* window = nullptr;
    uint32_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(g_frontend.mutex);
        generation = g_frontend.window_generation;
        if (generation == g_gl.window_generation && (!first || g_gl.failed)) return !first;
        window = g_frontend.window;
        if (window == nullptr && first) return false;
        if (window != nullptr) ANativeWindow_acquire(window);
    }

    const emucorer::RendererPause pause;
    const bool current = CreateEglContext(window);
    if (window != nullptr) ANativeWindow_release(window);
    if (!current || (first && !g_gl.has_window)) {
        g_gl.failed = first;
        g_gl.window_generation = generation;
        // The software renderer draws to the window until another one comes.
        if (first) ReleaseEglSurface();
        return false;
    }
    g_gl.failed = false;
    // The core renders into an offscreen framebuffer; allocate it while the
    // context is current and before the core builds its resources.
    CreatePresentFramebuffer();
    g_gl.window_generation = generation;
    if (!first) return true;
    g_gl.ready = true;
    g_gl.pending = false;
    if (g_gl.callback->context_reset != nullptr) g_gl.callback->context_reset();
    return true;
}

void DestroyHardwareContext() {
    if (g_gl.display != EGL_NO_DISPLAY) {
        if (g_gl.surface != EGL_NO_SURFACE && g_gl.context != EGL_NO_CONTEXT)
            eglMakeCurrent(g_gl.display, g_gl.surface, g_gl.surface, g_gl.context);
        if (g_gl.fbo != 0) glDeleteFramebuffers(1, &g_gl.fbo);
        if (g_gl.fbo_texture != 0) glDeleteTextures(1, &g_gl.fbo_texture);
        DestroyGlEffectProgram();
#if defined(EMUCORER_HAVE_LIBRASHADER)
        DestroyGlShaderChain();
#endif
        eglMakeCurrent(g_gl.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (g_gl.surface != EGL_NO_SURFACE) eglDestroySurface(g_gl.display, g_gl.surface);
        if (g_gl.context != EGL_NO_CONTEXT) eglDestroyContext(g_gl.display, g_gl.context);
        eglTerminate(g_gl.display);
    }
    g_gl = GlRenderState{};
    g_gl_context_lost = false;
}

// Releases the core's hardware renderer through its context_destroy callback.
// Without this the core keeps the hardware-renderer flags across sessions and
// the next boot initialises a GPU before any context exists, which crashes.
void DestroyHardwareRendererContext() {
    if (vulkan::IsRequested()) {
        vulkan::NotifyContextDestroy();
        return;
    }
    if (g_gl.callback == nullptr || g_gl.callback->context_destroy == nullptr) return;

    EGLSurface teardown_surface = EGL_NO_SURFACE;
    bool made_current = false;
    if (g_gl.display != EGL_NO_DISPLAY && g_gl.context != EGL_NO_CONTEXT) {
        if (g_gl.surface != EGL_NO_SURFACE &&
            eglMakeCurrent(g_gl.display, g_gl.surface, g_gl.surface, g_gl.context) == EGL_TRUE) {
            made_current = true;
        } else {
            const EGLint attribs[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
            teardown_surface = eglCreatePbufferSurface(g_gl.display, g_gl.config, attribs);
            if (teardown_surface != EGL_NO_SURFACE &&
                eglMakeCurrent(g_gl.display, teardown_surface, teardown_surface, g_gl.context) == EGL_TRUE) {
                made_current = true;
            }
        }
    }
    g_gl.callback->context_destroy();
    if (made_current) eglMakeCurrent(g_gl.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (teardown_surface != EGL_NO_SURFACE) eglDestroySurface(g_gl.display, teardown_surface);
}

// ---------------------------------------------------------------------------
// Logging bridge.
// ---------------------------------------------------------------------------
void EcrLogCallback(enum ecr_log_level level, const char* fmt, ...) {
#ifdef NDEBUG
    if (level < ECR_LOG_WARN) return;
#endif
    va_list args;
    va_start(args, fmt);
    int priority = ANDROID_LOG_DEBUG;
    switch (level) {
        case ECR_LOG_DEBUG: priority = ANDROID_LOG_DEBUG; break;
        case ECR_LOG_INFO: priority = ANDROID_LOG_INFO; break;
        case ECR_LOG_WARN: priority = ANDROID_LOG_WARN; break;
        case ECR_LOG_ERROR: priority = ANDROID_LOG_ERROR; break;
        default: priority = ANDROID_LOG_DEBUG; break;
    }
    __android_log_vprint(priority, LOG_TAG "-Core", fmt, args);
    va_end(args);
}

// ---------------------------------------------------------------------------
// Environment callback.
// ---------------------------------------------------------------------------
// The core changes geometry.max_width/max_height when the internal resolution
// scale changes and announces it through SET_SYSTEM_AV_INFO. The core queries
// get_current_framebuffer() every frame, so resizing our backing FBO here makes
// the new resolution take effect at runtime without a full context reset.
void ResizePresentFramebufferIfCurrent() {
    if (g_gl.display == EGL_NO_DISPLAY || g_gl.context == EGL_NO_CONTEXT) return;
    if (eglGetCurrentContext() != g_gl.context) return;
    CreatePresentFramebuffer();
}

bool HandleHardwareRender(void* data) {
    auto* cb = static_cast<ecr_hw_render_callback*>(data);
    if (cb == nullptr) return false;

    if (cb->context_type == ECR_HW_CONTEXT_VULKAN) {
        if (!vulkan::AcceptHardwareRender(cb)) {
            LOGI("Rejecting Vulkan hardware context (software fallback)");
            return false;
        }
        return true;
    }

    // OpenGL ES is negotiated through EGL. Other context types are rejected so
    // the core keeps its software renderer.
    if (cb->context_type != ECR_HW_CONTEXT_OPENGLES3 &&
        cb->context_type != ECR_HW_CONTEXT_OPENGLES_VERSION) {
        LOGI("Rejecting hardware context type %u (software fallback)", cb->context_type);
        return false;
    }

    cb->get_proc_address = [](const char* name) -> void (*)() {
        return reinterpret_cast<void (*)()>(eglGetProcAddress(name));
    };
    cb->get_current_framebuffer = []() -> uintptr_t {
        return static_cast<uintptr_t>(g_gl.fbo);
    };
    cb->depth = false;
    cb->stencil = false;

    // The frame worker has not started yet at this point (SET_HW_RENDER fires
    // inside ecr_load_game), so publishing here is safe.
    g_gl.callback = cb;
    g_gl.pending = true;
    g_gl.failed = false;
    LOGI("Accepted OpenGL ES hardware renderer request");
    return true;
}

// The core asks before each frame, so that it doesn't draw a picture that nobody will see.
bool WantsNextFrameShown() {
    // The user's frame skip: that many are left out after each one shown.
    static int frames_to_skip = 0;  // only the frame thread asks
    if (frames_to_skip > 0) {
        frames_to_skip--;
        return false;
    }
    frames_to_skip = g_frontend.frame_skip.load(std::memory_order_relaxed);

    // Showing a frame waits for the screen when others are still queued for it, which would limit the speed to the
    // refresh rate. Without a frame limit only as many are shown as any screen takes.
    if (g_frontend.window_frame_rate.load(std::memory_order_relaxed) == 0.0f) {
        static std::chrono::steady_clock::time_point last_shown;
        const auto now = std::chrono::steady_clock::now();
        if (now - last_shown < std::chrono::milliseconds(17)) return false;
        last_shown = now;
    }
    return true;
}

// Memory-card images the core flushed to disk after the guest wrote to them.
// The Kotlin layer drains this queue and shows the equivalent app-side message,
// so in-game saves are confirmed even though the core draws no OSD text.
namespace {
std::mutex g_memory_card_events_mutex;
std::deque<std::string> g_memory_card_events;
constexpr size_t kMaxMemoryCardEvents = 8;
}  // namespace

bool EnvironmentCallback(unsigned cmd, void* data) {
    switch (cmd) {
        case ECR_ENVIRONMENT_SET_PIXEL_FORMAT: {
            if (data == nullptr) return false;
            const auto format = *static_cast<const enum ecr_pixel_format*>(data);
            if (format == ECR_PIXEL_FORMAT_0RGB1555 || format == ECR_PIXEL_FORMAT_RGB565 ||
                format == ECR_PIXEL_FORMAT_XRGB8888) {
                std::lock_guard<std::mutex> lock(g_frontend.mutex);
                g_frontend.pixel_format = static_cast<int>(format);
                return true;
            }
            return false;
        }

        case ECR_ENVIRONMENT_GET_VARIABLE: {
            auto* var = static_cast<ecr_variable*>(data);
            if (var == nullptr || var->key == nullptr) return false;
            std::lock_guard<std::mutex> lock(g_frontend.mutex);
            const auto it = g_frontend.options.find(var->key);
            if (it == g_frontend.options.end()) return false;
            var->value = StringForCoreLocked(it->second);
            return true;
        }

        case ECR_ENVIRONMENT_SET_VARIABLES:
        case ECR_ENVIRONMENT_SET_CORE_OPTIONS:
        case ECR_ENVIRONMENT_SET_CORE_OPTIONS_V2:
        case ECR_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL:
        case ECR_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
        case ECR_ENVIRONMENT_SET_CONTROLLER_INFO:
        case ECR_ENVIRONMENT_SET_SUPPORT_NO_GAME:
        case ECR_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK:
        case ECR_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY:
        case ECR_ENVIRONMENT_SET_PERFORMANCE_LEVEL:
            return true;

        case ECR_ENVIRONMENT_GET_CORE_OPTIONS_VERSION: {
            if (data == nullptr) return false;
            *static_cast<unsigned*>(data) = 2;
            return true;
        }

        case ECR_ENVIRONMENT_GET_VARIABLE_UPDATE: {
            if (data == nullptr) return false;
            // Report "changed" exactly once after a runtime option write so the
            // core's UpdateSettings() re-reads the options, then clear it.
            *static_cast<bool*>(data) = g_frontend.options_dirty.exchange(false);
            return true;
        }

        case EMUCORER_ENVIRONMENT_GET_TARGET_SIZE: {
            if (data == nullptr) return false;
            auto* target = static_cast<emucorer_target_size*>(data);
            std::lock_guard<std::mutex> lock(g_frontend.mutex);
            ANativeWindow* window = g_frontend.window;
            if (window == nullptr) return false;
            const int width = ANativeWindow_getWidth(window);
            const int height = ANativeWindow_getHeight(window);
            if (width <= 0 || height <= 0) return false;
            target->width = static_cast<uint32_t>(width);
            target->height = static_cast<uint32_t>(height);
            return true;
        }

        case EMUCORER_ENVIRONMENT_SHOW_DISPLAY_TEXTURE:
            return data != nullptr &&
                   vulkan::TakeDisplayTexture(*static_cast<const emucorer_display_texture*>(data));

        case EMUCORER_ENVIRONMENT_FRAME_READY:
            if (g_frontend.av_info_refresh_pending.exchange(false)) {
                // The frames before this one still have the old shape.
                EmuCoreRSyncRenderer();
                ecr_system_av_info info{};
                ecr_get_system_av_info(&info);
                std::lock_guard<std::mutex> lock(g_frontend.mutex);
                g_frontend.aspect_ratio = info.geometry.aspect_ratio;
                g_frontend.frames_per_second = info.timing.fps;
            }
            return true;

        case EMUCORER_ENVIRONMENT_DEVICE_LOST:
            vulkan::MarkDeviceLost();
            return true;

        case EMUCORER_ENVIRONMENT_MEMORY_CARD_EVENT: {
            auto* event = static_cast<const emucorer_memory_card_event*>(data);
            if (event == nullptr || event->path == nullptr || event->path[0] == '\0')
                return false;
            std::lock_guard<std::mutex> lock(g_memory_card_events_mutex);
            if (g_memory_card_events.size() >= kMaxMemoryCardEvents)
                g_memory_card_events.pop_front();
            // The kind of event is the first character.
            g_memory_card_events.emplace_back(std::to_string(static_cast<int>(event->type)) + event->path);
            return true;
        }

        case ECR_ENVIRONMENT_GET_SYSTEM_DIRECTORY: {
            if (data == nullptr) return false;
            std::lock_guard<std::mutex> lock(g_frontend.mutex);
            *static_cast<const char**>(data) = StringForCoreLocked(g_frontend.system_dir);
            return true;
        }

        case ECR_ENVIRONMENT_GET_SAVE_DIRECTORY: {
            if (data == nullptr) return false;
            std::lock_guard<std::mutex> lock(g_frontend.mutex);
            *static_cast<const char**>(data) = StringForCoreLocked(g_frontend.save_dir);
            return true;
        }

        case ECR_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY: {
            if (data == nullptr) return false;
            std::lock_guard<std::mutex> lock(g_frontend.mutex);
            *static_cast<const char**>(data) = StringForCoreLocked(g_frontend.core_assets_dir);
            return true;
        }

        case ECR_ENVIRONMENT_GET_LOG_INTERFACE: {
            if (data == nullptr) return false;
            static_cast<ecr_log_callback*>(data)->log = EcrLogCallback;
            return true;
        }

        case ECR_ENVIRONMENT_GET_MESSAGE_INTERFACE_VERSION: {
            if (data == nullptr) return false;
            *static_cast<unsigned*>(data) = 1;
            return true;
        }

        case ECR_ENVIRONMENT_GET_INPUT_BITMASKS:
            return true;

        case ECR_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE: {
            if (data == nullptr) return false;
            *static_cast<int*>(data) = ECR_AV_ENABLE_AUDIO | (WantsNextFrameShown() ? ECR_AV_ENABLE_VIDEO : 0);
            return true;
        }

        case ECR_ENVIRONMENT_SET_HW_RENDER:
            return HandleHardwareRender(data);

        case ECR_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE: {
            if (data == nullptr) return false;
            return vulkan::AcceptNegotiationInterface(
                static_cast<const ecr_hw_render_context_negotiation_interface*>(data));
        }

        case ECR_ENVIRONMENT_GET_HW_RENDER_INTERFACE: {
            if (data == nullptr) return false;
            return vulkan::FillHardwareRenderInterface(reinterpret_cast<ecr_hw_render_interface**>(data));
        }

        case ECR_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT: {
            if (data == nullptr) return false;
            auto* negotiation = static_cast<ecr_hw_render_context_negotiation_interface*>(data);
            if (negotiation->interface_type == ECR_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN) {
                negotiation->interface_version = ECR_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN_VERSION;
            } else {
                negotiation->interface_version = 0;
            }
            return true;
        }

        case ECR_ENVIRONMENT_GET_PREFERRED_HW_RENDER: {
            if (data == nullptr) return false;
            int renderer;
            {
                std::lock_guard<std::mutex> lock(g_frontend.mutex);
                renderer = g_frontend.requested_renderer;
            }
            *static_cast<unsigned*>(data) = renderer == core_renderer::kVulkan ? ECR_HW_CONTEXT_VULKAN
                                                                               : ECR_HW_CONTEXT_OPENGLES3;
            return true;
        }

        case ECR_ENVIRONMENT_GET_RUMBLE_INTERFACE: {
            if (data == nullptr) return false;
            auto* rumble = static_cast<ecr_rumble_interface*>(data);
            rumble->set_rumble_state = [](unsigned port, enum ecr_rumble_effect effect, uint16_t strength) {
                if (port > 1u) return false;
                if (effect == ECR_RUMBLE_STRONG) {
                    g_frontend.rumble_strong[port].store(static_cast<uint8_t>(strength >> 8));
                } else {
                    g_frontend.rumble_weak[port].store(static_cast<uint8_t>(strength >> 8));
                }
                return true;
            };
            return true;
        }

        case ECR_ENVIRONMENT_SET_SYSTEM_AV_INFO:
        case ECR_ENVIRONMENT_SET_GEOMETRY:
            g_frontend.av_info_refresh_pending.store(true);
            ResizePresentFramebufferIfCurrent();
            return true;

        case ECR_ENVIRONMENT_SET_MESSAGE:
        case ECR_ENVIRONMENT_SET_MESSAGE_EXT:
            return true;

        case ECR_ENVIRONMENT_GET_VFS_INTERFACE: {
            // The core opens a file by itself first and asks here only for the discs mounted by archive_disc.
            auto* info = static_cast<ecr_vfs_interface_info*>(data);
            if (!info || info->required_interface_version > 3) return false;
            info->iface = const_cast<ecr_vfs_interface*>(emucorer::archive_disc::Interface());
            return true;
        }
        case ECR_ENVIRONMENT_GET_DISK_CONTROL_INTERFACE_VERSION:
        default:
            return false;
    }
}

// ---------------------------------------------------------------------------
// Video callback: convert + present the software framebuffer.
// ---------------------------------------------------------------------------
int32_t WindowWidth(ANativeWindow* window) {
    return window != nullptr ? ANativeWindow_getWidth(window) : 0;
}

int32_t WindowHeight(ANativeWindow* window) {
    return window != nullptr ? ANativeWindow_getHeight(window) : 0;
}

void PresentSoftwareFrame(const void* data, unsigned width, unsigned height, size_t pitch) {
    ANativeWindow* window = nullptr;
    int pixel_format = ECR_PIXEL_FORMAT_0RGB1555;
    {
        std::lock_guard<std::mutex> lock(g_frontend.mutex);
        window = g_frontend.window;
        pixel_format = g_frontend.pixel_format;
    }
    if (window == nullptr || data == nullptr || width == 0 || height == 0) return;

    // Crop trims source pixels before scaling: move the read pointer to the
    // first kept pixel and shrink the sampling region, leaving pitch intact.
    const DisplayCropRect crop = ClampDisplayCrop(CurrentDisplayCrop(), width, height);
    const bool crop_active = IsCropActive(crop);
    const unsigned full_width = width;
    const unsigned full_height = height;
    const auto* src_bytes = static_cast<const uint8_t*>(data);
    if (crop_active) {
        const size_t bytes_per_pixel = pixel_format == ECR_PIXEL_FORMAT_XRGB8888 ? 4u : 2u;
        src_bytes += static_cast<size_t>(crop.top) * pitch +
                     static_cast<size_t>(crop.left) * bytes_per_pixel;
        width -= static_cast<unsigned>(crop.left + crop.right);
        height -= static_cast<unsigned>(crop.top + crop.bottom);
    }

    const int32_t win_width = WindowWidth(window);
    const int32_t win_height = WindowHeight(window);
    if (win_width <= 0 || win_height <= 0) return;

    // Aspect-preserving fit with letterboxing/pillarboxing.
    double display_aspect = g_frontend.aspect_ratio;
    if (crop_active) {
        // The reported aspect covers the full frame, so rescale it for the
        // trimmed region instead of stretching the remaining pixels.
        display_aspect *= (static_cast<double>(width) / static_cast<double>(full_width)) /
                          (static_cast<double>(height) / static_cast<double>(full_height));
    }

    if (ANativeWindow_setBuffersGeometry(window, win_width, win_height, WINDOW_FORMAT_RGBA_8888) != 0) {
        return;
    }
    ANativeWindow_Buffer buffer{};
    if (ANativeWindow_lock(window, &buffer, nullptr) != 0) return;
    const PresentRect fit = AspectRatioStretchRequested()
        ? PresentRect{0, 0, buffer.width, buffer.height}
        : FitDisplayRect(buffer.width, buffer.height, display_aspect);

    using emucorer::software_frame::PixelFormat;
    static emucorer::software_frame::Scaler scaler;  // only this thread presents
    scaler.Draw({src_bytes, pitch, width, height,
                 pixel_format == ECR_PIXEL_FORMAT_XRGB8888 ? PixelFormat::kXrgb8888
                 : pixel_format == ECR_PIXEL_FORMAT_RGB565 ? PixelFormat::kRgb565
                                                             : PixelFormat::kXrgb1555},
                {static_cast<uint32_t*>(buffer.bits), buffer.stride, buffer.width, buffer.height,
                 fit.x, fit.y, fit.width, fit.height},
                g_shader_effect.load(std::memory_order_relaxed));
    ANativeWindow_unlockAndPost(window);
}

// On the frame worker thread for a software frame, and on the one that draws for a hardware frame.
void EcrVideoRefresh(const void* data, unsigned width, unsigned height, size_t pitch) {
    // The same frame as before. It is on the screen already, and a swap would show an older one.
    if (data == nullptr) return;
    g_frontend.redrawn = g_frontend.redrawing;
    if (data == ECR_HW_FRAME_BUFFER_VALID) {
        {
            // Hardware frames report the capped display size here; the overlay
            // should show the internal resolution, which getFrameSize reads
            // from ecr_get_system_av_info. Clear any size left over from a
            // software-renderer session so the stale native value does not
            // shadow the AV info (the picture was upscaled but the HUD showed
            // the native resolution).
            std::lock_guard<std::mutex> lock(g_frontend.mutex);
            g_frontend.frame_width = 0;
            g_frontend.frame_height = 0;
            g_frontend.present_source_width = width;
            g_frontend.present_source_height = height;
        }
        if (vulkan::IsActive()) {
            bool window_attached = false;
            {
                std::lock_guard<std::mutex> lock(g_frontend.mutex);
                window_attached = g_frontend.window != nullptr;
            }
            if (!window_attached) return;
            if (!vulkan::Present(width, height, g_frontend.aspect_ratio, AspectRatioStretchRequested(),
                                 g_frontend.frames_per_second)) {
                g_frontend.redrawn = false;
            }
            return;
        }
        // Hardware path: the core rendered into the frontend framebuffer; blit
        // it to the window, then present. width/height are the frame size the
        // core actually rendered (display pass capped to the surface).
        PresentHardwareFrame(static_cast<int>(width), static_cast<int>(height));
        if (g_gl.ready && g_gl.has_window) {
            if (eglSwapBuffers(g_gl.display, g_gl.surface) == EGL_TRUE)
                g_gl.swap_failures = 0;
            else
                HandleFailedSwap();
        }
        return;
    }

    {
        std::lock_guard<std::mutex> lock(g_frontend.mutex);
        g_frontend.frame_width = width;
        g_frontend.frame_height = height;
        g_frontend.present_source_width = width;
        g_frontend.present_source_height = height;
    }
    PresentSoftwareFrame(data, width, height, pitch);
}

// ---------------------------------------------------------------------------
// Audio callbacks.
// ---------------------------------------------------------------------------
size_t EcrAudioSampleBatch(const int16_t* data, size_t frames) {
    if (data != nullptr && frames != 0) emucorer::audio::Submit(data, frames);
    return frames;
}

void EcrAudioSample(int16_t left, int16_t right) {
    const int16_t frame[2] = {left, right};
    EcrAudioSampleBatch(frame, 1);
}

// ---------------------------------------------------------------------------
// Input callbacks.
// ---------------------------------------------------------------------------
void EcrInputPoll() {
    // Kotlin pushes state asynchronously; nothing to sample here.
}

int16_t EcrInputState(unsigned port, unsigned device, unsigned index, unsigned id) {
    if (port > 1u) return 0;
    switch (device) {
        case ECR_DEVICE_JOYPAD: {
            if (index != 0) return 0;
            // Map ECR joypad ids onto the active-low PS1 bitmask the
            // Kotlin layer produces (0 = pressed).
            static const int8_t ps1_bit_for_id[16] = {
                14,  // B      -> Cross
                15,  // Y      -> Square
                0,   // SELECT -> Select
                3,   // START  -> Start
                4,   // UP     -> Up
                6,   // DOWN   -> Down
                7,   // LEFT   -> Left
                5,   // RIGHT  -> Right
                13,  // A      -> Circle
                12,  // X      -> Triangle
                10,  // L      -> L1
                11,  // R      -> R1
                8,   // L2     -> L2
                9,   // R2     -> R2
                1,   // L3     -> L3
                2,   // R3     -> R3
            };
            const uint16_t buttons = g_frontend.pad_buttons[port].load();
            uint16_t active = 0;
            for (unsigned b = 0; b < 16; ++b) {
                if ((buttons & (1u << ps1_bit_for_id[b])) == 0) active |= static_cast<uint16_t>(1u << b);
            }
            if (id == ECR_DEVICE_ID_JOYPAD_MASK) return static_cast<int16_t>(active);
            if (id >= 16u) return 0;
            return (active & (1u << id)) != 0 ? 1 : 0;
        }
        case ECR_DEVICE_ANALOG: {
            if (id == ECR_DEVICE_ID_ANALOG_X) {
                const int axis = (index == ECR_DEVICE_INDEX_ANALOG_RIGHT) ? 2 : 0;
                return g_frontend.pad_analog[port][axis].load();
            }
            if (id == ECR_DEVICE_ID_ANALOG_Y) {
                const int axis = (index == ECR_DEVICE_INDEX_ANALOG_RIGHT) ? 3 : 1;
                return g_frontend.pad_analog[port][axis].load();
            }
            return 0;
        }
        case ECR_DEVICE_LIGHTGUN:
            return 0;
        default:
            return 0;
    }
}

std::string RendererOptionForInteger(int renderer) {
    switch (renderer) {
        case core_renderer::kVulkan:
            return "Vulkan";
        case core_renderer::kOpenGl:
            return "OpenGL";
        case core_renderer::kSoftware:
        default:
            return "Software";
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// ADPF (Android performance hint) session for the frame pipeline: the frame
// worker thread that runs ecr_run() (CoreRuntime's loop) plus the core's GPU
// thread, which draws and, with OpenGL ES and Vulkan, presents too. The core
// tells its id. Each completed frame reports its
// wall time against the frame period the Kotlin loop paces to, so a governor
// that drops clocks while the screen is not touched sees the overrun and
// raises them again. The session is closed while paused, without a surface,
// with the frame limit off and when the session is destroyed, and recreated by
// the next completed frame.
// ---------------------------------------------------------------------------

// Implemented by the core: 0 while the renderer has no thread of its own.
extern "C" int EmuCoreRGetGpuThreadId();
extern "C" uint32_t EmuCoreRGetGamePictureCount();

namespace {

struct AdpfFrameState {
    bool sessionRequested = false;  // UpdateSessionThreads ran for the signature below
    int32_t emuTid = 0;
    int32_t gpuTid = 0;
    int64_t targetNs = 0;
    bool previousFrameCompleted = false;
    int64_t lastFrameNs = 0;
#ifndef NDEBUG
    int64_t statsStartNs = 0;
    int statsFrames = 0;
    int64_t statsActualNs = 0;
#endif
};

std::mutex g_adpf_mutex;
AdpfFrameState g_adpf;
// Frame period requested by the Kotlin frame loop; 0 = no session.
std::atomic<int64_t> g_adpf_requested_target_ns{0};

int64_t AdpfMonotonicNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

void AdpfCloseLocked() {
    if (g_adpf.sessionRequested) {
        emucorer::adpf::Shutdown();
        LOGI("ADPF session closed");
    }
    g_adpf = AdpfFrameState{};
}

// Closes the session (if any) and forgets the frame chain; the next completed
// frame recreates it.
void AdpfClose() {
    std::lock_guard<std::mutex> lock(g_adpf_mutex);
    AdpfCloseLocked();
}

// Something other than a frame ran on the worker (state load/save, reset,
// surface change): do not measure across the gap.
void AdpfBreakChain() {
    std::lock_guard<std::mutex> lock(g_adpf_mutex);
    g_adpf.previousFrameCompleted = false;
}

void AdpfOnFrameCompleted([[maybe_unused]] int64_t frameBeginNs) {
    std::lock_guard<std::mutex> lock(g_adpf_mutex);
    int64_t targetNs =
        emucorer::adpf::ClampTargetNs(g_adpf_requested_target_ns.load(std::memory_order_acquire));
#ifndef NDEBUG
    // To compare on a device: `setprop debug.emucorer.adpf work` reports only the time a frame takes, without the
    // wait for the next one, which shows the system how much time is left.
    static const bool reportWork = [] {
        char value[PROP_VALUE_MAX] = {};
        return __system_property_get("debug.emucorer.adpf", value) > 0 && std::strcmp(value, "work") == 0;
    }();
    if (reportWork) targetNs = emucorer::adpf::ClampTargetNs(targetNs * 85 / 100);
#endif
    if (targetNs == 0) {
        AdpfCloseLocked();
        return;
    }
    const int64_t nowNs = AdpfMonotonicNs();
    const int32_t emuTid = static_cast<int32_t>(gettid());
    const int32_t gpuTid = EmuCoreRGetGpuThreadId();
    if (!g_adpf.sessionRequested || emuTid != g_adpf.emuTid || gpuTid != g_adpf.gpuTid ||
        targetNs != g_adpf.targetNs) {
        const int32_t tids[] = {emuTid, gpuTid};
        emucorer::adpf::UpdateSessionThreads(tids, 2, targetNs);
        // Kept even when the API is unavailable or the session was refused, so
        // a failing binder call is not retried every frame.
        g_adpf.sessionRequested = true;
        g_adpf.emuTid = emuTid;
        g_adpf.gpuTid = gpuTid;
        g_adpf.targetNs = targetNs;
        LOGI("ADPF threads emu=%d gpu=%d target=%.2f ms session=%d", emuTid, gpuTid, targetNs / 1e6,
             emucorer::adpf::HasSession() ? 1 : 0);
    }
    if (g_adpf.previousFrameCompleted) {
        int64_t actualNs = emucorer::adpf::FrameSampleNs(nowNs - g_adpf.lastFrameNs);
#ifndef NDEBUG
        if (reportWork) actualNs = emucorer::adpf::FrameSampleNs(nowNs - frameBeginNs);
#endif
        if (actualNs > 0) {
            emucorer::adpf::ReportActualDuration(actualNs);
#ifndef NDEBUG
            if (g_adpf.statsStartNs == 0) g_adpf.statsStartNs = nowNs;
            ++g_adpf.statsFrames;
            g_adpf.statsActualNs += actualNs;
            if (nowNs - g_adpf.statsStartNs >= 5'000'000'000LL) {
                LOGI("ADPF reported %d frames, avg %.2f ms vs target %.2f ms", g_adpf.statsFrames,
                     g_adpf.statsActualNs / 1e6 / g_adpf.statsFrames, targetNs / 1e6);
                g_adpf.statsStartNs = nowNs;
                g_adpf.statsFrames = 0;
                g_adpf.statsActualNs = 0;
            }
#endif
        }
    }
    g_adpf.lastFrameNs = nowNs;
    g_adpf.previousFrameCompleted = true;
}

}  // namespace

extern "C" {

// Implemented by the bundled ECR core (libecr_host_interface.cpp);
// lets the app bind explicit memory-card images to the emulated slots.
extern void EmuCoreRSetMemoryCardPathOverride(unsigned slot, const char* path);

// Implemented by the core: overrides the replacement-texture base directory.
extern void EmuCoreRSetTextureReplacementsPathOverride(const char* path);

// Implemented by the core: reports whether a disc image is mounted.
extern bool EmuCoreRHasDiscMedia();
extern int EmuCoreRGetPadAnalogState(int port);
extern bool EmuCoreRIsLoading();
extern bool EmuCoreRSetRewinding(bool enabled);
extern bool EmuCoreRChangeDisc(const char* path);

// Implemented by the core: the memory cards a game has just written to go to their files without the usual delay.
extern void EmuCoreRSaveCardsWhilePaused();

// Implemented by the core: reads the game serial from a disc image.
extern const char* EmuCoreRGetDiscGameCode(const char* path);
extern const char* EmuCoreRGetDiscGameHash(const char* path);
extern void EmuCoreRInitFileAccess(ecr_environment_t environment);

// Implemented by achievements_bridge.cpp: rcheevos client hooks.
extern void EmuCoreRAchievementsInitializeJava(JNIEnv* env);
extern void EmuCoreRAchievementsSetJavaVm(JavaVM* vm);
extern void EmuCoreRAchievementsOnFrame();
extern void EmuCoreRAchievementsWhilePaused();
extern void EmuCoreRAchievementsOnReset();
extern bool EmuCoreRAchievementsTakeGameReset();
extern void EmuCoreRAchievementsOnSessionEnd();

// ---------------------------------------------------------------------------
// JNI: lifecycle.
// ---------------------------------------------------------------------------
JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void*) {
    LOGI("ECR (libecr) frontend loaded (api=%u)", ECR_API_VERSION);
    EmuCoreRAchievementsSetJavaVm(vm);
    JNIEnv* env = nullptr;
    if (vm != nullptr && vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK) {
        EmuCoreRAchievementsInitializeJava(env);
    }
    return JNI_VERSION_1_6;
}

JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_nativeInstallCrashHandler(JNIEnv* env, jobject,
                                                                       jstring logDirectory) {
    if (logDirectory == nullptr) return;
    crash::Install(emucorer::jni::ToString(env, logDirectory).c_str());
}

JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_nativeMarkStage(JNIEnv* env, jobject, jstring stage) {
    if (stage == nullptr) return;
    crash::Mark("%s", emucorer::jni::ToString(env, stage).c_str());
}

JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_nativeInit(JNIEnv* env, jobject, jstring systemDir,
                                                         jstring saveDir, jstring coreAssetsDir) {
    std::lock_guard<std::mutex> lock(g_frontend.mutex);
    g_frontend.system_dir = emucorer::jni::ToString(env, systemDir);
    g_frontend.save_dir = emucorer::jni::ToString(env, saveDir);
    g_frontend.core_assets_dir = emucorer::jni::ToString(env, coreAssetsDir);
    LOGI("nativeInit system=%s save=%s assets=%s", g_frontend.system_dir.c_str(),
         g_frontend.save_dir.c_str(), g_frontend.core_assets_dir.c_str());
    crash::Mark("core paths configured");
}

JNIEXPORT jstring JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_nativeMountArchive(JNIEnv* env, jobject, jint fd) {
    const std::string path = emucorer::archive_disc::Mount(fd);
    return path.empty() ? nullptr : emucorer::jni::NewString(env, path);
}

JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_nativeUnmountArchive(JNIEnv* env, jobject, jstring path) {
    if (!path) return;
    emucorer::archive_disc::Unmount(emucorer::jni::ToString(env, path));
}

JNIEXPORT jstring JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_nativeMountFiles(JNIEnv* env, jobject, jobjectArray names,
                                                              jintArray descriptors) {
    const jsize count = env->GetArrayLength(names);
    if (count != env->GetArrayLength(descriptors)) return nullptr;
    std::vector<jint> fds(static_cast<size_t>(count));
    env->GetIntArrayRegion(descriptors, 0, count, fds.data());
    std::vector<std::pair<std::string, int>> files;
    for (jsize i = 0; i < count; i++) {
        auto* const name = static_cast<jstring>(env->GetObjectArrayElement(names, i));
        files.emplace_back(emucorer::jni::ToString(env, name), fds[static_cast<size_t>(i)]);
        env->DeleteLocalRef(name);
    }
    const std::string path = emucorer::archive_disc::MountFiles(files);
    return path.empty() ? nullptr : emucorer::jni::NewString(env, path);
}

JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_nativeSetSaveDirectory(JNIEnv* env, jobject,
                                                                    jstring saveDir) {
    std::lock_guard<std::mutex> lock(g_frontend.mutex);
    g_frontend.save_dir = emucorer::jni::ToString(env, saveDir);
    LOGI("nativeSetSaveDirectory save=%s", g_frontend.save_dir.c_str());
}

JNIEXPORT jlong JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_createSession(JNIEnv*, jobject) {
    {
        std::lock_guard<std::mutex> lock(g_frontend.mutex);
        g_frontend.present_source_width = 0;
        g_frontend.present_source_height = 0;
        g_frontend.av_info_refresh_pending.store(true);
    }
    {
        std::lock_guard<std::mutex> lock(g_frontend.core_mutex);
        if (!g_frontend.core_initialized) {
            crash::Mark("ecr_init start");
            ecr_set_environment(EnvironmentCallback);
            ecr_set_video_refresh(EcrVideoRefresh);
            ecr_set_audio_sample(EcrAudioSample);
            ecr_set_audio_sample_batch(EcrAudioSampleBatch);
            ecr_set_input_poll(EcrInputPoll);
            ecr_set_input_state(EcrInputState);
            ecr_init();
            g_frontend.core_initialized = true;
            crash::Mark("ecr_init done");
        }
    }
    // Default both controller ports to a DualShock. The core keeps it in
    // digital mode until a game enables analog/rumble, and games that probe
    // the pad type at boot (Tekken 3) need a DualShock from power-on.
    ecr_set_controller_port_device(0, ECR_DEVICE_PS_DUALSHOCK);
    ecr_set_controller_port_device(1, ECR_DEVICE_PS_DUALSHOCK);
    // Non-zero opaque handle. The core itself is a singleton.
    return reinterpret_cast<jlong>(&g_frontend);
}

JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_destroySession(JNIEnv*, jobject, jlong handle) {
    if (handle == 0) return;
    g_adpf_requested_target_ns.store(0, std::memory_order_release);
    AdpfClose();
    EmuCoreRAchievementsOnSessionEnd();
    {
        std::lock_guard<std::mutex> lock(g_memory_card_events_mutex);
        g_memory_card_events.clear();
    }
    std::lock_guard<std::mutex> lock(g_frontend.core_mutex);
    crash::Mark("session destroy begin core=%d game=%d", g_frontend.core_initialized ? 1 : 0,
                g_frontend.game_loaded ? 1 : 0);
    const emucorer::RendererPause pause;
    DestroyHardwareRendererContext();
    if (g_frontend.game_loaded) {
        ecr_unload_game();
        g_frontend.game_loaded = false;
    }
    if (g_frontend.core_initialized) {
        ecr_deinit();
        g_frontend.core_initialized = false;
    }
    crash::Mark("core shut down");
    DestroyHardwareContext();
    vulkan::Destroy();
    crash::Mark("session destroy done");
}

// ---------------------------------------------------------------------------
// JNI: configuration.
// ---------------------------------------------------------------------------
JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_nativeSetShaderEffect(JNIEnv*, jobject, jint effect) {
    const int clamped = effect < 0 ? 0 : (effect > 5 ? 5 : static_cast<int>(effect));
    g_shader_effect.store(clamped, std::memory_order_relaxed);
    vulkan::SetShaderEffect(clamped);
    g_frontend.redraw_wanted = true;
    LOGI("Shader effect = %d", clamped);
}

JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_nativeSetShaderPreset(JNIEnv* env, jobject, jstring path,
                                                                    jboolean enabled) {
    const std::string value = emucorer::jni::ToString(env, path);
    emucorer::shader_chain::SetPreset(value, enabled == JNI_TRUE);
    g_frontend.redraw_wanted = true;
    LOGI("Shader preset enabled=%d path=%s", enabled == JNI_TRUE ? 1 : 0,
         emucorer::shader_chain::PresetPath().c_str());
}

JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_nativeSetOption(JNIEnv* env, jobject, jstring key,
                                                              jstring value) {
    if (key == nullptr || value == nullptr) return;
    const std::string name = emucorer::jni::ToString(env, key);
    std::string text = emucorer::jni::ToString(env, value);
    std::lock_guard<std::mutex> lock(g_frontend.mutex);
    const auto [option, added] = g_frontend.options.try_emplace(name, text);
    // The same value again must not make the core read all of its settings and
    // drop its run-ahead states.
    if (!added && option->second == text) return;
    option->second = std::move(text);
    g_frontend.options_dirty.store(true);
    // Option changes can move the display crop or aspect, so the cached
    // AV info has to be taken again from the core on the next frame.
    g_frontend.av_info_refresh_pending.store(true);
    g_frontend.redraw_wanted = true;
}

// BIOS is handled by the core's directory scanner: the Kotlin layer places the
// selected image in the system directory before calling this.
JNIEXPORT jint JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_loadBios(JNIEnv* env, jobject, jlong handle,
                                                       jstring path) {
    if (handle == 0 || path == nullptr) return -1;
    const std::string bios_path = emucorer::jni::ToString(env, path);
    if (bios_path.empty()) return -2;
    std::lock_guard<std::mutex> lock(g_frontend.mutex);
    // Expose the exact file to the core's BIOS auto-detection by pointing all
    // three region options at the same basename within the system directory.
    const size_t slash = bios_path.find_last_of("/\\");
    const std::string name = slash == std::string::npos ? bios_path : bios_path.substr(slash + 1);
    g_frontend.options[option_key::kBiosNtscU] = name;
    g_frontend.options[option_key::kBiosNtscJ] = name;
    g_frontend.options[option_key::kBiosPal] = name;
    LOGI("BIOS configured: %s", bios_path.c_str());
    return 0;
}

// Boots the core with no content. ECR treats an empty/none path as a
// BIOS-only boot (System::Boot handles an empty filename), which creates the
// GPU and display so ecr_run() is safe. Without this the frame loop runs
// before ecr_load_game and segfaults on the null GPU.
JNIEXPORT jint JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_loadBiosOnly(JNIEnv*, jobject, jlong handle) {
    if (handle == 0) return -1;
    std::lock_guard<std::mutex> lock(g_frontend.core_mutex);
    if (g_frontend.game_loaded) {
        ecr_unload_game();
        g_frontend.game_loaded = false;
    }
    ecr_game_info info{};
    info.path = nullptr;
    info.data = nullptr;
    info.size = 0;
    info.meta = nullptr;
    crash::Mark("ecr_load_game (BIOS only)");
    if (!ecr_load_game(&info)) {
        LOGE("ecr_load_game (BIOS only) failed");
        crash::Mark("ecr_load_game (BIOS only) returned false");
        return -3;
    }
    g_frontend.game_loaded = true;
    crash::Mark("BIOS-only boot ok");
    LOGI("BIOS-only boot ok");
    return 0;
}

// ---------------------------------------------------------------------------
// JNI: content.
// ---------------------------------------------------------------------------
JNIEXPORT jint JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_loadDisc(JNIEnv* env, jobject, jlong handle,
                                                       jstring path) {
    if (handle == 0 || path == nullptr) return -1;
    const std::string game_path = emucorer::jni::ToString(env, path);
    if (game_path.empty()) return -2;

    std::lock_guard<std::mutex> lock(g_frontend.core_mutex);
    if (g_frontend.game_loaded) {
        ecr_unload_game();
        g_frontend.game_loaded = false;
    }
    ecr_game_info info{};
    info.path = game_path.c_str();
    info.data = nullptr;
    info.size = 0;
    info.meta = nullptr;
    crash::Mark("ecr_load_game disc (%s)", game_path.rfind("archive://", 0) == 0 ? "archive" : "file");
    if (!ecr_load_game(&info)) {
        LOGE("ecr_load_game failed for %s", game_path.c_str());
        crash::Mark("ecr_load_game returned false");
        return -3;
    }
    g_frontend.game_loaded = true;
    crash::Mark("disc boot ok");
    LOGI("ecr_load_game ok: %s", game_path.c_str());
    return 0;
}

JNIEXPORT jint JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_loadDiscFd(JNIEnv*, jobject, jlong handle, jint fd,
                                                         jlong offset, jlong size) {
    if (handle == 0 || fd < 0) return -1;
    (void)offset;
    (void)size;
    // /proc/self/fd/<fd> stays valid as long as the caller keeps the descriptor
    // open, which the Kotlin layer guarantees for the duration of the session.
    const std::string game_path = "/proc/self/fd/" + std::to_string(fd);
    std::lock_guard<std::mutex> lock(g_frontend.core_mutex);
    if (g_frontend.game_loaded) {
        ecr_unload_game();
        g_frontend.game_loaded = false;
    }
    ecr_game_info info{};
    info.path = game_path.c_str();
    if (!ecr_load_game(&info)) {
        LOGE("ecr_load_game failed for fd %d (%s)", fd, game_path.c_str());
        return -3;
    }
    g_frontend.game_loaded = true;
    return 0;
}

JNIEXPORT jint JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_changeDisc(JNIEnv* env, jobject, jlong handle,
                                                       jstring path) {
    if (handle == 0 || path == nullptr) return -1;
    const std::string game_path = emucorer::jni::ToString(env, path);
    if (game_path.empty()) return -2;
    std::lock_guard<std::mutex> lock(g_frontend.core_mutex);
    if (!g_frontend.game_loaded) return -1;
    return EmuCoreRChangeDisc(game_path.c_str()) ? 0 : -3;
}

JNIEXPORT jstring JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_pollMemoryCardEvent(JNIEnv* env, jobject) {
    std::lock_guard<std::mutex> lock(g_memory_card_events_mutex);
    if (g_memory_card_events.empty())
        return nullptr;
    const std::string path = g_memory_card_events.front();
    g_memory_card_events.pop_front();
    return emucorer::jni::NewString(env, path);
}

JNIEXPORT jint JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_reset(JNIEnv*, jobject, jlong handle) {
    if (handle == 0) return -1;
    ecr_reset();
    EmuCoreRAchievementsOnReset();
    emucorer::shader_chain::ResetHistory();
    AdpfBreakChain();
    return 0;
}

// ---------------------------------------------------------------------------
// JNI: per-frame execution.
// ---------------------------------------------------------------------------
static std::atomic<bool> g_rewinding{false};

JNIEXPORT jboolean JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_setRewinding(JNIEnv*, jobject, jboolean enabled) {
    const bool possible = EmuCoreRSetRewinding(enabled == JNI_TRUE);
    g_rewinding.store(enabled == JNI_TRUE && possible, std::memory_order_relaxed);
    return possible ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_runFrame(JNIEnv*, jobject, jlong handle) {
    if (handle == 0) return;
    EnsureHardwareContext();
    if (EmuCoreRAchievementsTakeGameReset()) {
        ecr_reset();
        emucorer::shader_chain::ResetHistory();
    }
    const int64_t beginNs = AdpfMonotonicNs();
    g_frontend.redraw_wanted.store(false, std::memory_order_relaxed);
    const bool rewinding = g_rewinding.load(std::memory_order_relaxed);
    static bool was_rewinding = false;
    // Achievements see a rewound game as one that loaded a state.
    if (was_rewinding && !rewinding) EmuCoreRAchievementsOnReset();
    was_rewinding = rewinding;
    ecr_run();
    if (!rewinding) EmuCoreRAchievementsOnFrame();
    AdpfOnFrameCompleted(beginNs);
}

JNIEXPORT jboolean JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_redrawFrame(JNIEnv*, jobject, jlong handle) {
    if (handle == 0) return JNI_FALSE;
    EmuCoreRSaveCardsWhilePaused();
    EmuCoreRAchievementsWhilePaused();
    if (!g_frontend.redraw_wanted.load(std::memory_order_relaxed)) return JNI_FALSE;
    {
        std::lock_guard<std::mutex> lock(g_frontend.mutex);
        if (g_frontend.window == nullptr) return JNI_FALSE;
    }
    // Asked for before the frame is drawn: a change during it needs another one.
    g_frontend.redraw_wanted = false;
    // Where the graphics API doesn't work, the game goes on with the software renderer.
    if (!EnsureHardwareContext() && g_frontend.requested_renderer != core_renderer::kSoftware &&
        !vulkan::IsGivenUp() && !g_gl.failed) {
        return JNI_FALSE;
    }
    EmuCoreRSyncRenderer();
    g_frontend.redrawn = false;
    g_frontend.redrawing = true;
    // No later frame makes up for one that is lost, as when the window was turned and its images are made anew.
    for (int attempt = 0; attempt < 3 && !g_frontend.redrawn; attempt++) {
        ecr_show_frame();
        EmuCoreRSyncRenderer();
    }
    g_frontend.redrawing = false;
    return g_frontend.redrawn ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_setPerformanceHintTarget(JNIEnv*, jobject,
                                                                      jlong targetNs) {
    const int64_t target = targetNs > 0 ? static_cast<int64_t>(targetNs) : 0;
    g_adpf_requested_target_ns.store(target, std::memory_order_release);
    if (target == 0) {
        AdpfClose();
    } else {
        AdpfBreakChain();
    }
}

JNIEXPORT jint JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_setSurface(JNIEnv* env, jobject, jlong handle,
                                                         jobject surface, jint renderer) {
    if (handle == 0) return -1;
    if (surface == nullptr) {
        AdpfClose();
    } else {
        AdpfBreakChain();
    }
    ANativeWindow* probe_window = nullptr;
    uint32_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(g_frontend.mutex);
        if (g_frontend.window != nullptr) {
            ANativeWindow_release(g_frontend.window);
            g_frontend.window = nullptr;
        }
        if (surface != nullptr) {
            g_frontend.window = ANativeWindow_fromSurface(env, surface);
            emucorer::SetWindowFrameRate(g_frontend.window, g_frontend.window_frame_rate);
        }
        g_frontend.window_generation++;
        g_frontend.redraw_wanted = true;
        g_frontend.requested_renderer = renderer;
        g_frontend.options[option_key::kRenderer] = RendererOptionForInteger(renderer);
        probe_window = g_frontend.window;
        generation = g_frontend.window_generation;
        if (probe_window != nullptr) ANativeWindow_acquire(probe_window);
    }
    LOGI("setSurface renderer=%d window=%s", renderer,
         probe_window != nullptr ? "attached" : "detached");

    int result = 0;
    if (probe_window != nullptr && renderer == core_renderer::kVulkan &&
        !vulkan::Prepare(probe_window, generation)) {
        LOGE("Vulkan is unavailable for the requested surface");
        crash::Mark("surface: Vulkan prepare failed");
        result = -2;
    } else if (probe_window != nullptr) {
        crash::Mark("surface attached renderer=%d", renderer);
    }
    if (probe_window != nullptr) ANativeWindow_release(probe_window);
    return result;
}

JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_setWindowFrameRate(JNIEnv*, jobject, jfloat frameRate) {
    std::lock_guard<std::mutex> lock(g_frontend.mutex);
    g_frontend.window_frame_rate = frameRate;
    emucorer::SetWindowFrameRate(g_frontend.window, frameRate);
}

JNIEXPORT jint JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_getMaxTextureSize(JNIEnv*, jobject, jboolean use_vulkan) {
    return static_cast<jint>(use_vulkan ? vulkan::GetMaxImageSize() : GetMaxGlTextureSize());
}

JNIEXPORT jboolean JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_ensureHardwareContext(JNIEnv*, jobject) {
    // Called from the frame worker before draining state operations so the GL
    // context (thread-affine) exists before serialization touches the GPU.
    return EnsureHardwareContext() ? JNI_TRUE : JNI_FALSE;
}

// ---------------------------------------------------------------------------
// JNI: input.
// ---------------------------------------------------------------------------
JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_setPadButtons(JNIEnv*, jobject, jlong handle,
                                                            jint port, jint buttons) {
    if (handle == 0 || port < 0 || port > 1) return;
    g_frontend.pad_buttons[port].store(static_cast<uint16_t>(buttons & 0xFFFF));
}

JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_setPadAnalog(JNIEnv*, jobject, jlong handle, jint port,
                                                           jint lx, jint ly, jint rx, jint ry) {
    if (handle == 0 || port < 0 || port > 1) return;
    auto to_axis = [](jint value) -> int16_t {
        const int centered = static_cast<int>(value) - 128;
        int scaled = centered * 256;
        if (scaled > 32767) scaled = 32767;
        if (scaled < -32768) scaled = -32768;
        return static_cast<int16_t>(scaled);
    };
    g_frontend.pad_analog[port][0].store(to_axis(lx));
    g_frontend.pad_analog[port][1].store(to_axis(ly));
    g_frontend.pad_analog[port][2].store(to_axis(rx));
    g_frontend.pad_analog[port][3].store(to_axis(ry));
}

JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_setPadAnalogMode(JNIEnv*, jobject, jlong handle,
                                                               jint port, jboolean enabled) {
    if (handle == 0 || port < 0 || port > 1) return;
    g_frontend.pad_analog_mode[port].store(enabled == JNI_TRUE);
    ecr_set_controller_port_device(static_cast<unsigned>(port),
                                     enabled == JNI_TRUE ? ECR_DEVICE_PS_DUALSHOCK : ECR_DEVICE_JOYPAD);
}

JNIEXPORT jint JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_getPadState(JNIEnv*, jobject, jlong handle, jint port) {
    if (handle == 0 || port < 0 || port > 1) return -1;
    const int analog = g_frontend.pad_analog_mode[port].load() ? 1 : 0;
    const int large = g_frontend.rumble_strong[port].load();
    const int small = g_frontend.rumble_weak[port].load();
    // Bit 17: the game has the DualShock in analog mode (not just a DualShock attached).
    const int game_analog = EmuCoreRGetPadAnalogState(port) == 1 ? 1 : 0;
    return (game_analog << 17) | (analog << 16) | (large << 8) | small;
}

// ---------------------------------------------------------------------------
// JNI: save states (ECR serialization).
// ---------------------------------------------------------------------------
JNIEXPORT jint JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_saveState(JNIEnv* env, jobject, jlong handle,
                                                        jstring path) {
    if (handle == 0 || path == nullptr) return -1;
    AdpfBreakChain();
    const size_t size = ecr_serialize_size();
    if (size == 0) return -2;
    const std::unique_ptr<uint8_t[]> buffer(new uint8_t[size]);  // the size is the largest one, so not cleared
    if (!ecr_serialize(buffer.get(), size)) return -3;
    const size_t payload_size = SerializedStatePayloadSize(buffer.get(), size);
    FILE* file = fopen(emucorer::jni::ToString(env, path).c_str(), "wb");
    if (file == nullptr) return -4;
    const size_t written = fwrite(buffer.get(), 1, payload_size, file);
    const bool closed = fclose(file) == 0;
    return written == payload_size && closed ? 0 : -5;
}

JNIEXPORT jint JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_loadState(JNIEnv* env, jobject, jlong handle,
                                                        jstring path) {
    if (handle == 0 || path == nullptr) return -1;
    FILE* file = fopen(emucorer::jni::ToString(env, path).c_str(), "rb");
    if (file == nullptr) return -2;
    fseek(file, 0, SEEK_END);
    const long length = ftell(file);
    fseek(file, 0, SEEK_SET);
    std::vector<uint8_t> buffer(length > 0 ? static_cast<size_t>(length) : 0);
    const size_t read = fread(buffer.data(), 1, buffer.size(), file);
    fclose(file);
    if (buffer.empty()) return -2;
    if (read != buffer.size() || !ecr_unserialize(buffer.data(), buffer.size())) return -3;
    // A session that was started anew while paused, as for another renderer, has only shown an empty picture so far.
    g_frontend.redraw_wanted = true;
    emucorer::shader_chain::ResetHistory();
    AdpfBreakChain();
    EmuCoreRAchievementsOnReset();
    return 0;
}

JNIEXPORT jint JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_createMemoryCard(JNIEnv* env, jobject, jstring path) {
    if (path == nullptr) return -1;
    const std::string card_path = emucorer::jni::ToString(env, path);
    FILE* file = fopen(card_path.c_str(), "rb");
    if (file != nullptr) {
        fclose(file);
        return 0;
    }
    file = fopen(card_path.c_str(), "wb");
    if (file == nullptr) return -2;
    const std::vector<uint8_t> formatted = BuildFormattedMemoryCard();
    const size_t written = fwrite(formatted.data(), 1, formatted.size(), file);
    // What is still in the buffer is written now, and the storage may be full.
    const bool closed = fclose(file) == 0;
    if (written == formatted.size() && closed) return 0;
    remove(card_path.c_str());  // half a card would pass for a card the next time
    return -3;
}

JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_setMemoryCardPath(JNIEnv* env, jobject, jint slot,
                                                                jstring path) {
    if (slot < 0 || slot > 1) return;
    const std::string value = emucorer::jni::ToString(env, path);
    EmuCoreRSetMemoryCardPathOverride(static_cast<unsigned>(slot),
                                      value.empty() ? nullptr : value.c_str());
}

JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_setTextureReplacementsPathOverride(JNIEnv* env,
                                                                                jobject,
                                                                                jstring path) {
    const std::string value = emucorer::jni::ToString(env, path);
    EmuCoreRSetTextureReplacementsPathOverride(value.empty() ? nullptr : value.c_str());
}

JNIEXPORT jboolean JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_hasDiscMedia(JNIEnv*, jobject, jlong handle) {
    if (handle == 0 || !g_frontend.game_loaded) return JNI_FALSE;
    return EmuCoreRHasDiscMedia() ? JNI_TRUE : JNI_FALSE;
}

// Disc metadata for the library layer: "title\nserial\nserial" (the app uses
// the serial; the title stays filename-derived because the core has no game database).
JNIEXPORT jstring JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_getDiscMetadata(JNIEnv* env, jobject, jstring path) {
    if (path == nullptr) return nullptr;
    {
        // A session sets this up too; before the first one a mounted disc couldn't be opened.
        static std::once_flag file_access;
        std::lock_guard<std::mutex> lock(g_frontend.core_mutex);
        if (!g_frontend.core_initialized)
            std::call_once(file_access, [] { EmuCoreRInitFileAccess(EnvironmentCallback); });
    }
    const char* code = EmuCoreRGetDiscGameCode(emucorer::jni::ToString(env, path).c_str());
    const std::string serial = code != nullptr ? code : "";
    if (serial.empty()) return nullptr;
    const std::string payload = serial + "\n" + serial + "\n" + serial;
    return emucorer::jni::NewString(env, payload);
}

// Only for the disc of a running game, whose files can be opened by now.
JNIEXPORT jstring JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_getDiscHash(JNIEnv* env, jobject, jstring path) {
    if (path == nullptr) return nullptr;
    const char* hash = EmuCoreRGetDiscGameHash(emucorer::jni::ToString(env, path).c_str());
    return hash != nullptr ? emucorer::jni::NewString(env, hash) : nullptr;
}

// ---------------------------------------------------------------------------
// JNI: cheats. The Kotlin layer writes the active GameShark-style codes into a
// PCSX .cht container; each [*Section] becomes one ECR cheat whose
// instructions are applied every emulated frame by the core.
// ---------------------------------------------------------------------------
JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_loadCheats(JNIEnv* env, jobject, jstring path) {
    ecr_cheat_reset();
    if (path == nullptr) return;
    std::ifstream file(emucorer::jni::ToString(env, path));
    if (!file.is_open()) return;

    std::string line;
    std::string code;
    unsigned index = 0;
    auto flush = [&]() {
        if (!code.empty()) {
            ecr_cheat_set(index++, true, code.c_str());
            code.clear();
        }
    };
    while (std::getline(file, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
            line.pop_back();
        const size_t start = line.find_first_not_of(" \t");
        if (start == std::string::npos) continue;
        const std::string trimmed = line.substr(start);
        if (trimmed[0] == '[') {
            flush();
            continue;
        }
        if (trimmed[0] == '/' && trimmed.size() > 1 && trimmed[1] == '/') continue;
        if (code.empty()) {
            code = trimmed;
        } else {
            code += ' ';
            code += trimmed;
        }
    }
    flush();
    LOGI("Loaded %u cheats", index);
}

JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_clearCheats(JNIEnv*, jobject) {
    ecr_cheat_reset();
}

// ---------------------------------------------------------------------------
// JNI: diagnostics.
// ---------------------------------------------------------------------------
JNIEXPORT jstring JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_getSystemInfo(JNIEnv* env, jobject) {
    ecr_system_info info{};
    ecr_get_system_info(&info);
    std::string name = info.library_name != nullptr ? info.library_name : "ECR";
    // AGP's debug native build defines _DEBUG, which the core surfaces as
    // "ECR Debug"/"ECR DebugFast". Present the stable name.
    const size_t debug_suffix = name.find(" Debug");
    if (debug_suffix != std::string::npos) name.erase(debug_suffix);
    std::string text = name;
    text += " ";
    text += info.library_version != nullptr ? info.library_version : "unknown";
    return emucorer::jni::NewString(env, text);
}

JNIEXPORT jstring JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_getDiagnostics(JNIEnv* env, jobject) {
    std::lock_guard<std::mutex> lock(g_frontend.mutex);
    char buffer[512];
    snprintf(buffer, sizeof(buffer),
             "{\"core\":\"ECR\",\"initialized\":%d,\"game\":%d,\"renderer\":%d,\"w\":%u,\"h\":%u}",
             g_frontend.core_initialized ? 1 : 0, g_frontend.game_loaded ? 1 : 0,
             g_frontend.requested_renderer, g_frontend.frame_width, g_frontend.frame_height);
    return emucorer::jni::NewString(env, buffer);
}

JNIEXPORT jint JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_apiVersion(JNIEnv*, jobject) {
    return static_cast<jint>(ECR_API_VERSION);
}

// Size of the last frame as width << 16 | height: the internal resolution of the hardware renderers.
JNIEXPORT jint JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_getFrameSize(JNIEnv*, jobject, jlong handle) {
    if (handle == 0) return 0;
    ecr_system_av_info info{};
    ecr_get_system_av_info(&info);
    std::lock_guard<std::mutex> lock(g_frontend.mutex);
    const unsigned width = g_frontend.frame_width != 0 ? g_frontend.frame_width : info.geometry.base_width;
    const unsigned height = g_frontend.frame_height != 0 ? g_frontend.frame_height : info.geometry.base_height;
    return static_cast<jint>((width << 16) | (height & 0xFFFFu));
}

// Destination rectangle the current presenter letterboxes the emulated frame
// into, in window pixels: {left, top, right, bottom}. Mirrors the GL, Vulkan
// and software present paths (aspect ratio, display crop, stretch) so app-side
// overlays such as the side artwork frame the emulated image exactly instead
// of guessing from the raw frame pixel size.
JNIEXPORT jfloatArray JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_getPresentRect(JNIEnv* env, jobject) {
    // Called by the UI at any time, so the core itself is not asked.
    int win_width = 0;
    int win_height = 0;
    unsigned source_width = 0;
    unsigned source_height = 0;
    double display_aspect = 0.0;
    {
        std::lock_guard<std::mutex> lock(g_frontend.mutex);
        if (g_frontend.window == nullptr) return nullptr;
        win_width = ANativeWindow_getWidth(g_frontend.window);
        win_height = ANativeWindow_getHeight(g_frontend.window);
        source_width = g_frontend.present_source_width;
        source_height = g_frontend.present_source_height;
        display_aspect = g_frontend.aspect_ratio;
    }
    if (win_width <= 0 || win_height <= 0 || source_width == 0 || source_height == 0) return nullptr;

    if (display_aspect <= 0.0 || !std::isfinite(display_aspect)) display_aspect = 4.0 / 3.0;

    const DisplayCropRect crop = ClampDisplayCrop(CurrentDisplayCrop(), source_width, source_height);
    if (IsCropActive(crop)) {
        const unsigned cropped_width = source_width - crop.left - crop.right;
        const unsigned cropped_height = source_height - crop.top - crop.bottom;
        display_aspect *= (static_cast<double>(cropped_width) / static_cast<double>(source_width)) /
                          (static_cast<double>(cropped_height) / static_cast<double>(source_height));
    }

    const PresentRect dst = AspectRatioStretchRequested()
        ? PresentRect{0, 0, win_width, win_height}
        : FitDisplayRect(win_width, win_height, display_aspect);

    jfloatArray result = env->NewFloatArray(4);
    if (result == nullptr) return nullptr;
    const jfloat values[4] = {static_cast<jfloat>(dst.x), static_cast<jfloat>(dst.y),
                              static_cast<jfloat>(dst.x + dst.width),
                              static_cast<jfloat>(dst.y + dst.height)};
    env->SetFloatArrayRegion(result, 0, 4, values);
    return result;
}

JNIEXPORT jlong JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_getGpuThreadCpuTimeNanos(JNIEnv*, jobject) {
    const int32_t tid = EmuCoreRGetGpuThreadId();
    if (tid <= 0) return 0;
    // The clock of a thread by its id, as pthread_getcpuclockid makes it; an ended thread gives an error.
    const auto clock = static_cast<clockid_t>((~static_cast<uint32_t>(tid) << 3) | 6u);
    timespec time{};
    if (clock_gettime(clock, &time) != 0) return 0;
    return static_cast<jlong>(time.tv_sec) * 1'000'000'000LL + time.tv_nsec;
}

JNIEXPORT jint JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_getGamePictureCount(JNIEnv*, jobject) {
    return static_cast<jint>(EmuCoreRGetGamePictureCount());
}

JNIEXPORT jdouble JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_getFrameRate(JNIEnv*, jobject, jlong handle) {
    if (handle == 0) return 0.0;
    ecr_system_av_info info{};
    ecr_get_system_av_info(&info);
    return info.timing.fps;
}

JNIEXPORT jboolean JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_isLoading(JNIEnv*, jobject, jlong handle) {
    return handle != 0 && EmuCoreRIsLoading() ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jlongArray JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_getAvInfo(JNIEnv* env, jobject, jlong handle) {
    if (handle == 0) return nullptr;
    ecr_system_av_info info{};
    ecr_get_system_av_info(&info);
    const jlong values[6] = {
        static_cast<jlong>(info.geometry.base_width),
        static_cast<jlong>(info.geometry.base_height),
        static_cast<jlong>(info.geometry.max_width),
        static_cast<jlong>(info.geometry.max_height),
        static_cast<jlong>(info.timing.fps),
        static_cast<jlong>(info.timing.sample_rate),
    };
    jlongArray result = env->NewLongArray(6);
    if (result != nullptr) env->SetLongArrayRegion(result, 0, 6, values);
    return result;
}

// ---------------------------------------------------------------------------
// JNI: presentation options.
// ---------------------------------------------------------------------------
JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_setFrameSkip(JNIEnv*, jobject, jint frames) {
    int clamped = frames;
    if (clamped < 0) clamped = 0;
    if (clamped > 4) clamped = 4;
    g_frontend.frame_skip.store(clamped, std::memory_order_relaxed);
}

JNIEXPORT void JNICALL
Java_com_sbro_emucorer_core_NativeCoreBridge_setDisplayCrop(JNIEnv*, jobject, jint left, jint top,
                                                            jint right, jint bottom) {
    const auto clamp = [](jint value) {
        if (value < 0) return 0;
        if (value > 64) return 64;
        return static_cast<int>(value);
    };
    const int l = clamp(left);
    const int t = clamp(top);
    const int r = clamp(right);
    const int b = clamp(bottom);
    g_frontend.crop_left.store(l, std::memory_order_relaxed);
    g_frontend.crop_top.store(t, std::memory_order_relaxed);
    g_frontend.crop_right.store(r, std::memory_order_relaxed);
    g_frontend.crop_bottom.store(b, std::memory_order_relaxed);
    vulkan::SetDisplayCrop(l, t, r, b);
    g_frontend.redraw_wanted = true;
}

}  // extern "C"
