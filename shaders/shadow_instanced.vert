#version 450

// 实例化阴影顶点着色器：模型矩阵来自实例属性（binding 1），投影矩阵来自 push constant。

layout(location = 0) in vec3 in_position;
layout(location = 2) in vec2 in_uv;
layout(location = 4) in vec4 in_model_0;
layout(location = 5) in vec4 in_model_1;
layout(location = 6) in vec4 in_model_2;
layout(location = 7) in vec4 in_model_3;

layout(push_constant) uniform PushConstants {
    mat4 light_view_projection;
    mat4 model;  // 实例化路径忽略
} pc;

layout(location = 0) out vec2 out_uv;

void main() {
    mat4 model = mat4(in_model_0, in_model_1, in_model_2, in_model_3);
    gl_Position = pc.light_view_projection * model * vec4(in_position, 1.0);
    out_uv = in_uv;
}
