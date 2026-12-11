#version 450
// GPU 草：交叉草叶 quad 实例化；视距/密度剔除、风摆与高度渐变。
layout(location = 0) in vec3 in_position;  // 草叶局部坐标（y = 0..1）
layout(location = 1) in vec3 in_normal;    // 草叶朝向（简单光照）
layout(location = 2) in vec2 in_uv;                // 草叶贴图 UV
layout(location = 3) in vec4 in_position_height;  // 实例：世界位置 xyz + 高度
layout(location = 4) in vec4 in_color_yaw;        // 实例：颜色 rgb + yaw

layout(push_constant) uniform Push {
    mat4 view_projection;
    vec4 time_wind;    // x = 时间，y = 风强，z = 太阳亮度，w = 环境亮度
    vec4 camera_cull;  // xyz = 相机位置，w = 最大绘制距离（<=0 关闭剔除）
    vec4 cull_misc;    // x = 淡出起点，y = 最小密度，z = 单面 LOD 距离
    // x = 低模阈值（0 = 无低模网格），y = 本 draw 模式（0 主网格 / 1 低模）
    vec4 lod_split;
} pc;

layout(location = 0) out vec3 out_color;
layout(location = 1) out vec2 out_uv;

void main() {
    const float dist = distance(in_position_height.xz, pc.camera_cull.xz);
    // 视距剔除：超过最大距离的草叶退化到裁剪外
    if (pc.camera_cull.w > 0.0) {
        if (dist > pc.camera_cull.w) {
            gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
            out_color = vec3(0.0);
            return;
        }
        // 距离密度：近处全绘，向最大距离线性降到最小密度；哈希丢弃
        const float t = clamp((pc.camera_cull.w - dist) /
                                  max(pc.camera_cull.w - pc.cull_misc.x, 0.001),
                              0.0, 1.0);
        const float density = mix(pc.cull_misc.y, 1.0, t);
        const float hash =
            fract(sin(dot(in_position_height.xz, vec2(12.9898, 78.233))) * 43758.5453);
        if (hash > density) {
            gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
            out_color = vec3(0.0);
            return;
        }
    }
    // 独立低模网格分流：主网格只画近处，低模只画远处
    if (pc.lod_split.x > 0.0) {
        const bool far = dist >= pc.lod_split.x;
        if ((pc.lod_split.y < 0.5 && far) || (pc.lod_split.y > 0.5 && !far)) {
            gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
            out_color = vec3(0.0);
            return;
        }
    }
    // 草叶 LOD：远处只保留第一片 quad（单面低模）；低模网格不再应用
    if (pc.cull_misc.z > 0.0 && dist > pc.cull_misc.z && in_normal.x > 0.5 &&
        pc.lod_split.y < 0.5) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        out_color = vec3(0.0);
        return;
    }

    const float yaw = in_color_yaw.w;
    const float c = cos(yaw);
    const float s = sin(yaw);
    vec3 local = in_position;
    // 风摆：叶尖摆动大，相位随实例位置变化
    const float phase = pc.time_wind.x * 2.0 + in_position_height.x * 0.15 +
                        in_position_height.z * 0.1;
    local.x += sin(phase) * pc.time_wind.y * local.y * local.y;
    local.z += cos(phase * 1.3) * pc.time_wind.y * 0.5 * local.y * local.y;
    const vec3 rotated =
        vec3(local.x * c - local.z * s, local.y, local.x * s + local.z * c);
    const vec3 world =
        in_position_height.xyz + rotated * vec3(1.0, in_position_height.w, 1.0);
    gl_Position = pc.view_projection * vec4(world, 1.0);

    const vec3 normal = normalize(vec3(in_normal.x * c - in_normal.z * s, 0.6,
                                       in_normal.x * s + in_normal.z * c));
    const vec3 sun_dir = normalize(vec3(0.4, 1.0, 0.3));
    const vec3 light =
        vec3(pc.time_wind.w) +
        vec3(pc.time_wind.z) * max(dot(normal, sun_dir), 0.0);
    out_color = in_color_yaw.rgb * light * (0.55 + 0.45 * in_position.y);
    out_uv = in_uv;
}
