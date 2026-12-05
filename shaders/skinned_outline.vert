#version 450

// 蒙皮 Toon 描边：复用 skinned.vert 的 4 骨骼加权蒙皮，沿蒙皮后法线
// （模型矩阵逆转置 × 蒙皮矩阵线性部分）挤出深色外壳。
// 挤出宽度在 push constant params2.z（世界单位）。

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

layout(set = 0, binding = 1) uniform JointUniforms {
    mat4 joints[256];
} joint_uniforms;

layout(push_constant) uniform PushConstants {
    mat4 model;
    vec4 base_color;
    vec4 params0;
    vec4 params1;
    vec4 params2;  // z = 描边宽度（世界单位）
} pc;

void main() {
    const mat4 skin = in_weights.x * joint_uniforms.joints[in_joints.x]
                    + in_weights.y * joint_uniforms.joints[in_joints.y]
                    + in_weights.z * joint_uniforms.joints[in_joints.z]
                    + in_weights.w * joint_uniforms.joints[in_joints.w];

    vec4 world = pc.model * skin * vec4(in_position, 1.0);
    const mat3 normal_matrix = transpose(inverse(mat3(pc.model))) * mat3(skin);
    world.xyz += normalize(normal_matrix * in_normal) * pc.params2.z;
    gl_Position = frame.view_projection * world;
}
