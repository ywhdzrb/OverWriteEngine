#version 450
// 蒙皮速度缓冲：用当前骨架矩阵变换顶点，当前/上一帧模型矩阵求 UV 空间位移。
// 没有骨骼历史，骨骼动画形变的速度用当前姿态近似（模型/相机运动精确）。
layout(location = 0) in vec3 in_position;
layout(location = 4) in uvec4 in_joints;
layout(location = 5) in vec4 in_weights;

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
    vec4 point_lights[64];
    vec4 environment_params;
    vec4 fog_color;
    vec4 fog_params;
    mat4 previous_view_projection;
} frame;

layout(set = 0, binding = 1) uniform JointUniforms {
    mat4 joints[256];
} joint_uniforms;

layout(push_constant) uniform PushConstants {
    mat4 current_model;
    mat4 previous_model;
} pc;

layout(location = 0) out vec2 out_velocity;

void main() {
    const mat4 skin = in_weights.x * joint_uniforms.joints[in_joints.x] +
                      in_weights.y * joint_uniforms.joints[in_joints.y] +
                      in_weights.z * joint_uniforms.joints[in_joints.z] +
                      in_weights.w * joint_uniforms.joints[in_joints.w];
    const vec4 local = skin * vec4(in_position, 1.0);
    const vec4 current_clip = frame.view_projection * pc.current_model * local;
    const vec4 previous_clip = frame.previous_view_projection * pc.previous_model * local;
    gl_Position = current_clip;
    const bool valid = current_clip.w > 1e-5 && previous_clip.w > 1e-5;
    const vec2 current_ndc = current_clip.xy / max(current_clip.w, 1e-5);
    const vec2 previous_ndc = previous_clip.xy / max(previous_clip.w, 1e-5);
    out_velocity = valid ? (current_ndc - previous_ndc) * 0.5 : vec2(0.0);
}
