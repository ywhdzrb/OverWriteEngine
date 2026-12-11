#version 450

// PBR 片段着色器：方向光 Cook-Torrance + 法线/ORM 贴图 + 环境 IBL（等距柱状 HDR）。
// 输出线性颜色，交换链 sRGB 编码。

const float PI = 3.14159265359;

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
    vec4 environment_params;  // x = 是否存在 GGX 预过滤环境
    vec4 fog_color;           // rgb = 雾色（线性）
    vec4 fog_params;          // x = 密度, y = 基准高度, z = 高度衰减, w = 起始距离
} frame;

layout(set = 1, binding = 0) uniform sampler2D albedo_texture;
layout(set = 6, binding = 0) uniform sampler2D shadow_texture;
layout(set = 11, binding = 0) uniform sampler2D emissive_texture;
layout(set = 12, binding = 0) uniform sampler2D occlusion_texture;
layout(set = 2, binding = 0) uniform sampler2D normal_texture;
layout(set = 3, binding = 0) uniform sampler2D metallic_roughness_texture;
layout(set = 4, binding = 0) uniform sampler2D environment_texture;
layout(set = 5, binding = 0) uniform sampler2D irradiance_texture;
layout(set = 13, binding = 0) uniform sampler3D sdf_texture;
// set15：屏幕空间累积 GI（GiPass 输出；默认黑纹理 = 无贡献）
layout(set = 15, binding = 0) uniform sampler2D gi_texture;
layout(set = 16, binding = 0) uniform sampler3D world_gi_texture;
layout(set = 17, binding = 0) uniform sampler2D emissive_factor_texture;
layout(set = 18, binding = 0) uniform sampler2D prefiltered_environment_texture;
// set19：屏幕空间反射（RGB=上一帧反射色，A=命中掩码）
layout(set = 19, binding = 0) uniform sampler2D ssr_texture;
// set22/23：纹理化 SDF 反射（体素层索引 + 材质 albedo 数组；0/黑 = 单色回退）
layout(set = 22, binding = 0) uniform sampler3D sdf_layer_texture;
layout(set = 23, binding = 0) uniform sampler2DArray sdf_albedo_array;
layout(set = 24, binding = 0) uniform sampler2DArray sdf_normal_array;
// set20：光追太阳阴影遮罩（R=可见度，默认白纹理 = 无阴影）
layout(set = 20, binding = 0) uniform sampler2D shadow_mask_texture;
// set8/9/10：地形 splat 三层（与 object.frag 的槽位一致；非地形材质绑白纹理）
layout(set = 8, binding = 0) uniform sampler2D layer1_texture;
layout(set = 9, binding = 0) uniform sampler2D layer2_texture;
layout(set = 10, binding = 0) uniform sampler2D splat_texture;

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

// SDF 命中点法线：中心差分梯度。粗 SDF 平台区梯度可能退化，回退为 -入射方向。
vec3 sdfHitNormal(vec3 world_position, vec3 incoming) {
    const vec3 extent = frame.sdf_bounds_size.xyz;
    const ivec3 resolution = textureSize(sdf_texture, 0);
    const vec3 step_size = extent / vec3(max(resolution, ivec3(1)));
    const float dx = sampleSceneSdf(world_position + vec3(step_size.x, 0.0, 0.0)) -
                     sampleSceneSdf(world_position - vec3(step_size.x, 0.0, 0.0));
    const float dy = sampleSceneSdf(world_position + vec3(0.0, step_size.y, 0.0)) -
                     sampleSceneSdf(world_position - vec3(0.0, step_size.y, 0.0));
    const float dz = sampleSceneSdf(world_position + vec3(0.0, 0.0, step_size.z)) -
                     sampleSceneSdf(world_position - vec3(0.0, 0.0, step_size.z));
    const vec3 gradient = vec3(dx, dy, dz);
    const float magnitude = length(gradient);
    return magnitude > 1e-6 ? gradient / magnitude : -incoming;
}

// SDF 镜面反射：沿反射方向短步进，命中后取表面 albedo，用梯度法线做定向光照。
// 屏幕外物体也能反射；只在真实场景 SDF 下调用（gi_params.y），
// 1x1 回退纹理不会进入这里。SDF 只有每实例单色 albedo，没有 UV/纹理细节。
// 八面体解码：e ∈ [-1,1]² 还原单位方向（与 sdf.cpp 的 encodeTangentOct 对应）
vec3 sdfOctDecode(vec2 e) {
    vec3 n = vec3(e.x, e.y, 1.0 - abs(e.x) - abs(e.y));
    if (n.z < 0.0) {
        n.xy = (1.0 - abs(n.yx)) * sign(n.xy);
    }
    return normalize(n);
}

