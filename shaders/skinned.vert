#version 450

// 蒙皮顶点着色器：位置/法线经 4 骨骼加权矩阵变换，其余与 object.vert 一致。
// 关节矩阵来自 set0 binding1 的动态 uniform（每角色槽位由 vkCmdBindDescriptorSets 偏移选择）。

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec2 in_uv;
layout(location = 3) in vec3 in_color;
layout(location = 4) in uvec4 in_joints;
layout(location = 5) in vec4 in_weights;

layout(set = 0, binding = 0) uniform FrameUniforms {
    mat4 view_projection;
    vec4 camera_position;
    vec4 sun_direction;
    vec4 sun_color;
    vec4 ambient_color;
} frame;

// 容量与 C++ 侧 kJointSlotBytes 一致（1360 骨骼 × 48 字节）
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
    mat4 model;
    vec4 base_color;
    vec4 params0;
    vec4 params1;
    vec4 params2;
} pc;

layout(location = 0) out vec3 out_world_position;
layout(location = 1) out vec3 out_normal;
layout(location = 2) out vec2 out_uv;
layout(location = 3) out vec3 out_color;

void main() {
    mat4 skin = in_weights.x * jointMatrix(int(in_joints.x))
              + in_weights.y * jointMatrix(int(in_joints.y))
              + in_weights.z * jointMatrix(int(in_joints.z))
              + in_weights.w * jointMatrix(int(in_joints.w));

    vec4 world_position = pc.model * skin * vec4(in_position, 1.0);
    out_world_position = world_position.xyz;
    // 蒙皮后的法线：模型矩阵逆转置 × 蒙皮矩阵线性部分（归一化在片段端做）
    out_normal = mat3(transpose(inverse(pc.model))) * mat3(skin) * in_normal;
    out_uv = in_uv;
    out_color = in_color;
    gl_Position = frame.view_projection * world_position;
}
