#version 450
// 读回 storage image（visibility buffer）并编码为颜色：R/G 来自 RG32UI
layout(location = 0) out vec4 out_color;
layout(set = 1, binding = 0) uniform usampler2D visibility;

void main() {
    const uvec2 value = texelFetch(visibility, ivec2(gl_FragCoord.xy), 0).rg;
    out_color = vec4(float(value.r) / 255.0, float(value.g) / 255.0, 128.0 / 255.0, 1.0);
}
