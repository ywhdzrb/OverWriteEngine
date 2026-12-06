#version 450

// 远景 impostor：单位 quad 顶点只提供 -0.5..0.5 的 x/y，顶点阶段用相机朝向
// 重建世界坐标。params1.x/y 是 MeshComponent::impostor_size_（本地宽/高），
// 乘实体缩放得到世界尺寸；中心按高度一半上移，适配树根在原点。

layout(location = 0) in vec3 in_position;
layout(location = 2) in vec2 in_uv;
layout(location = 3) in vec3 in_color;

layout(set = 0, binding = 0) uniform FrameUniforms {
    mat4 view_projection;
    vec4 camera_position;
    vec4 sun_direction;
    vec4 sun_color;
    vec4 ambient_color;
} frame;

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
    const float width = pc.params1.x * length(pc.model[0]);
    const float height = pc.params1.y * length(pc.model[1]);
    const vec3 base = pc.model[3].xyz;
    const vec3 center = base + vec3(0.0, height * 0.5, 0.0);

    vec3 to_camera = frame.camera_position.xyz - center;
    to_camera.y = 0.0;
    if (length(to_camera) < 1e-4) {
        to_camera = vec3(0.0, 0.0, 1.0);
    }
    to_camera = normalize(to_camera);
    const vec3 right = normalize(cross(vec3(0.0, 1.0, 0.0), to_camera));
    const vec3 world = center + right * (in_position.x * width) +
                       vec3(0.0, 1.0, 0.0) * (in_position.y * height);

    out_world_position = world;
    out_normal = normalize(frame.camera_position.xyz - world);
    out_uv = in_uv;
    out_color = in_color;
    gl_Position = frame.view_projection * vec4(world, 1.0);
}
