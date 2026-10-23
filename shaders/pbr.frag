#version 450

// PBR 片段着色器：方向光 Cook-Torrance（GGX + Smith + Schlick）+ 简化环境项。
// metallic 工作流；roughness 由材质参数给出（非贴图）。
// 输出线性颜色，交换链 sRGB 编码。

const float PI = 3.14159265359;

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
    vec4 params0;  // zw = 贴图平铺倍数
    vec4 params1;  // x = metallic, y = roughness, z = ao, w = 保留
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

void main() {
    vec3 texel = texture(albedo_texture, in_uv * pc.params0.zw).rgb;
    vec3 albedo = texel * pc.base_color.rgb * in_color;

    float metallic = clamp(pc.params1.x, 0.0, 1.0);
    float roughness = clamp(pc.params1.y, 0.04, 1.0);
    float ambient_occlusion = clamp(pc.params1.z, 0.0, 1.0);

    vec3 normal = normalize(in_normal);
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
    vec3 direct = (diffuse_weight * albedo / PI + specular) * sun * ndotl;

    // 简化环境光：程序化天空/地面反射（金属也能看到环境色），非金属走漫反射
    vec3 sky_color = vec3(0.36f, 0.46f, 0.64f);
    vec3 ground_color = vec3(0.09f, 0.10f, 0.12f);
    vec3 reflection_dir = reflect(-view_dir, normal);
    float sky_weight = clamp(reflection_dir.y * 0.5 + 0.5, 0.0, 1.0);
    vec3 environment = mix(ground_color, sky_color, sky_weight) *
                       (frame.ambient_color.rgb * 4.0);
    vec3 ambient_diffuse =
        albedo * environment * ambient_occlusion * (1.0 - metallic) * 0.7;
    vec3 ambient_specular =
        f0 * environment * ambient_occlusion * (1.0 - roughness * 0.8);

    vec3 color = ambient_diffuse + ambient_specular + direct;
    out_color = vec4(color, pc.base_color.a);
}
