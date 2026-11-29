#version 450

// Bloom 亮部提取（LDR 近似）：阈值以上保留。

layout(location = 0) in vec2 in_uv;

layout(set = 1, binding = 0) uniform sampler2D scene_texture;

layout(push_constant) uniform BrightPush {
    vec4 params;  // x = 阈值
} pc;

layout(location = 0) out vec4 out_color;

void main() {
    vec3 color = texture(scene_texture, in_uv).rgb;
    float luma = dot(color, vec3(0.2126, 0.7152, 0.0722));
    float weight = smoothstep(pc.params.x, pc.params.x + 0.35, luma);
    out_color = vec4(color * weight, 1.0);
}
