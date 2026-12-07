#version 450
// 速度缓冲：当前帧与上一帧的 UV 空间位移，供 TAA 运动矢量。
// 帧 UBO 末尾的 previous_view_projection 由 Renderer 每帧更新；
// push constant 传当前与上一帧模型矩阵（各 64B）。
layout(location = 0) in vec3 in_position;

layout(set = 0, binding = 0) uniform FrameUniforms {
    mat4 view_projection;
    vec4 camera_position;
    vec4 sun_direction;
    vec4 sun_color;
    vec4 ambient_color;
    mat4 light_view_projections[4];
    vec4 shadow_params;
    vec4 cascade_splits;
    vec4 sdf_bounds_min;
    vec4 sdf_bounds_size;
    vec4 gi_params;
    vec4 world_gi_bounds_min;
    vec4 world_gi_bounds_size;
    vec4 point_light_count;
    vec4 point_lights[32];
    vec4 environment_params;
    vec4 fog_color;
    vec4 fog_params;
    mat4 previous_view_projection;
} frame;

layout(push_constant) uniform PushConstants {
    mat4 current_model;
    mat4 previous_model;
} pc;

layout(location = 0) out vec2 out_velocity;

void main() {
    const vec4 current_clip = frame.view_projection * pc.current_model * vec4(in_position, 1.0);
    const vec4 previous_clip =
        frame.previous_view_projection * pc.previous_model * vec4(in_position, 1.0);
    gl_Position = current_clip;
    const bool valid = current_clip.w > 1e-5 && previous_clip.w > 1e-5;
    const vec2 current_ndc = current_clip.xy / max(current_clip.w, 1e-5);
    const vec2 previous_ndc = previous_clip.xy / max(previous_clip.w, 1e-5);
    // NDC 差转 UV 差：UV = NDC * 0.5 + 0.5；相机后方的顶点不给运动矢量
    out_velocity = valid ? (current_ndc - previous_ndc) * 0.5 : vec2(0.0);
}
