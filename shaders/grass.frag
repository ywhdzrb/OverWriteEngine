#version 450
// GPU 草片段：草叶贴图（alpha cutout）× 顶点色（含高度渐变与光照）。
layout(set = 1, binding = 0) uniform sampler2D grass_texture;
layout(location = 0) in vec3 in_color;
layout(location = 1) in vec2 in_uv;
layout(location = 0) out vec4 out_color;

void main() {
    const vec4 texel = texture(grass_texture, in_uv);
    if (texel.a < 0.2) {
        discard;
    }
    out_color = vec4(texel.rgb * in_color, 1.0);
}