bool sdfSpecularReflection(vec3 origin, vec3 direction, out vec3 color) {
    const vec3 extent = frame.sdf_bounds_size.xyz;
    const ivec3 resolution = textureSize(sdf_texture, 0);
    const float voxel_size = max(extent.x / float(max(resolution.x, 1)), 1e-3);
    const float hit_threshold = max(0.08, 0.75 * voxel_size);
    const float max_distance = length(extent) * 0.75;
    float t = hit_threshold;
    for (int i = 0; i < 20; ++i) {
        const vec3 sample_position = origin + direction * t;
        const vec3 uv = (sample_position - frame.sdf_bounds_min.xyz) / extent;
        if (any(lessThan(uv, vec3(0.0))) || any(greaterThan(uv, vec3(1.0)))) {
            return false;
        }
        const vec4 sample_value = texture(sdf_texture, uv);
        if (sample_value.r < hit_threshold) {
            // SDF 只存单色 albedo；用命中点梯度法线接收阳光，几何起伏有明暗
            vec3 hit_normal = sdfHitNormal(sample_position, direction);
            // 纹理化反射：体素层索引指向 albedo 数组（0 = 无纹理）；三平面采样
            vec3 hit_albedo = sample_value.gba;
            const vec4 layer_sample = texture(sdf_layer_texture, uv);
            const int layer_index = int(round(layer_sample.r * 255.0)) - 1;
            if (layer_index >= 0 && layer_index < textureSize(sdf_albedo_array, 0).z) {
                const vec3 weights =
                    abs(hit_normal) / max(dot(abs(hit_normal), vec3(1.0)), 1e-4);
                // G 通道 = uv_scale * 100（0 = 未构建，回退 0.25 = 4m 平铺）
                const float uv_scale =
                    layer_sample.g > 0.001 ? layer_sample.g * 2.55 : 0.25;
                const vec3 world_uv = sample_position * uv_scale;
                const float layer_coord = float(layer_index);
                hit_albedo =
                    texture(sdf_albedo_array, vec3(world_uv.zy, layer_coord)).rgb *
                        weights.x +
                    texture(sdf_albedo_array, vec3(world_uv.xz, layer_coord)).rgb *
                        weights.y +
                    texture(sdf_albedo_array, vec3(world_uv.xy, layer_coord)).rgb *
                        weights.z;
                // 法线贴图（与 albedo 同层索引）：三平面切线空间斜率扰动命中法线
                if (layer_index < textureSize(sdf_normal_array, 0).z) {
                    const vec3 nx =
                        texture(sdf_normal_array, vec3(world_uv.zy, layer_coord)).rgb *
                            2.0 - 1.0;
                    const vec3 ny =
                        texture(sdf_normal_array, vec3(world_uv.xz, layer_coord)).rgb *
                            2.0 - 1.0;
                    const vec3 nz =
                        texture(sdf_normal_array, vec3(world_uv.xy, layer_coord)).rgb *
                            2.0 - 1.0;
                    const vec2 slope =
                        vec2(nx.x * weights.x + ny.x * weights.y + nz.x * weights.z,
                             nx.y * weights.x + ny.y * weights.y + nz.y * weights.z);
                    // 参考切线来自层纹理 B/A 的八面体编码（B = 0 表示旧体积，
                    // 回退任意基）；投影到命中法线平面得到与材质 UV 对齐的切线基
                    vec3 base_tangent =
                        normalize(abs(hit_normal.y) < 0.99
                                      ? cross(hit_normal, vec3(0.0, 1.0, 0.0))
                                      : cross(hit_normal, vec3(1.0, 0.0, 0.0)));
                    if (layer_sample.b > 0.0) {
                        const vec2 oct =
                            layer_sample.ba * (255.0 / 127.0) - (128.0 / 127.0);
                        const vec3 reference = sdfOctDecode(oct);
                        const vec3 projected =
                            reference - hit_normal * dot(reference, hit_normal);
                        if (dot(projected, projected) > 1e-4) {
                            base_tangent = normalize(projected);
                        }
                    }
                    const vec3 tangent = base_tangent;
                    const vec3 bitangent = cross(hit_normal, tangent);
                    hit_normal = normalize(hit_normal + tangent * slope.x * 0.8 +
                                           bitangent * slope.y * 0.8);
                }
            }
            const float ndotl =
                max(dot(hit_normal, normalize(frame.sun_direction.xyz)), 0.0);
            const vec3 approximate_light =
                frame.ambient_color.rgb +
                frame.sun_color.rgb * frame.sun_direction.w * (0.2 + 0.8 * ndotl);
            color = hit_albedo * approximate_light * 0.7;
            return true;
        }
        t += clamp(sample_value.r, 0.1, 0.8);
        if (t > max_distance) {
            break;
        }
    }
    return false;
}

