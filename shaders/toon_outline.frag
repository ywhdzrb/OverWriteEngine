#version 450

// Toon 描边片元：深色外壳（本体覆盖内部，只留轮廓线）。
layout(location = 0) out vec4 out_color;

void main() {
    out_color = vec4(0.02, 0.02, 0.02, 1.0);
}
