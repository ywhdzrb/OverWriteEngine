#version 450
// 粒子片元：采样粒子贴图，乘实例颜色；alpha 过低直接丢弃。
// 软粒子：采样场景 SDF（set13），粒子片元接近表面时按距离淡出。
// 预设管线是 alpha 混合（srcAlpha, 1-srcAlpha）、深度测试开、深度写关。
layout(location = 0) in vec2 in_uv;
layout(location = 1) in vec4 in_color;
layout(location = 2) in vec3 in_world;

layout(set = 0, binding = 0) uniform FrameUniforms {
    mat4 view_projection;
} frame;

layout(set = 1, binding = 0) uniform sampler2D particle_texture;
layout(set = 13, binding = 0) uniform sampler3D scene_sdf;
// set21：上一帧场景深度（深度缓冲软粒子；默认 1x1 白纹理 = 无遮挡）
layout(set = 21, binding = 0) uniform sampler2D last_frame_depth;

layout(push_constant) uniform PushConstants {
    vec4 camera_right;
    vec4 camera_up;
    vec4 sdf_bounds_min;
    vec4 sdf_bounds_size;
    vec4 sdf_params;  // x = SDF 淡出距离，y = SDF 开关，z = 深度淡出距离，w 保留
} pc;

// Vulkan 0..1 深度转 view-space 距离；从投影矩阵提取 near/far
float linearizeDepth(float depth) {
    const float near_plane = frame.view_projection[3][2] / frame.view_projection[2][2];
    const float far_plane =
        frame.view_projection[3][2] / (frame.view_projection[2][2] + 1.0);
    return near_plane * far_plane / (far_plane - depth * (far_plane - near_plane));
}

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
    // 深度缓冲软粒子：粒子片元比上一帧场景深度更近时按距离淡入，
    // 消除与几何交界的硬边（默认白纹理深度 1 = 远平面，不淡出）
    if (pc.sdf_params.z > 0.0) {
        const vec2 depth_uv =
            gl_FragCoord.xy / vec2(textureSize(last_frame_depth, 0));
        const float scene_depth = texture(last_frame_depth, depth_uv).r;
        const float scene_view = linearizeDepth(scene_depth);
        const float particle_view = linearizeDepth(gl_FragCoord.z);
        const float fade =
            clamp((scene_view - particle_view) / pc.sdf_params.z, 0.0, 1.0);
        alpha *= fade;
    }
    if (alpha < 0.004) {
        discard;
    }
    out_color = vec4(texel.rgb * in_color.rgb, alpha);
}
