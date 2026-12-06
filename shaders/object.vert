#version 450

// 顶点着色器：位置/法线/UV/顶点色；三种着色模型共用。
// 视图投影来自帧 uniform，模型矩阵来自推送常量。

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec2 in_uv;
layout(location = 3) in vec3 in_color;

layout(set = 0, binding = 0) uniform FrameUniforms {
    mat4 view_projection;
    vec4 camera_position;
    vec4 sun_direction;  // xyz = 指向太阳，w = 强度
    vec4 sun_color;
    vec4 ambient_color;
} frame;

layout(push_constant) uniform PushConstants {
    mat4 model;
    vec4 base_color;
    vec4 params0;
    vec4 params1;
    vec4 params2;  // x = alpha cutoff（0 = 关闭）
} pc;

layout(location = 0) out vec3 out_world_position;
layout(location = 1) out vec3 out_normal;
layout(location = 2) out vec2 out_uv;
layout(location = 3) out vec3 out_color;

void main() {
    vec4 world_position = pc.model * vec4(in_position, 1.0);
    // 风摆：params2.w = 强度（0 = 静止；负值表示 PBR 探针捕获，跳过），时间在 sun_color.w。
    // 局部高度加权（底部不动），世界 xz 决定相位，避免整片同相。
    const float wind = pc.params2.w;
    if (wind > 0.0) {
        const float time = frame.sun_color.w;
        const float height_factor = max(in_position.y + 0.5, 0.0);
        const float phase = dot(world_position.xz, vec2(0.15, 0.17)) + time * 1.6;
        world_position.x += sin(phase) * wind * height_factor * 0.12;
        world_position.z += cos(phase * 0.8) * wind * height_factor * 0.08;
    }
    out_world_position = world_position.xyz;
    // 法线经逆转置变换：非均匀缩放下仍保持垂直于表面
    out_normal = mat3(transpose(inverse(pc.model))) * in_normal;
    out_uv = in_uv;
    out_color = in_color;
    gl_Position = frame.view_projection * world_position;
}
