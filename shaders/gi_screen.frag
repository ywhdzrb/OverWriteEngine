#version 450

// 屏幕空间 GI（Lumen 风格最小闭环）：从场景深度重建世界坐标与法线，
// 在场景 SDF 中沿余弦半球做软光追，输出可见表面的间接光。
// 每帧方向按像素 + 帧号抖动，配合 gi_reproject.frag 做时间累积降噪。
// 依赖：set14 = GiUniforms（inv VP / 上一帧 VP / SDF 范围 / 相机），
//       set1 = 深度，set13 = 场景 SDF（R = 世界空间距离，GBA = 反照率）。

layout(location = 0) in vec2 in_uv;
layout(location = 0) out vec4 out_gi;

layout(set = 14, binding = 0) uniform GiUniforms {
    mat4 inv_view_projection;
    mat4 prev_view_projection;
    vec4 sdf_bounds_min;   // xyz = 世界包围盒最小
    vec4 sdf_bounds_size;  // xyz = 世界包围盒尺寸
    vec4 camera_position;  // xyz = 相机世界坐标
    vec4 params;           // x = 帧种子，y = 强度
    vec4 screen;           // x = 宽，y = 高，z = 1/宽，w = 1/高
} gi;

layout(set = 1, binding = 0) uniform sampler2D depth_texture;
layout(set = 13, binding = 0) uniform sampler3D sdf_texture;

// 世界坐标 → SDF 距离（超出包围盒视为无穷远）
float sampleSceneSdf(vec3 world_position) {
    const vec3 uv = (world_position - gi.sdf_bounds_min.xyz) / gi.sdf_bounds_size.xyz;
    if (any(lessThan(uv, vec3(0.0))) || any(greaterThan(uv, vec3(1.0)))) {
        return 1e3;
    }
    return texture(sdf_texture, uv).r;
}

// 世界坐标 → SDF 表面反照率（GBA）
vec3 sampleSceneSdfAlbedo(vec3 world_position) {
    const vec3 uv = (world_position - gi.sdf_bounds_min.xyz) / gi.sdf_bounds_size.xyz;
    return texture(sdf_texture, clamp(uv, vec3(0.0), vec3(1.0))).gba;
}

// 12 位哈希：像素 + 帧种子 → 伪随机数（蓝噪声近似）
float hash12(vec2 value) {
    vec3 p = fract(vec3(value.xyx) * 0.1031);
    p += dot(p, p.yzx + 33.33);
    return fract((p.x + p.y) * p.z);
}

// 单次软光追：沿方向步进至表面，取反照率作为一次反弹；
// 命中后再做 3 个方向的短程二次追踪，近似一次间接反弹。
vec3 traceOnce(vec3 origin, vec3 direction, vec2 pixel, float frame_seed) {
    float t = 0.35;
    for (int step = 0; step < 8; ++step) {
        const vec3 position = origin + direction * t;
        const float distance = sampleSceneSdf(position);
        if (distance < 0.12) {
            const vec3 albedo = sampleSceneSdfAlbedo(position);
            vec3 second_bounce = vec3(0.0);
            for (int k = 0; k < 3; ++k) {
                const float r1 = hash12(pixel + vec2(float(k) * 13.7, frame_seed * 5.1));
                const float r2 = hash12(pixel * 1.7 + vec2(frame_seed * 3.3, float(k) * 7.9));
                const float cos_theta = sqrt(1.0 - r1);
                const float sin_theta = sqrt(r1);
                const float phi = 6.2831853 * r2;
                // 以命中点法线近似朝上的半球（SDF 无表面法线，用水平面近似）
                const vec3 second_direction =
                    normalize(vec3(cos(phi) * sin_theta, cos_theta, sin(phi) * sin_theta));
                float second_t = 0.25;
                for (int m = 0; m < 3; ++m) {
                    const vec3 second_position = position + 0.3 * second_direction +
                                                 second_direction * second_t;
                    const float second_distance = sampleSceneSdf(second_position);
                    if (second_distance < 0.12) {
                        second_bounce += sampleSceneSdfAlbedo(second_position);
                        break;
                    }
                    second_t += max(second_distance, 0.12);
                }
            }
            return albedo * (0.75 + 0.25 * second_bounce / 3.0);
        }
        t += max(distance, 0.12);
        if (t > 3.5) {
            break;
        }
    }
    return vec3(0.0);
}

void main() {
    const float depth = texture(depth_texture, in_uv).r;
    if (depth >= 1.0) {
        out_gi = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }

    // 深度 → 世界坐标（Vulkan NDC：y 向下，z 0..1）
    const vec4 ndc = vec4(in_uv * 2.0 - 1.0, depth, 1.0);
    const vec4 world_h = gi.inv_view_projection * ndc;
    const vec3 world_position = world_h.xyz / world_h.w;

    // 屏幕空间导数重建世界法线，并翻转到朝向相机
    const vec3 normal = normalize(cross(dFdx(world_position), dFdy(world_position)));
    const vec3 view_direction = gi.camera_position.xyz - world_position;
    const vec3 surface_normal = dot(normal, view_direction) < 0.0 ? -normal : normal;

    // 切线基
    const vec3 helper = abs(surface_normal.y) < 0.95 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
    const vec3 tangent = normalize(cross(surface_normal, helper));
    const vec3 bitangent = cross(surface_normal, tangent);

    const vec3 origin = world_position + surface_normal * 0.4;
    const vec2 pixel = gl_FragCoord.xy;
    const float frame_seed = gi.params.x;
    const int kSamples = 6;
    vec3 sum = vec3(0.0);
    for (int k = 0; k < kSamples; ++k) {
        const float r1 = hash12(pixel + vec2(float(k) * 11.3, frame_seed * 9.7));
        const float r2 = hash12(pixel * 2.3 + vec2(frame_seed * 7.1, float(k) * 5.3));
        // 余弦加权半球 + 黄金角分层，帧间方向独立
        const float cos_theta = sqrt(1.0 - r1);
        const float sin_theta = sqrt(r1);
        const float phi = 6.2831853 * fract((float(k) + r2) / float(kSamples) +
                                            frame_seed * 0.6180339);
        const vec3 direction = normalize(tangent * cos(phi) * sin_theta +
                                         bitangent * sin(phi) * sin_theta +
                                         surface_normal * cos_theta);
        sum += traceOnce(origin, direction, pixel, frame_seed + float(k) * 1.618);
    }
    out_gi = vec4(sum / float(kSamples) * gi.params.y, 1.0);
}
