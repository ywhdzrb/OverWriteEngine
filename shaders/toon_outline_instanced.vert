#version 450

// Toon 几何描边（实例化）：模型矩阵与逆转置法线矩阵来自实例属性
// （binding 1，locations 4-10）。
// 宽度在 push constant params2.z（屏幕高度比例，组内统一），与距离无关。

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_normal;
layout(location = 4) in vec4 in_model_0;
layout(location = 5) in vec4 in_model_1;
layout(location = 6) in vec4 in_model_2;
layout(location = 7) in vec4 in_model_3;
layout(location = 8) in vec4 in_normal_0;
layout(location = 9) in vec4 in_normal_1;
layout(location = 10) in vec4 in_normal_2;

layout(set = 0, binding = 0) uniform FrameUniforms {
    mat4 view_projection;
    vec4 camera_position;
    vec4 sun_direction;
    vec4 sun_color;
    vec4 ambient_color;
} frame;

layout(push_constant) uniform PushConstants {
    mat4 model;  // 实例化路径忽略
    vec4 base_color;
    vec4 params0;
    vec4 params1;
    vec4 params2;  // z = 描边宽度（屏幕高度比例）
} pc;

void main() {
    const mat4 model = mat4(in_model_0, in_model_1, in_model_2, in_model_3);
    const mat3 normal_matrix = mat3(in_normal_0.xyz, in_normal_1.xyz, in_normal_2.xyz);
    const vec4 world = model * vec4(in_position, 1.0);
    const vec3 world_normal = normalize(normal_matrix * in_normal);
    vec4 clip = frame.view_projection * world;
    const vec4 clip_normal = frame.view_projection * vec4(world_normal, 0.0);
    vec2 dir = clip_normal.xy;
    const float len = length(dir);
    dir = len > 1e-5 ? dir / len : normalize(clip.xy + vec2(1e-5));
    clip.xy += dir * pc.params2.z * clip.w;
    gl_Position = clip;
}
