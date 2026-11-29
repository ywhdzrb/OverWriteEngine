#version 450

// 后处理合成：场景 + Bloom → ACES 色调映射 → 暗角。
// set1 = 场景颜色，set2 = Bloom 结果（TextureSlot::Normal）。

layout(location = 0) in vec2 in_uv;

layout(set = 1, binding = 0) uniform sampler2D scene_texture;
layout(set = 2, binding = 0) uniform sampler2D bloom_texture;

layout(push_constant) uniform CompositePush {
    vec4 params;  // x = Bloom 强度
} pc;

layout(location = 0) out vec4 out_color;

void main() {
    vec3 scene = texture(scene_texture, in_uv).rgb;
    vec3 bloom = texture(bloom_texture, in_uv).rgb;
    vec3 color = scene + bloom * pc.params.x;

    // ACES（Narkowicz 近似，线性空间）
    color = (color * (2.51 * color + 0.03)) / (color * (2.43 * color + 0.59) + 0.14);

    vec2 centered = in_uv - 0.5;
    color *= 1.0 - dot(centered, centered) * 0.8;
    out_color = vec4(clamp(color, 0.0, 1.0), 1.0);
}
