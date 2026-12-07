#version 450
// 速度缓冲片元：RG = 当前 UV - 上一帧 UV，A = 覆盖掩码（1 = 该像素有速度）。
layout(location = 0) in vec2 in_velocity;
layout(location = 0) out vec4 out_velocity;

void main() {
    out_velocity = vec4(in_velocity, 0.0, 1.0);
}
