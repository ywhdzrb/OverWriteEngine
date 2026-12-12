#version 450

// 蒙皮阴影顶点着色器：与 shadow.vert 相同的深度变换，额外乘骨骼蒙皮矩阵。
// 关节矩阵来自 set0 binding1 的动态 uniform（同一帧的 GPU 蒙皮槽位）。

layout(location = 0) in vec3 in_position;
layout(location = 2) in vec2 in_uv;
layout(location = 4) in uvec4 in_joints;
layout(location = 5) in vec4 in_weights;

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
    mat4 light_view_projection;
    mat4 model;
} pc;

layout(location = 0) out vec2 out_uv;

void main() {
    mat4 skin = in_weights.x * jointMatrix(int(in_joints.x))
              + in_weights.y * jointMatrix(int(in_joints.y))
              + in_weights.z * jointMatrix(int(in_joints.z))
              + in_weights.w * jointMatrix(int(in_joints.w));
    gl_Position = pc.light_view_projection * pc.model * skin * vec4(in_position, 1.0);
    out_uv = in_uv;
}
