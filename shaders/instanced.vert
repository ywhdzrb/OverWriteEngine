#version 450

// 实例化顶点着色器：模型矩阵（locations 4-7）与逆转置法线矩阵（locations 8-10）
// 均来自实例属性（binding 1）。法线矩阵由 CPU 计算，非均匀缩放精确。

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec2 in_uv;
layout(location = 3) in vec3 in_color;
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
    mat4 model;  // 实例化路径忽略（每实例矩阵来自顶点属性）
    vec4 base_color;
    vec4 params0;
    vec4 params1;
    vec4 params2;
} pc;

layout(location = 0) out vec3 out_world_position;
layout(location = 1) out vec3 out_normal;
layout(location = 2) out vec2 out_uv;
layout(location = 3) out vec3 out_color;

void main() {
    mat4 model = mat4(in_model_0, in_model_1, in_model_2, in_model_3);
    vec4 world_position = model * vec4(in_position, 1.0);
    // 风摆：params2.w = 强度（0 = 静止；负值为 PBR 探针捕获），时间在 sun_color.w
    const float wind = pc.params2.w;
    if (wind > 0.0) {
        const float time = frame.sun_color.w;
        const float height_factor = max(in_position.y + 0.5, 0.0);
        const float phase = dot(world_position.xz, vec2(0.15, 0.17)) + time * 1.6;
        world_position.x += sin(phase) * wind * height_factor * 0.12;
        world_position.z += cos(phase * 0.8) * wind * height_factor * 0.08;
    }
    out_world_position = world_position.xyz;
    // 逆转置法线矩阵（每实例由 CPU 计算）：非均匀缩放精确
    const mat3 normal_matrix = mat3(in_normal_0.xyz, in_normal_1.xyz, in_normal_2.xyz);
    out_normal = normal_matrix * in_normal;
    out_uv = in_uv;
    out_color = in_color;
    gl_Position = frame.view_projection * world_position;
}
