#version 450
// visibility buffer 解析：按三角形 id 着色（原型）
layout(location = 0) out vec4 out_color;
layout(set = 1, binding = 0) uniform usampler2D visibility;

void main() {
    const uvec2 value = texelFetch(visibility, ivec2(gl_FragCoord.xy), 0).rg;
    if (value.g == 0xFFFFFFFFu) {
        out_color = vec4(0.0, 0.0, 0.0, 1.0);
    } else if (value.g == 0u) {
        out_color = vec4(1.0, 0.0, 0.0, 1.0);
    } else {
        out_color = vec4(0.0, 1.0, 0.0, 1.0);
    }
}