layout(set = 7, binding = 0) uniform samplerCube probe_radiance;

layout(push_constant) uniform PushConstants {
    mat4 model;
    vec4 base_color;
    vec4 params0;  // zw = 贴图平铺倍数
    vec4 params1;  // x = metallic, y = roughness, z = ao
    vec4 params2;  // x = alpha cutoff
} pc;

layout(location = 0) out vec4 out_color;

float distributionGGX(float ndoth, float roughness) {
    float a = roughness * roughness;
    float a2 = a * a;
    float denominator = ndoth * ndoth * (a2 - 1.0) + 1.0;
    return a2 / max(PI * denominator * denominator, 1e-5);
}

float geometrySchlickGGX(float ndotv, float roughness) {
    float r = roughness + 1.0;
    float k = (r * r) / 8.0;
    return ndotv / max(ndotv * (1.0 - k) + k, 1e-4);
}

// Karis 的解析环境 BRDF 近似（无需 BRDF LUT）
vec3 environmentBRDF(vec3 f0, float roughness, float ndotv) {
    const vec4 c0 = vec4(-1.0, -0.0275, -0.572, 0.022);
    const vec4 c1 = vec4(1.0, 0.0425, 1.04, -0.04);
    vec4 r = roughness * c0 + c1;
    float a004 = min(r.x * r.x, exp2(-9.28 * ndotv)) * r.x + r.y;
    vec2 ab = vec2(-1.04, 1.04) * a004 + r.zw;
    return f0 * ab.x + ab.y;
}

// 等距柱状投影 UV：v=0 顶部（与 HDR 图像行顺序一致）
vec2 directionToEquirectUV(vec3 direction) {
    return vec2(atan(direction.z, direction.x) * 0.15915494309 + 0.5,
                acos(clamp(direction.y, -1.0, 1.0)) * 0.31830988618);
}

// GGX 预过滤环境：图集竖向 6 级，每级 256x128；按 roughness 选相邻两级混合。
vec3 samplePrefilteredEnvironment(vec3 direction, float roughness) {
    const int levels = 6;
    const vec2 uv = directionToEquirectUV(direction);
    const float level = clamp(roughness, 0.0, 1.0) * float(levels - 1);
    const int level0 = int(floor(level));
    const int level1 = min(level0 + 1, levels - 1);
    const float blend = level - float(level0);
    // 半纹素内缩，避免线性过滤跨到相邻粗糙度级
    const float v = clamp(uv.y, 0.00390625, 0.99609375);
    const vec3 color0 = textureLod(
        prefiltered_environment_texture, vec2(uv.x, (float(level0) + v) / float(levels)),
        0.0).rgb;
    const vec3 color1 = textureLod(
        prefiltered_environment_texture, vec2(uv.x, (float(level1) + v) / float(levels)),
        0.0).rgb;
    return mix(color0, color1, blend);
}

