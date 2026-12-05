#version 450

// NPR（Toon）片段着色器：光照色阶量化 + 阈值高光 + 边缘光。
// 输出线性颜色，交换链 sRGB 编码。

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
} frame;

layout(set = 1, binding = 0) uniform sampler2D albedo_texture;
layout(set = 5, binding = 0) uniform sampler2D irradiance_texture;
layout(set = 6, binding = 0) uniform sampler2D shadow_texture;

layout(push_constant) uniform PushConstants {
    mat4 model;
    vec4 base_color;
    vec4 params0;  // x = 高光强度，zw = 贴图平铺倍数
    vec4 params1;  // z = 边缘光强度，w = 色阶数
    vec4 params2;  // x = alpha cutoff（0 = 关闭）
} pc;

layout(location = 0) out vec4 out_color;


vec2 directionToEquirectUV(vec3 direction) {
    return vec2(atan(direction.z, direction.x) * 0.15915494309 + 0.5,
                acos(clamp(direction.y, -1.0, 1.0)) * 0.31830988618);
}

float shadowFactor(vec3 world_position) {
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
    vec4 light = frame.light_view_projection[cascade] * vec4(world_position, 1.0);
    vec3 proj = light.xyz / light.w;
    // xy 是 NDC -1..1（图集空间），z 是 Vulkan 深度 0..1（不能再缩放）
    proj.xy = proj.xy * 0.5 + 0.5;
    if (proj.x < 0.0 || proj.x > 1.0 || proj.y < 0.0 || proj.y > 1.0 ||
        proj.z < 0.0 || proj.z > 1.0) {
        return 1.0;
    }
    float bias = frame.shadow_params.y;
    float texel = frame.shadow_params.z;
    float sum = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            float depth = texture(shadow_texture, proj.xy + vec2(x, y) * texel).r;
            sum += (proj.z - bias <= depth) ? 1.0 : 0.0;
        }
    }
    return sum / 9.0;
}

void main() {
    vec4 texel = texture(albedo_texture, in_uv * pc.params0.zw);
    if (pc.params2.x > 0.0 && texel.a * pc.base_color.a < pc.params2.x) {
        discard;
    }
    vec3 albedo = texel.rgb * pc.base_color.rgb * in_color;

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

    float shadow = shadowFactor(in_world_position);
    vec3 color = ambient + (diffuse + sun * specular) * shadow +
                 mix(albedo, vec3(1.0), 0.5) * rim;
    out_color = vec4(color, texel.a * pc.base_color.a);
}
