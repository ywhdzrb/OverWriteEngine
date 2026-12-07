#version 450
// 粒子 billboard：顶点是单位 quad（-0.5..0.5），实例提供中心/世界尺寸/颜色；
// 相机 right/up 与 SDF 参数由 push constant 传入，避免为粒子再加一套 view 矩阵。
layout(location = 0) in vec2 in_corner;
layout(location = 1) in vec2 in_uv;
layout(location = 2) in vec3 in_center;
layout(location = 3) in float in_size;
layout(location = 4) in vec4 in_color;

layout(set = 0, binding = 0) uniform FrameUniforms {
    mat4 view_projection;
} frame;

layout(push_constant) uniform PushConstants {
    vec4 camera_right;
    vec4 camera_up;
    vec4 sdf_bounds_min;
    vec4 sdf_bounds_size;
    vec4 sdf_params;
} pc;

layout(location = 0) out vec2 out_uv;
layout(location = 1) out vec4 out_color;
layout(location = 2) out vec3 out_world;

void main() {
    const vec3 world = in_center + pc.camera_right.xyz * (in_corner.x * in_size) +
                       pc.camera_up.xyz * (in_corner.y * in_size);
    gl_Position = frame.view_projection * vec4(world, 1.0);
    out_uv = in_uv;
    out_color = in_color;
    out_world = world;
}
