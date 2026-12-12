#version 450

// NPR（Toon）片段着色器：光照色阶量化 + 阈值高光 + 边缘光 + 距离雾。
// 输出线性颜色，交换链 sRGB 编码。
// 约定：params1.w（色阶数）< 0.5 时按"无光照"材质处理（眼睛/口内/脸部辅助），
// 直接输出 albedo × base_color + 自发光，不参与色阶与阴影，避免五官被切碎。

layout(location = 0) in vec3 in_world_position;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec2 in_uv;
layout(location = 3) in vec3 in_color;

layout(set = 0, binding = 0) uniform FrameUniforms {
    mat4 view_projection;
    vec4 camera_position;
    vec4 sun_direction;  // xyz = 指向太阳，w = 强度
    vec4 sun_color;
    vec4 ambient_color;
    mat4 light_view_projection[4];  // 每级联光源投影（已含图集象限映射）
    vec4 shadow_params;  // x = 启用, y = bias, z = 1/图集尺寸, w = 级联数
    vec4 cascade_splits;  // 各联末端距离（世界单位）
    vec4 sdf_bounds_min;
    vec4 sdf_bounds_size;
    vec4 gi_params;
    vec4 world_gi_bounds_min;
    vec4 world_gi_bounds_size;
    vec4 point_light_count;
    vec4 point_lights[64];
    vec4 environment_params;
    vec4 fog_color;   // rgb = 雾色（线性）
    vec4 fog_params;  // x = 密度, y = 基准高度, z = 高度衰减, w = 起始距离
} frame;

layout(set = 1, binding = 0) uniform sampler2D albedo_texture;
layout(set = 5, binding = 0) uniform sampler2D irradiance_texture;
layout(set = 6, binding = 0) uniform sampler2D shadow_texture;
layout(set = 11, binding = 0) uniform sampler2D emissive_texture;
layout(set = 17, binding = 0) uniform sampler2D emissive_factor_texture;

layout(push_constant) uniform PushConstants {
    mat4 model;
    vec4 base_color;
    vec4 params0;  // x = 高光强度，zw = 贴图平铺倍数
    vec4 params1;  // z = 边缘光强度，w = 色阶数（< 0.5 = 无光照）
    vec4 params2;  // x = alpha cutoff（0 = 关闭）
} pc;

layout(location = 0) out vec4 out_color;

vec2 directionToEquirectUV(vec3 direction) {
    return vec2(atan(direction.z, direction.x) * 0.15915494309 + 0.5,
                acos(clamp(direction.y, -1.0, 1.0)) * 0.31830988618);
}

// 距离雾：按相机距离与高度衰减做空气透视（密度为 0 时恒等）。
vec3 applyDistanceFog(vec3 color, vec3 world_position) {
    const float height = max(world_position.y - frame.fog_params.y, 0.0);
    const float density = frame.fog_params.x * exp(-height * frame.fog_params.z);
    const float distance =
        max(length(world_position - frame.camera_position.xyz) - frame.fog_params.w, 0.0);
    return mix(color, frame.fog_color.rgb, 1.0 - exp(-distance * density));
}

float shadowFactor(vec3 world_position, vec3 normal) {
    if (frame.shadow_params.x < 0.5) {
        return 1.0;
    }
    // 级联选择：按到相机的欧氏距离近似视图深度
    float view_distance = length(world_position - frame.camera_position.xyz);
    int cascade = 0;
    if (view_distance > frame.cascade_splits.x) {
        cascade = 1;
    }
    if (view_distance > frame.cascade_splits.y) {
        cascade = 2;
    }
    if (view_distance > frame.cascade_splits.z) {
        cascade = 3;
    }
    const vec3 sample_position = world_position + normal * 0.045;
    vec4 light = frame.light_view_projection[cascade] * vec4(sample_position, 1.0);
    vec3 proj = light.xyz / light.w;
    // xy 是 NDC -1..1（图集空间），z 是 Vulkan 深度 0..1（不能再缩放）
    proj.xy = proj.xy * 0.5 + 0.5;
    if (proj.x < 0.0 || proj.x > 1.0 || proj.y < 0.0 || proj.y > 1.0 ||
        proj.z < 0.0 || proj.z > 1.0) {
        return 1.0;
    }
    const float bias = frame.shadow_params.y;
    const float texel = frame.shadow_params.z;
    // 级联按 2x2 排进图集；采样内缩 3 texel，避免 PCSS 偏移跨到相邻级联
    const vec2 quadrant_origin =
        vec2(float(cascade & 1), float((cascade >> 1) & 1)) * 0.5;
    const vec2 uv_min = quadrant_origin + texel * 3.0;
    const vec2 uv_max = quadrant_origin + 0.5 - texel * 3.0;
    // PCSS：先估计遮挡物平均深度（blocker search），再按半影大小做 PCF。
    // 搜索半径与最大半影一致，避免边缘漏掉 blocker。
    const float search_radius = texel * 3.0;
    float blocker_depth = 0.0;
    float blocker_count = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            const vec2 sample_uv =
                clamp(proj.xy + vec2(x, y) * search_radius, uv_min, uv_max);
            const float depth = texture(shadow_texture, sample_uv).r;
            if (depth < proj.z - bias) {
                blocker_depth += depth;
                blocker_count += 1.0;
            }
        }
    }
    if (blocker_count < 0.5) {
        return 1.0;
    }
    blocker_depth /= blocker_count;
    const float light_size = 0.045;
    const float penumbra = clamp(
        (proj.z - blocker_depth) / max(blocker_depth, 1e-4) * light_size,
        texel, texel * 3.0);
    float sum = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            const vec2 sample_uv =
                clamp(proj.xy + vec2(x, y) * penumbra, uv_min, uv_max);
            const float depth = texture(shadow_texture, sample_uv).r;
            sum += (proj.z - bias <= depth) ? 1.0 : 0.0;
        }
    }
    return sum / 9.0;
}

