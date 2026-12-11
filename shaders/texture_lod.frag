#version 450
// 测试用：固定采样 mip 1，验证 KTX2 的 mip 链数据被原样上传。
layout(location = 0) in vec2 out_uv;

layout(set = 1, binding = 0) uniform sampler2D test_texture;

layout(location = 0) out vec4 out_color;

void main() {
    out_color = textureLod(test_texture, out_uv, 1.0);
}
