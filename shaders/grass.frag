#version 450
// GPU 草片段：顶点色（含高度渐变与光照）。
layout(location = 0) in vec3 in_color;
layout(location = 0) out vec4 out_color;

void main() {
    out_color = vec4(in_color, 1.0);
}
