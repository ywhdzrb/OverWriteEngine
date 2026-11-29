#version 450

// 离屏后处理示例：灰度 + 暗角。验证离屏颜色附件可被采样。

layout(location = 0) in vec2 in_uv;

layout(set = 1, binding = 0) uniform sampler2D scene_texture;

layout(location = 0) out vec4 out_color;

void main() {
    vec3 color = texture(scene_texture, in_uv).rgb;
    float luma = dot(color, vec3(0.2126, 0.7152, 0.0722));
    color = mix(color, vec3(luma), 0.85);
    vec2 centered = in_uv - 0.5;
    color *= 1.0 - dot(centered, centered) * 0.9;
    out_color = vec4(color, 1.0);
}
