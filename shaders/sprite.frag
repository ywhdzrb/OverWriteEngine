#version 450
// 2D 精灵片元：图集采样乘顶点色（颜色图集按 sRGB 解码）。
layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 2) in vec2 v_world;

layout(push_constant) uniform Push {
    mat4 projection;
    vec4 clip_rect;
} push;

layout(set = 1, binding = 0) uniform sampler2D atlas_texture;

layout(location = 0) out vec4 out_color;

void main() {
    if (push.clip_rect.z > 0.0 && push.clip_rect.w > 0.0) {
        vec2 minimum = push.clip_rect.xy;
        vec2 maximum = minimum + push.clip_rect.zw;
        if (any(lessThan(v_world, minimum)) || any(greaterThan(v_world, maximum))) {
            discard;
        }
    }
    vec4 texel = texture(atlas_texture, v_uv);
    out_color = texel * v_color;
}
