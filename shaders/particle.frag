#version 450
// 粒子片元：采样粒子贴图，乘实例颜色；alpha 过低直接丢弃。
// 预设管线是 alpha 混合（srcAlpha, 1-srcAlpha）、深度测试开、深度写关。
layout(location = 0) in vec2 in_uv;
layout(location = 1) in vec4 in_color;

layout(set = 1, binding = 0) uniform sampler2D particle_texture;

layout(location = 0) out vec4 out_color;

void main() {
    const vec4 texel = texture(particle_texture, in_uv);
    const float alpha = texel.a * in_color.a;
    if (alpha < 0.004) {
        discard;
    }
    out_color = vec4(texel.rgb * in_color.rgb, alpha);
}
