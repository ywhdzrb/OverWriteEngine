#version 450

// 片段着色器（默认 Lambert）：方向光（Lambert 漫反射 + Blinn-Phong 高光）+ 环境光 + 纹理。
// 输出线性颜色，交换链为 sRGB 格式时由硬件编码；sRGB 贴图采样时已解码。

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
    vec4 sdf_bounds_min;   // 场景 SDF 世界包围盒最小
    vec4 sdf_bounds_size;  // 场景 SDF 世界包围盒尺寸
    vec4 gi_params;        // x = 每像素 SDF 间接光缩放（有累积 GI 纹理时为 0）
    vec4 world_gi_bounds_min;
    vec4 world_gi_bounds_size;
    vec4 point_light_count;
    // 每灯：[位置 xyz, 半径] [颜色 rgb, 强度] [聚光方向 xyz, cos 外锥]
    // [SDF 阴影开关, 0,0,0]
    vec4 point_lights[64];
} frame;

layout(set = 1, binding = 0) uniform sampler2D albedo_texture;
layout(set = 5, binding = 0) uniform sampler2D irradiance_texture;
layout(set = 6, binding = 0) uniform sampler2D shadow_texture;
layout(set = 8, binding = 0) uniform sampler2D layer1_texture;
layout(set = 9, binding = 0) uniform sampler2D layer2_texture;
layout(set = 10, binding = 0) uniform sampler2D splat_texture;
layout(set = 11, binding = 0) uniform sampler2D emissive_texture;
layout(set = 13, binding = 0) uniform sampler3D sdf_texture;
// set15：屏幕空间累积 GI（GiPass 输出；默认黑纹理 = 无贡献）
layout(set = 15, binding = 0) uniform sampler2D gi_texture;
layout(set = 16, binding = 0) uniform sampler3D world_gi_texture;
layout(set = 17, binding = 0) uniform sampler2D emissive_factor_texture;
// set20：光追太阳阴影遮罩（R=可见度，默认白纹理 = 无阴影）
layout(set = 20, binding = 0) uniform sampler2D shadow_mask_texture;

// 场景 SDF 采样（阶段 1：世界范围固定 [-8, 8]^3）
float sampleSceneSdf(vec3 world_position) {
    const vec3 uv = (world_position - frame.sdf_bounds_min.xyz) / frame.sdf_bounds_size.xyz;
    if (any(lessThan(uv, vec3(0.0))) || any(greaterThan(uv, vec3(1.0)))) {
        return 1000.0;
    }
    return texture(sdf_texture, uv).r;
}

// 局部光软阴影：沿指向灯的方向在场景 SDF 里短步进；alpha 卡片不在 SDF 内
float sdfLocalShadow(vec3 origin, vec3 direction, float max_distance) {
    float result = 1.0;
    float t = 0.05;
    for (int i = 0; i < 12; ++i) {
        const float distance_to_surface = sampleSceneSdf(origin + direction * t);
        result = min(result, 8.0 * distance_to_surface / max(t, 1e-3));
        t += clamp(distance_to_surface, 0.04, 0.5);
        if (result < 0.02 || t > max_distance) {
            break;
        }
    }
    return clamp(result, 0.0, 1.0);
}

// 场景 SDF 命中点的表面反照率（GBA）
vec3 sampleSceneSdfAlbedo(vec3 world_position) {
    const vec3 uv = (world_position - frame.sdf_bounds_min.xyz) / frame.sdf_bounds_size.xyz;
    return texture(sdf_texture, uv).gba;
}

// 单方向 trace（含二次 march）
vec3 sdfTraceOnce(vec3 origin, vec3 direction) {
    float t = 0.3;
    for (int i = 0; i < 8; ++i) {
        const vec3 sample_point = origin + direction * t;
        const float d = sampleSceneSdf(sample_point);
        if (d < 0.15) {
            const vec3 hit_albedo = sampleSceneSdfAlbedo(sample_point);
            float t2 = 0.3;
            for (int j = 0; j < 4; ++j) {
                const vec3 second_point = sample_point + direction * t2;
                const float d2 = sampleSceneSdf(second_point);
                if (d2 < 0.15) {
                    return hit_albedo * 0.6 + sampleSceneSdfAlbedo(second_point) * 0.4;
                }
                t2 += max(d2, 0.2);
                if (t2 > 3.0) {
                    break;
                }
            }
            return hit_albedo * 0.8;
        }
        t += max(d, 0.15);
        if (t > 4.0) {
            break;
        }
    }
    return vec3(0.0);
}

