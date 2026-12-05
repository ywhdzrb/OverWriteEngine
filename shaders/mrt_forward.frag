#version 450
// 前向管线 MRT 回归：attachment 0 = 直出颜色，attachment 1 = 间接光占位。
// 验证 object.vert 路径下多颜色附件可写（GI 前向集成的必要能力）。
layout(location = 0) out vec4 color0;
layout(location = 1) out vec4 color1;

void main() {
    color0 = vec4(1.0, 0.0, 0.0, 1.0);
    color1 = vec4(0.0, 1.0, 0.0, 1.0);
}
