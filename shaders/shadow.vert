#version 450

// 阴影深度 pass：输出光空间位置与 UV，供片段阶段做 alpha 裁剪。

layout(location = 0) in vec3 in_position;
layout(location = 2) in vec2 in_uv;

layout(push_constant) uniform ShadowPush {
    mat4 light_view_projection;
    mat4 model;
} pc;

layout(location = 0) out vec2 out_uv;

void main() {
    gl_Position = pc.light_view_projection * pc.model * vec4(in_position, 1.0);
    out_uv = in_uv;
}