// 屏幕导数 TBN（模型不带切线数据时的通用做法）
mat3 cotangentFrame(vec3 normal, vec3 position, vec2 uv) {
    vec3 dp1 = dFdx(position);
    vec3 dp2 = dFdy(position);
    vec2 duv1 = dFdx(uv);
    vec2 duv2 = dFdy(uv);
    vec3 dp2perp = cross(dp2, normal);
    vec3 dp1perp = cross(normal, dp1);
    vec3 tangent = dp2perp * duv1.x + dp1perp * duv2.x;
    vec3 bitangent = dp2perp * duv1.y + dp1perp * duv2.y;
    float invmax = inversesqrt(max(dot(tangent, tangent), dot(bitangent, bitangent)));
    return mat3(tangent * invmax, bitangent * invmax, normal);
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

// 距离雾：按相机距离与高度衰减做空气透视（密度为 0 时恒等）。
vec3 applyDistanceFog(vec3 color, vec3 world_position) {
    const float height = max(world_position.y - frame.fog_params.y, 0.0);
    const float density = frame.fog_params.x * exp(-height * frame.fog_params.z);
    const float distance =
        max(length(world_position - frame.camera_position.xyz) - frame.fog_params.w, 0.0);
    return mix(color, frame.fog_color.rgb, 1.0 - exp(-distance * density));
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
    vec2 uv = in_uv * pc.params0.zw;
    vec4 texel = texture(albedo_texture, uv);
    if (pc.params2.x > 0.0 && texel.a * pc.base_color.a < pc.params2.x) {
        discard;
    }
    vec3 albedo = texel.rgb * pc.base_color.rgb * in_color;
    // 地形 splat：params1.w > 0.5 时按权重混合岸沙与林下泥土两层扫描贴图
    if (pc.params1.w > 0.5) {
        const vec4 weights = texture(splat_texture, in_uv);
        const vec3 layer1 = texture(layer1_texture, uv * 2.0).rgb;
        const vec3 layer2 = texture(layer2_texture, uv * 3.0).rgb;
        albedo = mix(albedo, layer1, weights.r);
        albedo = mix(albedo, layer2, weights.g);
    }

    vec3 normal = normalize(in_normal);
    vec3 tbn_normal = texture(normal_texture, uv).rgb * 2.0 - 1.0;
    normal = normalize(cotangentFrame(normal, in_world_position, uv) * tbn_normal);

    vec3 orm = texture(metallic_roughness_texture, uv).rgb;
    float metallic = clamp(pc.params1.x * orm.b, 0.0, 1.0);
    float roughness = clamp(pc.params1.y * orm.g, 0.04, 1.0);
    float ambient_occlusion = clamp(pc.params1.z * orm.r, 0.0, 1.0);
    // 单独 AO 贴图（缺省白纹理 = 无影响）
    ambient_occlusion *= texture(occlusion_texture, uv).r;

    vec3 light_dir = normalize(frame.sun_direction.xyz);
    vec3 view_dir = normalize(frame.camera_position.xyz - in_world_position);
    vec3 half_vector = normalize(light_dir + view_dir);

    float ndotl = max(dot(normal, light_dir), 0.0);
    float ndotv = max(dot(normal, view_dir), 1e-4);
    float ndoth = max(dot(normal, half_vector), 0.0);
    float vdoth = max(dot(view_dir, half_vector), 0.0);

    vec3 f0 = mix(vec3(0.04), albedo, metallic);
    float ndf = distributionGGX(ndoth, roughness);
    float geometry = geometrySchlickGGX(ndotv, roughness) * geometrySchlickGGX(ndotl, roughness);
    vec3 fresnel = f0 + (1.0 - f0) * pow(clamp(1.0 - vdoth, 0.0, 1.0), 5.0);

    vec3 specular = (ndf * geometry) * fresnel / max(4.0 * ndotv * ndotl, 1e-4);
    vec3 diffuse_weight = (vec3(1.0) - fresnel) * (1.0 - metallic);
    vec3 sun = frame.sun_color.rgb * frame.sun_direction.w;
    // 光追太阳阴影遮罩（屏幕空间；未启用时为白色）
    sun *= texture(shadow_mask_texture,
                   gl_FragCoord.xy / vec2(textureSize(shadow_mask_texture, 0))).r;
    vec3 direct = (diffuse_weight * albedo / PI + specular) * sun * ndotl;
    direct *= shadowFactor(in_world_position, normal);

    // 点光：与方向光同一套 GGX 项，按到灯距离做平方衰减（无阴影）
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
        const float local_ndotl = max(dot(normal, local_dir), 0.0);
        if (local_ndotl <= 0.0) {
            continue;
        }
        const vec3 local_half = normalize(local_dir + view_dir);
        const float local_ndoth = max(dot(normal, local_half), 0.0);
        const float local_vdoth = max(dot(view_dir, local_half), 0.0);
        const float local_ndf = distributionGGX(local_ndoth, roughness);
        const float local_geometry = geometrySchlickGGX(ndotv, roughness) *
                                     geometrySchlickGGX(local_ndotl, roughness);
        const vec3 local_fresnel =
            f0 + (1.0 - f0) * pow(clamp(1.0 - local_vdoth, 0.0, 1.0), 5.0);
        const vec3 local_specular = (local_ndf * local_geometry) * local_fresnel /
                                    max(4.0 * ndotv * local_ndotl, 1e-4);
        const vec3 local_diffuse_weight = (vec3(1.0) - local_fresnel) * (1.0 - metallic);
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
        direct += (local_diffuse_weight * albedo / PI + local_specular) *
                  color_intensity.rgb * color_intensity.w * attenuation * local_ndotl;
    }

    // IBL：cube 探针（params2.w<0，set7）或全局 equirect 环境。
    // w 的正值留给顶点风摆强度，避免探针标志挤占。
    vec3 reflection = reflect(-view_dir, normal);
    vec3 irradiance;
    vec3 environment;
    if (pc.params2.w < -0.5) {
        irradiance = texture(probe_radiance, normal).rgb;
        float probe_max_lod = max(textureQueryLevels(probe_radiance) - 1.0, 0.0);
        environment = textureLod(probe_radiance, reflection, roughness * probe_max_lod).rgb;
    } else {
        irradiance = texture(irradiance_texture, directionToEquirectUV(normal)).rgb;
        if (frame.environment_params.x > 0.5) {
            environment = samplePrefilteredEnvironment(reflection, roughness);
        } else {
            float max_lod = max(textureQueryLevels(environment_texture) - 1.0, 0.0);
            environment = textureLod(environment_texture,
                                     directionToEquirectUV(reflection),
                                     roughness * max_lod).rgb;
        }
    }
    const vec3 sdf_indirect = sdfIndirectLight(in_world_position, normal);
    // 场景 SDF 镜面反射：没有显式 cube 探针时补上场景物体（含屏幕外），
    // 按粗糙度只在较光滑/金属表面启用，避免每像素 20 步的开销
    if (frame.gi_params.y > 0.5 && pc.params2.w >= -0.5 && pc.params2.y > 0.01) {
        const float sharpness = 1.0 - smoothstep(0.1, 0.45, roughness);
        if (sharpness > 0.01 && (metallic > 0.05 || roughness < 0.3)) {
            vec3 hit_color;
            if (sdfSpecularReflection(in_world_position + normal * 0.05, reflection,
                                      hit_color)) {
                environment = mix(environment, hit_color, sharpness);
            }
        }
    }
    // 屏幕空间反射（上一帧，alpha=命中掩码）：比 SDF 反射更贴近当前画面细节；
    // 显式 cube 探针优先，没有命中时保留 IBL/SDF 结果。
    // 粗糙表面用 IBL 预过滤结果，避免把镜面反射贴到粗糙材质上。
    if (pc.params2.w >= -0.5) {
        const vec2 ssr_uv = gl_FragCoord.xy / vec2(textureSize(ssr_texture, 0));
        const vec4 ssr = texture(ssr_texture, ssr_uv);
        const float ssr_strength = 1.0 - smoothstep(0.08, 0.55, roughness);
        environment = mix(environment, ssr.rgb,
                          clamp(ssr.a, 0.0, 1.0) * ssr_strength);
    }
    // 屏幕空间累积 GI（默认黑纹理 = 0；设置后替代逐像素 SDF 间接光）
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
    vec3 ambient_diffuse = albedo * (irradiance +
                                     sdf_indirect * frame.ambient_color.rgb * 0.6 *
                                         frame.gi_params.x +
                                     cached_gi) *
                           ambient_occlusion * (1.0 - metallic) *
                           sdfAmbientOcclusion(in_world_position, normal);
    vec3 ambient_specular = environment * environmentBRDF(f0, roughness, ndotv) *
                            ambient_occlusion * pc.params2.y;

    vec3 color = ambient_diffuse + ambient_specular + direct;
    // 自发光：直接叠加，不受光照/阴影影响（黑纹理 = 无自发光）
    const vec3 emissive = texture(emissive_texture, in_uv * pc.params0.zw).rgb *
                          texture(emissive_factor_texture, vec2(0.5)).rgb;
    out_color = vec4(applyDistanceFog(color + emissive, in_world_position),
                     texel.a * pc.base_color.a);
}