// 8x8 Bayer 屏幕空间抖动（LOD 过渡互补丢弃用）。
float bayer8x8(vec2 position) {
    const float matrix[64] = float[64](
        0.0, 32.0, 8.0, 40.0, 2.0, 34.0, 10.0, 42.0,
        48.0, 16.0, 56.0, 24.0, 50.0, 18.0, 58.0, 26.0,
        12.0, 44.0, 4.0, 36.0, 14.0, 46.0, 6.0, 38.0,
        60.0, 28.0, 52.0, 20.0, 62.0, 30.0, 54.0, 22.0,
        3.0, 35.0, 11.0, 43.0, 1.0, 33.0, 9.0, 41.0,
        51.0, 19.0, 59.0, 27.0, 49.0, 17.0, 57.0, 25.0,
        15.0, 47.0, 7.0, 39.0, 13.0, 45.0, 5.0, 37.0,
        63.0, 31.0, 55.0, 23.0, 61.0, 29.0, 53.0, 21.0);
    const ivec2 cell = ivec2(mod(position, 8.0));
    return matrix[cell.y * 8 + cell.x] / 64.0;
}

void main() {
    // LOD dither 过渡：近级 z=fade、远级 z=-1-fade（互补丢弃，互不重叠）
    if (pc.params2.z > -2.5) {
        const bool second = pc.params2.z < -0.5;
        const float fade = second ? (-1.0 - pc.params2.z) : pc.params2.z;
        const float threshold = bayer8x8(gl_FragCoord.xy);
        if (second) {
            if (threshold >= fade) {
                discard;
            }
        } else if (threshold < fade) {
            discard;
        }
    }
    vec4 texel = texture(albedo_texture, in_uv * pc.params0.zw);
    if (pc.params2.x > 0.0 && texel.a * pc.base_color.a < pc.params2.x) {
        discard;
    }
    vec3 albedo = texel.rgb * pc.base_color.rgb * in_color;

    // 自发光：直接叠加，不受光照/阴影影响（黑纹理 = 无自发光）
    const vec3 emissive = texture(emissive_texture, in_uv * pc.params0.zw).rgb *
                          texture(emissive_factor_texture, vec2(0.5)).rgb;

    // 无光照材质：脸部辅助/眼睛/口内等，用 albedo 平铺 + 自发光
    if (pc.params1.w < 0.5) {
        const vec3 flat_color = albedo * (0.86 + 0.14 * frame.ambient_color.rgb) + emissive;
        out_color = vec4(applyDistanceFog(flat_color, in_world_position),
                         texel.a * pc.base_color.a);
        return;
    }

    vec3 normal = normalize(in_normal);
    vec3 light_dir = normalize(frame.sun_direction.xyz);
    vec3 view_dir = normalize(frame.camera_position.xyz - in_world_position);
    vec3 half_vector = normalize(light_dir + view_dir);

    // 色阶量化：把 [0,1] 的漫反射压成 N 档
    float steps = max(pc.params1.w, 1.0);
    float ndotl = max(dot(normal, light_dir), 0.0);
    float band = floor(ndotl * steps + 0.5) / steps;

    vec3 sun = frame.sun_color.rgb * frame.sun_direction.w;
    vec3 diffuse = albedo * sun * band;
    vec3 irradiance = texture(irradiance_texture, directionToEquirectUV(normal)).rgb;
    vec3 ambient = albedo * (frame.ambient_color.rgb + irradiance * 0.45);

    // 阈值高光：只有高光峰值附近保留，形成卡通高光块
    float specular_raw = pow(max(dot(normal, half_vector), 0.0), 64.0);
    float specular = smoothstep(0.45, 0.55, specular_raw) * pc.params0.x * band;

    // 边缘光：视角越掠射越亮（替代几何描边的轻量方案）
    float rim = pow(1.0 - max(dot(normal, view_dir), 0.0), 2.5) * pc.params1.z;

    float shadow = shadowFactor(in_world_position, normalize(in_normal));
    vec3 color = ambient + (diffuse + sun * specular) * shadow +
                 mix(albedo, vec3(1.0), 0.5) * rim;

    // 点光：暖灯 / 星屑光。二次元风格下同样做色阶量化，避免写实渐变糊掉块面
    for (int index = 0; index < 16; ++index) {
        if (index >= int(frame.point_light_count.x)) {
            break;
        }
        const vec4 position_radius = frame.point_lights[index * 4];
        const vec4 color_intensity = frame.point_lights[index * 4 + 1];
        const vec3 to_light = position_radius.xyz - in_world_position;
        const float dist = length(to_light);
        if (dist >= position_radius.w) {
            continue;
        }
        const vec3 local_dir = to_light / max(dist, 1e-4);
        const float local_ndotl = max(dot(normal, local_dir), 0.0);
        if (local_ndotl <= 0.0) {
            continue;
        }
        float attenuation = clamp(1.0 - dist / position_radius.w, 0.0, 1.0);
        attenuation *= attenuation;
        const float local_band = floor(local_ndotl * steps + 0.5) / steps;
        color += albedo * color_intensity.rgb * color_intensity.w * attenuation *
                 local_band;
    }
    out_color = vec4(applyDistanceFog(color + emissive, in_world_position),
                     texel.a * pc.base_color.a);
}
