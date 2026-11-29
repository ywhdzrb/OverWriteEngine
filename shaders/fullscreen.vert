#version 450

// 全屏三角形：无顶点缓冲，靠 gl_VertexID 生成覆盖屏幕的三角形。
// uv 与 NDC 对应：pos(0,0) → 屏幕左上，uv(0,0) → 纹理顶部左（引擎纹理约定）。

layout(location = 0) out vec2 out_uv;

void main() {
    vec2 position = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    out_uv = position;
    gl_Position = vec4(position * 2.0 - 1.0, 0.0, 1.0);
}
