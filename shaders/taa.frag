#version 450
// TAA：当前帧颜色 + 上一帧历史颜色；有速度缓冲时按运动矢量重投影，
// 否则按当前/上一帧 VP 重投影；深度拒绝 + 4 邻域钳制，抑制拖影。
layout(location = 0) in vec2 in_uv;
layout(location = 0) out vec4 out_color;

layout(set = 14, binding = 0) uniform TaaUniforms {
    mat4 inv_view_projection;
    mat4 prev_view_projection;
    vec4 params;   // x = 历史有效，y = 当前帧权重，zw = 1/分辨率
    vec4 params2;  // x = 使用速度缓冲
} taa;

layout(set = 1, binding = 0) uniform sampler2D current_color;
layout(set = 2, binding = 0) uniform sampler2D history_color;
layout(set = 3, binding = 0) uniform sampler2D depth_texture;
layout(set = 4, binding = 0) uniform sampler2D velocity_texture;

void main() {
    const vec3 current = texture(current_color, in_uv).rgb;
    const float depth = texture(depth_texture, in_uv).r;
    // 天空/远平面不参与历史累积，避免云和天空被拖出残影
    if (depth >= 0.99999 || taa.params.x < 0.5) {
        out_color = vec4(current, 1.0);
        return;
    }

    vec2 prev_uv = in_uv;
    bool valid = false;
    const vec4 velocity_sample = texture(velocity_texture, in_uv);
    if (taa.params2.x > 0.5 && velocity_sample.a > 0.5) {
        // 运动矢量：xy = 当前 UV - 上一帧 UV（A 标记该像素被速度缓冲覆盖）
        prev_uv = in_uv - velocity_sample.rg;
        valid = all(greaterThanEqual(prev_uv, vec2(0.0))) &&
                all(lessThanEqual(prev_uv, vec2(1.0)));
    } else {
        const vec4 world_h = taa.inv_view_projection * vec4(in_uv * 2.0 - 1.0, depth, 1.0);
        const vec3 world_position = world_h.xyz / world_h.w;
        const vec4 prev_clip = taa.prev_view_projection * vec4(world_position, 1.0);
        if (prev_clip.w > 1e-5) {
            prev_uv = prev_clip.xy / prev_clip.w * 0.5 + 0.5;
            valid = all(greaterThanEqual(prev_uv, vec2(0.0))) &&
                    all(lessThanEqual(prev_uv, vec2(1.0)));
        }
    }
    if (valid) {
        // 当前深度图在重投影 UV 处与当前像素差异过大 → 历史来自另一表面
        const float prev_depth = texture(depth_texture, prev_uv).r;
        valid = abs(prev_depth - depth) <= 0.02 * depth + 0.0015;
    }

    vec3 history = valid ? texture(history_color, prev_uv).rgb : current;

    // 邻域钳制：4 个斜向 + 当前颜色，限制历史偏差
    const vec2 texel = taa.params.zw;
    const vec3 c0 =
        texture(current_color, clamp(in_uv + vec2(texel.x, texel.y), vec2(0.0), vec2(1.0))).rgb;
    const vec3 c1 =
        texture(current_color, clamp(in_uv + vec2(-texel.x, texel.y), vec2(0.0), vec2(1.0))).rgb;
    const vec3 c2 =
        texture(current_color, clamp(in_uv + vec2(texel.x, -texel.y), vec2(0.0), vec2(1.0))).rgb;
    const vec3 c3 =
        texture(current_color, clamp(in_uv + vec2(-texel.x, -texel.y), vec2(0.0), vec2(1.0))).rgb;
    const vec3 neighborhood_min = min(min(min(c0, c1), min(c2, c3)), current);
    const vec3 neighborhood_max = max(max(max(c0, c1), max(c2, c3)), current);
    history = clamp(history, neighborhood_min, neighborhood_max);

    out_color = vec4(mix(history, current, taa.params.y), 1.0);
}
