#version 450

// GI 时间累积：按上一帧视图投影重投影历史，邻域钳制后与当前帧混合。
// 重投影把"历史帧该像素看到的表面"映射回当前屏幕位置，相机移动时
// 历史仍然对齐；钳制限制历史偏差，抑制遮挡变化导致的拖影。
// 依赖：set14 = GiUniforms，set1 = 深度，set2 = 当前帧 GI，
//       set3 = 历史累积结果。

layout(location = 0) in vec2 in_uv;
layout(location = 0) out vec4 out_color;

layout(set = 14, binding = 0) uniform GiUniforms {
    mat4 inv_view_projection;
    mat4 prev_view_projection;
    vec4 sdf_bounds_min;
    vec4 sdf_bounds_size;
    vec4 camera_position;
    vec4 params;           // x = 帧种子，y = 强度，z = 重投影开关（>0.5 开启），w = 当前帧权重
    vec4 trace_params;     // x = 最大反弹次数（本 pass 未使用，保持布局一致）
    vec4 screen;
} gi;

layout(set = 1, binding = 0) uniform sampler2D depth_texture;
layout(set = 2, binding = 0) uniform sampler2D current_gi;
layout(set = 3, binding = 0) uniform sampler2D history_gi;

void main() {
    const float depth = texture(depth_texture, in_uv).r;
    if (depth >= 1.0) {
        out_color = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }

    const vec3 current = texture(current_gi, in_uv).rgb;

    // 当前像素的世界坐标（与 gi_screen 相同的重建方式）
    const vec4 world_h = gi.inv_view_projection * vec4(in_uv * 2.0 - 1.0, depth, 1.0);
    const vec3 world_position = world_h.xyz / world_h.w;

    // 世界坐标 → 上一帧屏幕 UV
    vec2 prev_uv = in_uv;
    bool valid_history = false;
    if (gi.params.z > 0.5) {
        const vec4 prev_clip = gi.prev_view_projection * vec4(world_position, 1.0);
        if (prev_clip.w > 1e-5) {
            prev_uv = prev_clip.xy / prev_clip.w * 0.5 + 0.5;
            valid_history = all(greaterThanEqual(prev_uv, vec2(0.0))) &&
                            all(lessThanEqual(prev_uv, vec2(1.0)));
            // 深度拒绝：重投影 UV 处的当前帧深度与当前像素差异过大，说明
            // 历史样本来自不同表面（遮挡变化/快速视角移动），丢弃避免拖影
            if (valid_history) {
                const float prev_depth = texture(depth_texture, prev_uv).r;
                valid_history = abs(prev_depth - depth) <= 0.02 * depth + 0.0015;
            }
        }
    } else {
        // 关闭重投影：历史按当前 UV 采样（对照基线，仍使用历史内容）
        valid_history = true;
    }

    vec3 history = current;
    if (valid_history) {
        history = texture(history_gi, prev_uv).rgb;
    }

    // 邻域钳制：以当前帧 4 个斜向采样的范围约束历史，抑制重投影误差
    const vec2 texel = gi.screen.zw * 1.5;
    const vec3 c0 = texture(current_gi, clamp(in_uv + vec2(texel.x, texel.y), vec2(0.0), vec2(1.0))).rgb;
    const vec3 c1 = texture(current_gi, clamp(in_uv + vec2(-texel.x, texel.y), vec2(0.0), vec2(1.0))).rgb;
    const vec3 c2 = texture(current_gi, clamp(in_uv + vec2(texel.x, -texel.y), vec2(0.0), vec2(1.0))).rgb;
    const vec3 c3 = texture(current_gi, clamp(in_uv + vec2(-texel.x, -texel.y), vec2(0.0), vec2(1.0))).rgb;
    const vec3 neighborhood_min = min(min(min(c0, c1), min(c2, c3)), current);
    const vec3 neighborhood_max = max(max(max(c0, c1), max(c2, c3)), current);
    history = clamp(history, neighborhood_min, neighborhood_max);

    // params.w = 当前帧权重（首帧为 1，随后 1/n 收敛）
    out_color = vec4(mix(history, current, gi.params.w), 1.0);
}
