#version 450

// 阴影诊断片元：输出（阴影贴图采样深度, 片元的光源深度, uv 有效标志）
// 用于定位阴影采样与深度图行号方向的错位问题。

layout(location = 0) in vec3 in_world_position;

layout(set = 0, binding = 0) uniform FrameUniforms {
    mat4 view_projection;
    vec4 camera_position;
    vec4 sun_direction;
    vec4 sun_color;
    vec4 ambient_color;
    mat4 light_view_projections[4];
    vec4 shadow_params;
    vec4 cascade_splits;
} frame;

layout(set = 6, binding = 0) uniform sampler2D shadow_texture;

layout(push_constant) uniform PushConstants {
    mat4 model;
    vec4 base_color;
    vec4 params0;
    vec4 params1;
    vec4 params2;
} pc;

layout(location = 0) out vec4 out_color;

void main() {
    vec4 light = frame.light_view_projections[0] * vec4(in_world_position, 1.0);
    vec3 proj = light.xyz / light.w;
    proj.xy = proj.xy * 0.5 + 0.5;
    float sampled = texture(shadow_texture, proj.xy).r;
    float valid = (proj.x >= 0.0 && proj.x <= 1.0 && proj.y >= 0.0 && proj.y <= 1.0) ? 1.0 : 0.0;
    out_color = vec4(sampled, proj.z, valid, 1.0);
}
