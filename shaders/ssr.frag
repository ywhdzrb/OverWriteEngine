#version 450
// 屏幕空间反射：从上一帧深度重建世界坐标/法线，沿反射方向世界空间步进，
// 投影回上一帧屏幕比对深度；命中后取上一帧颜色，alpha 作为材质命中掩码。
layout(location = 0) in vec2 in_uv;
layout(location = 0) out vec4 out_color;

layout(set = 14, binding = 0) uniform SsrUniforms {
    mat4 inv_prev_view_projection;
    mat4 prev_view_projection;
    vec4 prev_camera_position;  // xyz, w = 历史有效
} ssr;

layout(set = 1, binding = 0) uniform sampler2D prev_color;
layout(set = 2, binding = 0) uniform sampler2D prev_depth;

vec3 reconstructWorld(vec2 uv, float depth) {
    const vec4 clip = vec4(uv * 2.0 - 1.0, depth, 1.0);
    const vec4 world = ssr.inv_prev_view_projection * clip;
    return world.xyz / world.w;
}

void main() {
    if (ssr.prev_camera_position.w < 0.5) {
        out_color = vec4(0.0);
        return;
    }
    const float depth = texture(prev_depth, in_uv).r;
    if (depth >= 0.99999) {
        out_color = vec4(0.0);
        return;
    }

    const vec3 world_position = reconstructWorld(in_uv, depth);
    const vec3 view_dir = normalize(ssr.prev_camera_position.xyz - world_position);
    vec3 normal = cross(dFdx(world_position), dFdy(world_position));
    const float normal_length = length(normal);
    if (normal_length < 1e-8) {
        out_color = vec4(0.0);
        return;
    }
    normal /= normal_length;
    if (dot(normal, view_dir) < 0.0) {
        normal = -normal;
    }
    const vec3 ray_dir = reflect(-view_dir, normal);
    const vec3 origin = world_position + normal * 0.04;
    // 32 步覆盖约 18m；近处 0.2m 起步，过小会自交、过大会漏接触反射
    const float max_distance = 18.0;
    float t = 0.2;

    for (int step = 0; step < 32; ++step) {
        const vec3 ray_position = origin + ray_dir * t;
        const vec4 clip = ssr.prev_view_projection * vec4(ray_position, 1.0);
        if (clip.w <= 1e-4) {
            break;
        }
        const vec2 uv = clip.xy / clip.w * 0.5 + 0.5;
        if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) {
            break;
        }
        const float scene_depth = texture(prev_depth, uv).r;
        if (scene_depth < 0.99999) {
            const vec3 scene_position = reconstructWorld(uv, scene_depth);
            const float thickness = 0.2 + t * 0.025;
            if (distance(scene_position, ray_position) < thickness) {
                const float edge =
                    smoothstep(0.0, 0.06, uv.x) * smoothstep(0.0, 0.06, 1.0 - uv.x) *
                    smoothstep(0.0, 0.06, uv.y) * smoothstep(0.0, 0.06, 1.0 - uv.y);
                out_color = vec4(texture(prev_color, uv).rgb, edge);
                return;
            }
        }
        t += 0.45 + t * 0.02;
        if (t > max_distance) {
            break;
        }
    }
    out_color = vec4(0.0);
}
