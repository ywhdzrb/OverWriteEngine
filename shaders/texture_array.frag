#version 450
// 测试用：按 push constant 指定的 layer/lod 采样 2D 数组纹理。
layout(location = 0) in vec2 out_uv;

layout(set = 1, binding = 0) uniform sampler2DArray test_array;

layout(push_constant) uniform Push {
    float layer;
    float lod;
} push;

layout(location = 0) out vec4 out_color;

void main() {
    out_color = textureLod(test_array, vec3(out_uv, push.layer), push.lod);
}
