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
    vec4 sun_direction;
    vec4 sun_color;
    vec4 ambient_color;
} frame;

layout(set = 1, binding = 0) uniform sampler2D albedo_texture;

layout(push_constant) uniform PushConstants {
    mat4 model;
    vec4 base_color;
    vec4 params0;  // x = 高光强度，y = 高光指数，zw = 贴图平铺倍数
    vec4 params1;  // PBR/Toon 参数（本模型忽略）
} pc;

layout(location = 0) out vec4 out_color;

void main() {
    vec3 texel = texture(albedo_texture, in_uv * pc.params0.zw).rgb;
    vec3 albedo = texel * pc.base_color.rgb * in_color;

    vec3 normal = normalize(in_normal);
    vec3 light_dir = normalize(frame.sun_direction.xyz);
    vec3 view_dir = normalize(frame.camera_position.xyz - in_world_position);

    float ndotl = max(dot(normal, light_dir), 0.0);
    vec3 diffuse = albedo * frame.sun_color.rgb * frame.sun_direction.w * ndotl;
    vec3 ambient = albedo * frame.ambient_color.rgb;

    vec3 half_vector = normalize(light_dir + view_dir);
    float specular = pow(max(dot(normal, half_vector), 0.0), max(pc.params0.y, 1.0)) *
                     pc.params0.x * ndotl;

    vec3 color = ambient + diffuse + frame.sun_color.rgb * specular;
    out_color = vec4(color, pc.base_color.a);
}
