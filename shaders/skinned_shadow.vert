#version 450

// 蒙皮阴影顶点着色器：与 shadow.vert 相同的深度变换，额外乘骨骼蒙皮矩阵。
// 关节矩阵来自 set0 binding1 的动态 uniform（同一帧的 GPU 蒙皮槽位）。

layout(location = 0) in vec3 in_position;
layout(location = 2) in vec2 in_uv;
layout(location = 4) in uvec4 in_joints;
layout(location = 5) in vec4 in_weights;

layout(set = 0, binding = 1) uniform JointUniforms {
    mat4 joints[256];
} joint_uniforms;

layout(push_constant) uniform PushConstants {
    mat4 light_view_projection;
    mat4 model;
} pc;

layout(location = 0) out vec2 out_uv;

void main() {
    mat4 skin = in_weights.x * joint_uniforms.joints[in_joints.x]
              + in_weights.y * joint_uniforms.joints[in_joints.y]
              + in_weights.z * joint_uniforms.joints[in_joints.z]
              + in_weights.w * joint_uniforms.joints[in_joints.w];
    gl_Position = pc.light_view_projection * pc.model * skin * vec4(in_position, 1.0);
    out_uv = in_uv;
}
