#version 450

// 阴影 pass：alpha test（树叶/草卡）。
// set1 = albedo（不透明材质绑白纹理），set2 = 1x1 cutoff（不透明材质绑 0.5）。

layout(location = 0) in vec2 in_uv;

layout(set = 1, binding = 0) uniform sampler2D albedo_texture;
layout(set = 2, binding = 0) uniform sampler2D alpha_cutoff_texture;

void main() {
    const float cutoff = texture(alpha_cutoff_texture, vec2(0.5)).r;
    if (texture(albedo_texture, in_uv).a < cutoff) {
        discard;
    }
}
