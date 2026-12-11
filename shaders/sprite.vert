#version 450
// 2D 精灵顶点：共享 quad（corner 0..1），实例属性携带位置/尺寸/锚点/旋转/颜色/UV。
layout(location = 0) in vec2 in_corner;
layout(location = 1) in vec2 in_position;
layout(location = 2) in vec2 in_size;
layout(location = 3) in vec2 in_anchor;
layout(location = 4) in float in_rotation;
layout(location = 5) in vec4 in_color;
layout(location = 6) in vec4 in_uv;

layout(push_constant) uniform Push {
    mat4 projection;
    vec4 clip_rect;  // x/y 左下角，z/w 宽高；宽或高 <= 0 关闭裁剪
} push;

layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec4 v_color;
layout(location = 2) out vec2 v_world;

void main() {
    // 锚点相对偏移，再按旋转矩阵变换
    vec2 local = (in_corner - in_anchor) * in_size;
    float c = cos(in_rotation);
    float s = sin(in_rotation);
    vec2 rotated = vec2(local.x * c - local.y * s, local.x * s + local.y * c);
    v_world = in_position + rotated;
    gl_Position = push.projection * vec4(v_world, 0.0, 1.0);
    v_uv = mix(in_uv.xy, in_uv.zw, in_corner);
    v_color = in_color;
}
