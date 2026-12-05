#version 450

// 实例化顶点着色器：模型矩阵来自实例属性（binding 1，locations 4-7）。
// 适用于共享网格+材质的大量静态/半静态物体；非均匀缩放的实体会得到近似法线。

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec2 in_uv;
layout(location = 3) in vec3 in_color;
layout(location = 4) in vec4 in_model_0;
layout(location = 5) in vec4 in_model_1;
layout(location = 6) in vec4 in_model_2;
layout(location = 7) in vec4 in_model_3;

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
    out_world_position = world_position.xyz;
    // 线性部分变换法线（均匀缩放精确；非均匀缩放为近似值，片元端归一化）
    out_normal = mat3(model) * in_normal;
    out_uv = in_uv;
    out_color = in_color;
    gl_Position = frame.view_projection * world_position;
}
