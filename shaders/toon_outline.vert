#version 450

// Toon 几何描边（inverted hull）：沿世界法线挤出顶点，先渲染深色外壳，
// 本体随后绘制覆盖内部，轮廓处保留外壳形成描边。
// 挤出宽度在 push constant params2.z（世界单位）。

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_normal;

layout(set = 0, binding = 0) uniform FrameUniforms {
    mat4 view_projection;
    vec4 camera_position;
    vec4 sun_direction;
    vec4 sun_color;
    vec4 ambient_color;
} frame;

layout(push_constant) uniform PushConstants {
    mat4 model;
    vec4 base_color;
    vec4 params0;
    vec4 params1;
    vec4 params2;  // z = 描边宽度（世界单位）
} pc;

void main() {
    vec4 world = pc.model * vec4(in_position, 1.0);
    // 逆转置法线：非均匀缩放下挤出方向正确
    const mat3 normal_matrix = transpose(inverse(mat3(pc.model)));
    world.xyz += normalize(normal_matrix * in_normal) * pc.params2.z;
    gl_Position = frame.view_projection * world;
}
