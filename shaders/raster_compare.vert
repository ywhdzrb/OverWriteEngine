#version 450
// 硬件光栅对比路径：顶点直接输出 NDC（xy 位置，z = 0..1 深度）+ 顶点色
layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_color;

layout(location = 0) out vec3 v_color;

void main() {
    v_color = in_color;
    gl_Position = vec4(in_position, 1.0);
}
