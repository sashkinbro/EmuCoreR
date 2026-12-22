#version 450
// EmuCoreR frontend post-processing vertex shader (Vulkan).
// Generated SPIR-V is checked in as shader_effects_spv.h; see regen_spirv.ps1.

layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec2 v_pixel;

layout(push_constant) uniform PushConstants {
    vec4 dst_rect;
    vec4 src_rect;
    vec2 out_size;
    float effect;
    float quarter_turns;
} pc;

void main() {
    vec2 uv = vec2(float(gl_VertexIndex & 1), float((gl_VertexIndex >> 1) & 1)) * 2.0;
    vec2 pos = pc.dst_rect.xy + uv * pc.dst_rect.zw;
    vec2 clip = pos * 2.0 - 1.0;
    // Clockwise, the way the panel is turned against the window.
    int turns = int(pc.quarter_turns + 0.5);
    if (turns == 1) clip = vec2(-clip.y, clip.x);
    else if (turns == 2) clip = -clip;
    else if (turns == 3) clip = vec2(clip.y, -clip.x);
    gl_Position = vec4(clip, 0.0, 1.0);
    v_uv = pc.src_rect.xy + uv * pc.src_rect.zw;
    v_pixel = uv * pc.out_size;
}