// 屏幕空间蓝噪声近似（hash 抖动，逐像素不同）
float sdfJitter(vec2 pixel) {
    return fract(sin(dot(pixel, vec2(12.9898, 78.233))) * 43758.5453);
}

// SDF GI：多方向抖动（4 个绕法线方向，角度按屏幕坐标蓝噪声抖动）trace 后平均
vec3 sdfIndirectLight(vec3 world_position, vec3 normal) {
    const vec3 tangent = normalize(abs(normal.y) < 0.9 ? cross(normal, vec3(0.0, 1.0, 0.0))
                                                       : cross(normal, vec3(1.0, 0.0, 0.0)));
    const vec3 bitangent = cross(normal, tangent);
    vec3 sum = vec3(0.0);
    const float jitter = sdfJitter(gl_FragCoord.xy) * 6.2831853;
    for (int k = 0; k < 4; ++k) {
        const float angle = 6.2831853 * float(k) * 0.25 + jitter;
        const vec3 direction = normalize(normal + tangent * cos(angle) * 0.55 +
                                         bitangent * sin(angle) * 0.55);
        sum += sdfTraceOnce(world_position, direction);
    }
    return sum * 0.25;
}

// SDF 环境光遮蔽：沿法线逐步采样，表面附近距离越小遮蔽越强（Lumen 风格软光追的 AO 部分）
float sdfAmbientOcclusion(vec3 world_position, vec3 normal) {
    float occlusion = 0.0;
    float scale = 1.0;
    for (int i = 1; i <= 5; ++i) {
        const float h = 0.02 + 0.06 * float(i);
        const float d = sampleSceneSdf(world_position + normal * h);
        occlusion += max(h - d, 0.0) * scale;
        scale *= 0.8;
    }
    return clamp(1.0 - 2.5 * occlusion, 0.0, 1.0);
}


layout(push_constant) uniform PushConstants {
    mat4 model;
    vec4 base_color;
    vec4 params0;  // x = 高光强度，y = 高光指数，zw = 贴图平铺倍数
    vec4 params1;  // PBR/Toon 参数（本模型忽略）
    vec4 params2;  // x = alpha cutoff（0 = 关闭）
} pc;

layout(location = 0) out vec4 out_color;


