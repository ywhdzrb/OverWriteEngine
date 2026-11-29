#version 450

// 阴影深度 pass：只输出光空间位置。

layout(location = 0) in vec3 in_position;

layout(push_constant) uniform ShadowPush {
    mat4 light_view_projection;
    mat4 model;
} pc;

void main() {
    gl_Position = pc.light_view_projection * pc.model * vec4(in_position, 1.0);
}
