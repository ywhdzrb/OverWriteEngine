#version 450
// 粒子片元：采样粒子贴图，乘实例颜色；alpha 过低直接丢弃。
// 软粒子：采样场景 SDF（set13），粒子片元接近表面时按距离淡出。
// 预设管线是 alpha 混合（srcAlpha, 1-srcAlpha）、深度测试开、深度写关。
layout(location = 0) in vec2 in_uv;
layout(location = 1) in vec4 in_color;
layout(location = 2) in vec3 in_world;

layout(set = 1, binding = 0) uniform sampler2D particle_texture;
layout(set = 13, binding = 0) uniform sampler3D scene_sdf;

layout(push_constant) uniform PushConstants {
    vec4 camera_right;
    vec4 camera_up;
    vec4 sdf_bounds_min;
    vec4 sdf_bounds_size;
    vec4 sdf_params;
} pc;

layout(location = 0) out vec4 out_color;

void main() {
    const vec4 texel = texture(particle_texture, in_uv);
    float alpha = texel.a * in_color.a;
    if (pc.sdf_params.y > 0.5) {
        const vec3 uv = (in_world - pc.sdf_bounds_min.xyz) / pc.sdf_bounds_size.xyz;
        if (all(greaterThanEqual(uv, vec3(0.0))) && all(lessThanEqual(uv, vec3(1.0)))) {
            const float distance = texture(scene_sdf, uv).r;
            const float fade = clamp(distance / max(pc.sdf_params.x, 0.001), 0.0, 1.0);
            alpha *= fade;
        }
    }
    if (alpha < 0.004) {
        discard;
    }
    out_color = vec4(texel.rgb * in_color.rgb, alpha);
}
