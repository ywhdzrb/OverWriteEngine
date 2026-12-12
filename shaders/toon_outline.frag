#version 450

// Toon 描边片元：暗色外壳（本体覆盖内部，只留轮廓线）。
// 颜色刻意偏暖棕而不是纯黑：二次元描边通常在暗部带一点环境色，
// 纯黑描边在明亮场景里会显得脏。
layout(location = 0) out vec4 out_color;

void main() {
    out_color = vec4(0.020, 0.014, 0.012, 1.0);
}
