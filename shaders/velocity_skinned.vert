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

// 3x4 压缩关节：每骨骼 3 个 vec4 行（48 字节），64KB 槽容纳 1360 骨骼；
// 容量与 C++ 侧 kJointSlotBytes 一致。
layout(set = 0, binding = 1) uniform JointUniforms {
    vec4 joints[4080];
} joint_uniforms;

// 由三个行向量重组骨骼矩阵（最后一行恒为 0,0,0,1）
mat4 jointMatrix(int index) {
    const int base = index * 3;
    const vec4 row0 = joint_uniforms.joints[base];
    const vec4 row1 = joint_uniforms.joints[base + 1];
    const vec4 row2 = joint_uniforms.joints[base + 2];
    return mat4(vec4(row0.x, row1.x, row2.x, 0.0),
                vec4(row0.y, row1.y, row2.y, 0.0),
                vec4(row0.z, row1.z, row2.z, 0.0),
                vec4(row0.w, row1.w, row2.w, 1.0));
}

layout(push_constant) uniform PushConstants {
    mat4 current_model;
    mat4 previous_model;
} pc;

layout(location = 0) out vec2 out_velocity;

void main() {
    const mat4 skin = in_weights.x * jointMatrix(int(in_joints.x)) +
                      in_weights.y * jointMatrix(int(in_joints.y)) +
                      in_weights.z * jointMatrix(int(in_joints.z)) +
                      in_weights.w * jointMatrix(int(in_joints.w));
    const vec4 local = skin * vec4(in_position, 1.0);
    const vec4 current_clip = frame.view_projection * pc.current_model * local;
    const vec4 previous_clip = frame.previous_view_projection * pc.previous_model * local;
    gl_Position = current_clip;
    const bool valid = current_clip.w > 1e-5 && previous_clip.w > 1e-5;
    const vec2 current_ndc = current_clip.xy / max(current_clip.w, 1e-5);
    const vec2 previous_ndc = previous_clip.xy / max(previous_clip.w, 1e-5);
    out_velocity = valid ? (current_ndc - previous_ndc) * 0.5 : vec2(0.0);
}
