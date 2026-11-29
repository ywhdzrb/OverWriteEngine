#version 450

// 9-tap 高斯模糊（水平/垂直共用，方向由推送常量给出）。

layout(location = 0) in vec2 in_uv;

layout(set = 1, binding = 0) uniform sampler2D scene_texture;

layout(push_constant) uniform BlurPush {
    vec4 direction;  // xy = 方向单位向量，z = 1/尺寸
} pc;

layout(location = 0) out vec4 out_color;

void main() {
    const float weights[5] = float[](0.227027, 0.1945946, 0.1216216, 0.054054, 0.016216);
    vec2 step_vector = pc.direction.xy * pc.direction.z;
    vec3 color = texture(scene_texture, in_uv).rgb * weights[0];
    for (int i = 1; i < 5; ++i) {
        color += texture(scene_texture, in_uv + step_vector * float(i)).rgb * weights[i];
        color += texture(scene_texture, in_uv - step_vector * float(i)).rgb * weights[i];
    }
    out_color = vec4(color, 1.0);
}
