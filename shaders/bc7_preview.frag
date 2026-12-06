#version 450

// BC7 纹理预览/验证：采样指定 mip，输出到 RGBA8 目标供测试回读。
layout(location = 0) in vec2 in_uv;

layout(set = 1, binding = 0) uniform sampler2D preview_texture;

layout(push_constant) uniform PreviewPush {
    float lod;
} pc;

layout(location = 0) out vec4 out_color;

void main() {
    out_color = textureLod(preview_texture, in_uv, pc.lod);
}
