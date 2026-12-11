#version 450
// 2D 精灵片元：图集采样乘顶点色（颜色图集按 sRGB 解码）。
layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_color;

layout(set = 1, binding = 0) uniform sampler2D atlas_texture;

layout(location = 0) out vec4 out_color;

void main() {
    vec4 texel = texture(atlas_texture, v_uv);
    out_color = texel * v_color;
}
