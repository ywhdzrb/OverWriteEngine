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
    vec4 trace_params;     // x = 最大反弹次数（含首次命中）
    vec4 screen;           // x = 宽，y = 高，z = 1/宽，w = 1/高
} gi;

layout(set = 1, binding = 0) uniform sampler2D depth_texture;
layout(set = 13, binding = 0) uniform sampler3D sdf_texture;
layout(set = 11, binding = 0) uniform sampler3D emission_texture;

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

vec3 sampleSceneSdfEmission(vec3 world_position) {
    const vec3 uv = (world_position - gi.sdf_bounds_min.xyz) / gi.sdf_bounds_size.xyz;
    if (any(lessThan(uv, vec3(0.0))) || any(greaterThan(uv, vec3(1.0)))) {
        return vec3(0.0);
    }
    return texture(emission_texture, uv).rgb;
}

// 12 位哈希：像素 + 帧种子 → 伪随机数（蓝噪声近似）
float hash12(vec2 value) {
    vec3 p = fract(vec3(value.xyx) * 0.1031);
    p += dot(p, p.yzx + 33.33);
    return fract((p.x + p.y) * p.z);
}

// SDF 梯度法线（中心差分）：路径追踪每次反弹需要真实表面法线，
// 不能用固定的朝上方向近似。
vec3 sampleSceneSdfNormal(vec3 world_position) {
    const float epsilon = 0.08;
    const vec3 dx = vec3(epsilon, 0.0, 0.0);
    const vec3 dy = vec3(0.0, epsilon, 0.0);
    const vec3 dz = vec3(0.0, 0.0, epsilon);
    const vec3 gradient = vec3(
        sampleSceneSdf(world_position + dx) - sampleSceneSdf(world_position - dx),
        sampleSceneSdf(world_position + dy) - sampleSceneSdf(world_position - dy),
        sampleSceneSdf(world_position + dz) - sampleSceneSdf(world_position - dz));
    const float length_gradient = length(gradient);
    // 粗 SDF 在薄墙附近会形成常数平台，梯度为零；返回零向量交给调用方回退
    return length_gradient > 1e-4 ? gradient / length_gradient : vec3(0.0);
}

// 路径追踪：均匀天空辐射归一化为 1 时，间接光 = Σ（前 k 次反弹反照率乘积）。
// 每一步余弦加权采样新方向，最多 trace_params.x 次反弹（含首次命中）。
vec3 tracePath(vec3 origin, vec3 direction, vec2 pixel, float frame_seed) {
    const int max_bounces = int(gi.trace_params.x);
    // 体素中心到表面的最小距离受分辨率限制；阈值至少覆盖 0.75 个体素，
    // 否则粗 SDF（如 32³/8m）的墙永远差 0.005 打不中。
    const vec3 sdf_resolution = vec3(textureSize(sdf_texture, 0));
    const float sdf_voxel =
        max(gi.sdf_bounds_size.x / sdf_resolution.x,
            max(gi.sdf_bounds_size.y / sdf_resolution.y,
                gi.sdf_bounds_size.z / sdf_resolution.z));
    const float hit_epsilon = max(0.12, sdf_voxel * 0.75);
    vec3 throughput = vec3(1.0);
    vec3 indirect = vec3(0.0);
    for (int bounce = 0; bounce < 4; ++bounce) {
        if (bounce >= max_bounces) {
            break;
        }
        float t = 0.3;
        vec3 position = origin;
        bool hit = false;
        for (int step = 0; step < 16; ++step) {
            position = origin + direction * t;
            const float distance = sampleSceneSdf(position);
            if (distance < hit_epsilon) {
                hit = true;
                break;
            }
            t += max(distance, 0.12);
            if (t > gi.trace_params.y) {
                break;
            }
        }
        if (!hit) {
            break;
        }
        // 自发光直接按当前路径吞吐量累加；随后仍按反照率继续反射
        indirect += throughput * sampleSceneSdfEmission(position);
        throughput *= sampleSceneSdfAlbedo(position);
        indirect += throughput;
        // 下一次反弹：以 SDF 梯度法线为基准的余弦半球采样
        vec3 normal = sampleSceneSdfNormal(position);
        if (dot(normal, normal) < 1e-6) {
            // 退化平台：以入射方向反方向作为朝室内的表面法线
            normal = -direction;
        }
        if (dot(normal, direction) > 0.0) {
            normal = -normal;
        }
        const float r1 = hash12(pixel + vec2(float(bounce) * 17.3, frame_seed * 7.7));
        const float r2 = hash12(pixel * 1.9 + vec2(frame_seed * 5.3, float(bounce) * 11.1));
        const float cos_theta = sqrt(1.0 - r1);
        const float sin_theta = sqrt(r1);
        const float phi = 6.2831853 * r2;
        const vec3 helper =
            abs(normal.y) < 0.95 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0);
        const vec3 tangent = normalize(cross(normal, helper));
        const vec3 bitangent = cross(normal, tangent);
        direction = normalize(tangent * cos(phi) * sin_theta +
                              bitangent * sin(phi) * sin_theta + normal * cos_theta);
        origin = position + normal * 0.25;
    }
    return indirect;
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
        sum += tracePath(origin, direction, pixel, frame_seed + float(k) * 1.618);
    }
    out_gi = vec4(sum / float(kSamples) * gi.params.y, 1.0);
}
