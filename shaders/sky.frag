#version 450

// 程序化天空：高度渐变 + 太阳光晕。HDR 环境贴图只用于 IBL 环境光与反射，
// 不在天空直接显示（森林 HDR 的天顶是树冠，直接显示会像世界倒挂）。

layout(location = 0) in vec2 in_uv;

layout(set = 0, binding = 0) uniform FrameUniforms {
    mat4 view_projection;
    vec4 camera_position;
    vec4 sun_direction;
    vec4 sun_color;
    vec4 ambient_color;
} frame;

layout(set = 4, binding = 0) uniform sampler2D environment_texture;

layout(location = 0) out vec4 out_color;

void main() {
    vec2 ndc = in_uv * 2.0 - 1.0;
    vec4 far_point = inverse(frame.view_projection) * vec4(ndc, 1.0, 1.0);
    vec3 direction = normalize(far_point.xyz / far_point.w - frame.camera_position.xyz);

    // 天顶冷蓝 → 地平线暖灰
    float up = clamp(direction.y, 0.0, 1.0);
    vec3 zenith = vec3(0.055, 0.115, 0.26);
    vec3 horizon = vec3(0.50, 0.58, 0.68);
    vec3 sky = mix(horizon, zenith, pow(up, 0.55));
    // 地平线以下压暗成远山雾
    sky = mix(vec3(0.34, 0.38, 0.42), sky, smoothstep(-0.12, 0.02, direction.y));

    // 太阳：小核心 + 大范围暖光晕
    vec3 sun_dir = normalize(frame.sun_direction.xyz);
    float cos_angle = max(dot(direction, sun_dir), 0.0);
    float core = pow(cos_angle, 1400.0);
    float glow = pow(cos_angle, 64.0);
    sky += vec3(1.0, 0.85, 0.6) * core * 7.0;
    sky += vec3(1.0, 0.72, 0.45) * glow * 0.12;

    out_color = vec4(sky, 1.0);
}
