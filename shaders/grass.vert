#version 450
// GPU 草：交叉草叶 quad 实例化；按高度做风摆与颜色渐变。
layout(location = 0) in vec3 in_position;  // 草叶局部坐标（y = 0..1）
layout(location = 1) in vec3 in_normal;    // 草叶朝向（简单光照）
layout(location = 2) in vec4 in_position_height;  // 实例：世界位置 xyz + 高度
layout(location = 3) in vec4 in_color_yaw;        // 实例：颜色 rgb + yaw

layout(push_constant) uniform Push {
    mat4 view_projection;
    vec4 time_wind;       // x = 时间，y = 风强
    vec4 sun_direction;   // xyz = 指向太阳，w = 强度
    vec4 ambient;         // rgb = 环境色
} pc;

layout(location = 0) out vec3 out_color;

void main() {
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
    const vec3 light =
        pc.ambient.rgb +
        vec3(pc.sun_direction.w) *
            max(dot(normal, normalize(pc.sun_direction.xyz)), 0.0);
    out_color = in_color_yaw.rgb * light * (0.55 + 0.45 * in_position.y);
}
