#version 450

// 实例化蒙皮顶点着色器：骨骼矩阵来自共享动画状态的关节 UBO，
// 每个实例的模型矩阵来自实例属性（binding 1，locations 6-9）。

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec2 in_uv;
layout(location = 3) in vec3 in_color;
layout(location = 4) in uvec4 in_joints;
layout(location = 5) in vec4 in_weights;
layout(location = 6) in vec4 in_model_0;
layout(location = 7) in vec4 in_model_1;
layout(location = 8) in vec4 in_model_2;
layout(location = 9) in vec4 in_model_3;

layout(set = 0, binding = 0) uniform FrameUniforms {
    mat4 view_projection;
    vec4 camera_position;
    vec4 sun_direction;
    vec4 sun_color;
    vec4 ambient_color;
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
    mat4 model;  // 实例化路径忽略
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
    mat4 model = mat4(in_model_0, in_model_1, in_model_2, in_model_3);
    vec4 world_position = model * skin * vec4(in_position, 1.0);
    out_world_position = world_position.xyz;
    out_normal = mat3(transpose(inverse(model))) * mat3(skin) * in_normal;
    out_uv = in_uv;
    out_color = in_color;
    gl_Position = frame.view_projection * world_position;
}