vec2 directionToEquirectUV(vec3 direction) {
    return vec2(atan(direction.z, direction.x) * 0.15915494309 + 0.5,
                acos(clamp(direction.y, -1.0, 1.0)) * 0.31830988618);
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
    // 沿法线偏移采样点：曲面（球/圆柱）斜对光源时，单纯深度 bias
    // 会在表面留下大块自阴影 acne，随视角滑动看起来像光影闪烁/果冻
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
// 选有序抖动而非蓝噪声纹理：零资产依赖、结果确定可测；8x8 提供 64 级覆盖，
// 无 TAA 时图案比 4x4 更细。若后续引入 TAA/时空蓝噪声可替换此函数。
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
    // 地形 splat：params1.w > 0.5 时按权重图混合两层地表（R=层1、G=层2）
    if (pc.params1.w > 0.5) {
        const vec2 splat_uv = in_uv * pc.params0.zw;
        const vec4 weights = texture(splat_texture, splat_uv);
        const vec3 layer1 = texture(layer1_texture, splat_uv * 8.0).rgb;
        const vec3 layer2 = texture(layer2_texture, splat_uv * 16.0).rgb;
        albedo = mix(albedo, layer1, weights.r);
        albedo = mix(albedo, layer2, weights.g);
    }

    vec3 normal = normalize(in_normal);
    vec3 light_dir = normalize(frame.sun_direction.xyz);
    vec3 view_dir = normalize(frame.camera_position.xyz - in_world_position);

    float ndotl = max(dot(normal, light_dir), 0.0);
    vec3 diffuse = albedo * frame.sun_color.rgb * frame.sun_direction.w * ndotl;
    // 点光（Lambert 漫反射，无阴影）
    for (int index = 0; index < 16; ++index) {
        if (index >= int(frame.point_light_count.x)) {
            break;
        }
        const vec4 position_radius = frame.point_lights[index * 4];
        const vec4 color_intensity = frame.point_lights[index * 4 + 1];
        const vec4 spot = frame.point_lights[index * 4 + 2];
        const vec4 shadow_info = frame.point_lights[index * 4 + 3];
        const vec3 to_light = position_radius.xyz - in_world_position;
        const float distance_to_light = length(to_light);
        if (distance_to_light >= position_radius.w) {
            continue;
        }
        const vec3 local_dir = to_light / max(distance_to_light, 1e-4);
        float attenuation = clamp(1.0 - distance_to_light / position_radius.w, 0.0, 1.0);
        attenuation *= attenuation;
        if (spot.w >= 0.0) {
            const float cos_direction = dot(-local_dir, normalize(spot.xyz));
            const float cos_inner = mix(spot.w, 1.0, 0.7);
            attenuation *= smoothstep(spot.w, cos_inner, cos_direction);
        }
        if (shadow_info.x > 0.5) {
            attenuation *= sdfLocalShadow(in_world_position + normal * 0.02, local_dir,
                                          distance_to_light);
        }
        diffuse += albedo * color_intensity.rgb * color_intensity.w * attenuation *
                   max(dot(normal, local_dir), 0.0);
    }
    // 环境漫反射：IBL irradiance 让阴影里保留天空光
    vec3 irradiance = texture(irradiance_texture, directionToEquirectUV(normal)).rgb;
    const vec3 sdf_indirect =
        sdfIndirectLight(in_world_position, normalize(in_normal));
    // 屏幕空间累积 GI：直接取可见像素已降噪的间接光（有纹理时逐像素追踪被关闭）
    const vec3 accumulated_gi =
        texture(gi_texture, gl_FragCoord.xy / vec2(textureSize(gi_texture, 0))).rgb;
    // 世界空间 GI 缓存：离屏返回/屏幕 GI 缺失时仍能提供间接光
    vec3 world_gi = vec3(0.0);
    const vec3 world_gi_uv =
        (in_world_position - frame.world_gi_bounds_min.xyz) / frame.world_gi_bounds_size.xyz;
    if (all(greaterThanEqual(world_gi_uv, vec3(0.0))) &&
        all(lessThanEqual(world_gi_uv, vec3(1.0)))) {
        world_gi = texture(world_gi_texture, world_gi_uv).rgb;
    }
    // 屏幕 GI 有效时优先用它；世界缓存只作为屏幕 GI 缺失时的回退，
    // 避免旧世界体素的残留 GI 长期覆盖当前光照
    // 屏幕 GI 越弱（远处/遮挡边缘），越依赖平滑后的世界缓存；
    // 二选一会在远处屏幕 GI 噪声和世界体素之间来回切换，形成亮度跳变
    const float gi_luma = dot(accumulated_gi, vec3(0.3333));
    // 世界缓存有三帧延迟，移动时不同帧槽的体素内容不一致，远处地面
    // 会来回切换亮度。只在屏幕 GI 几乎为 0（真正屏外）时才用世界缓存，
    // 地面远处交给屏幕 GI，屏外补光强度减半避免切换突变
    const float gi_weight = smoothstep(0.0005, 0.002, gi_luma);
    const vec3 cached_gi = mix(world_gi * 0.5, accumulated_gi, gi_weight);
    vec3 ambient = albedo *
                   (frame.ambient_color.rgb + irradiance * 0.55 +
                    sdf_indirect * frame.ambient_color.rgb * 0.6 * frame.gi_params.x +
                    cached_gi) *
                   sdfAmbientOcclusion(in_world_position, normalize(in_normal));

    vec3 half_vector = normalize(light_dir + view_dir);
    float specular = pow(max(dot(normal, half_vector), 0.0), max(pc.params0.y, 1.0)) *
                     pc.params0.x * ndotl;

    const float shadow = shadowFactor(in_world_position, normalize(in_normal));
    const float rt_visibility =
        texture(shadow_mask_texture,
                gl_FragCoord.xy / vec2(textureSize(shadow_mask_texture, 0))).r;
    vec3 color =
        ambient + (diffuse + frame.sun_color.rgb * specular) * shadow * rt_visibility;
    // 自发光：直接叠加，不受光照/阴影影响（黑纹理 = 无自发光）
    const vec3 emissive = texture(emissive_texture, in_uv * pc.params0.zw).rgb *
                          texture(emissive_factor_texture, vec2(0.5)).rgb;
    out_color = vec4(color + emissive, texel.a * pc.base_color.a);
}
