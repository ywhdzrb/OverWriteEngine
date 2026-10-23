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
    vec4 sun_direction;
    vec4 sun_color;
    vec4 ambient_color;
} frame;

layout(set = 1, binding = 0) uniform sampler2D albedo_texture;

layout(push_constant) uniform PushConstants {
    mat4 model;
    vec4 base_color;
    vec4 params0;  // x = 高光强度，zw = 贴图平铺倍数
    vec4 params1;  // z = 边缘光强度，w = 色阶数
} pc;

layout(location = 0) out vec4 out_color;

void main() {
    vec3 texel = texture(albedo_texture, in_uv * pc.params0.zw).rgb;
    vec3 albedo = texel * pc.base_color.rgb * in_color;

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
    vec3 ambient = albedo * frame.ambient_color.rgb;

    // 阈值高光：只有高光峰值附近保留，形成卡通高光块
    float specular_raw = pow(max(dot(normal, half_vector), 0.0), 64.0);
    float specular = smoothstep(0.45, 0.55, specular_raw) * pc.params0.x * band;

    // 边缘光：视角越掠射越亮（替代几何描边的轻量方案）
    float rim = pow(1.0 - max(dot(normal, view_dir), 0.0), 2.5) * pc.params1.z;

    vec3 color = ambient + diffuse + sun * specular + mix(albedo, vec3(1.0), 0.5) * rim;
    out_color = vec4(color, pc.base_color.a);
}
