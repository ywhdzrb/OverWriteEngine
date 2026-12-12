#version 450

// Toon 几何描边（inverted hull）：先渲染深色外壳，本体随后绘制覆盖内部，
// 轮廓处保留外壳形成描边。
// 宽度在 push constant params2.z，单位是屏幕高度比例：把法线投影到 NDC
// 的 xy 方向后偏移，描边宽度与相机距离无关（MMD 等卡通渲染的常见做法）。

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_normal;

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
    vec4 params2;  // z = 描边宽度（屏幕高度比例）
} pc;

void main() {
    const vec4 world = pc.model * vec4(in_position, 1.0);
    // 逆转置法线：非均匀缩放下方向正确
    const mat3 normal_matrix = transpose(inverse(mat3(pc.model)));
    const vec3 world_normal = normalize(normal_matrix * in_normal);
    vec4 clip = frame.view_projection * world;
    const vec4 clip_normal = frame.view_projection * vec4(world_normal, 0.0);
    vec2 dir = clip_normal.xy;
    const float len = length(dir);
    // 法线正对相机时屏幕方向退化：改从屏幕中心向外
    dir = len > 1e-5 ? dir / len : normalize(clip.xy + vec2(1e-5));
    clip.xy += dir * pc.params2.z * clip.w;
    gl_Position = clip;
}
