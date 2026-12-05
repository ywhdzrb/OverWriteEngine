#version 450
// 真实 SDF 场景的 GI（MRT 第二附件输出，供时间累积）：
// 全屏 pass 把地面世界坐标映射到 SDF，4 方向抖动 trace 得到 GI 贡献。
layout(location = 0) out vec4 color0;
layout(location = 1) out vec4 gi_color;

layout(set = 1, binding = 0) uniform sampler3D sdf_texture;

layout(push_constant) uniform Push {
    float frame_seed;  // 帧号/种子：驱动抖动角变化
} push;

const vec3 kSdfMin = vec3(-8.0);
const vec3 kSdfSize = vec3(16.0);

float sampleSceneSdf(vec3 world_position) {
    const vec3 uv = (world_position - kSdfMin) / kSdfSize;
    if (any(lessThan(uv, vec3(0.0))) || any(greaterThan(uv, vec3(1.0)))) {
        return 1000.0;
    }
    return texture(sdf_texture, uv).r;
}

vec3 sampleSceneSdfAlbedo(vec3 world_position) {
    const vec3 uv = (world_position - kSdfMin) / kSdfSize;
    return texture(sdf_texture, uv).gba;
}

vec3 sdfTraceOnce(vec3 origin, vec3 direction) {
    float t = 0.3;
    for (int i = 0; i < 8; ++i) {
        const vec3 p = origin + direction * t;
        const float d = sampleSceneSdf(p);
        if (d < 0.15) {
            const vec3 hit = sampleSceneSdfAlbedo(p);
            float t2 = 0.3;
            for (int j = 0; j < 4; ++j) {
                const vec3 p2 = p + direction * t2;
                const float d2 = sampleSceneSdf(p2);
                if (d2 < 0.15) {
                    return hit * 0.6 + sampleSceneSdfAlbedo(p2) * 0.4;
                }
                t2 += max(d2, 0.2);
                if (t2 > 3.0) break;
            }
            return hit * 0.8;
        }
        t += max(d, 0.15);
        if (t > 4.0) break;
    }
    return vec3(0.0);
}

void main() {
    const vec2 uv = gl_FragCoord.xy / vec2(64.0);
    const vec3 world = vec3(uv.x * 16.0 - 8.0, 0.0, uv.y * 16.0 - 8.0);
    const vec3 normal = vec3(0.0, 1.0, 0.0);
    const vec3 tangent = vec3(1.0, 0.0, 0.0);
    const vec3 bitangent = vec3(0.0, 0.0, 1.0);
    // 每帧 4 个随机半球方向（余弦加权平均）；起点沿法线偏移避免自命中
    const vec3 origin = world + normal * 0.4;
    vec3 sum = vec3(0.0);
    for (int k = 0; k < 4; ++k) {
        const float seed = push.frame_seed + float(k) * 0.25;
        const float r1 = fract(seed * 0.6180339 + 0.5);
        const float r2 = fract(seed * 0.3819660 + 0.25);
        const float cos_theta = sqrt(1.0 - r1);
        const float sin_theta = sqrt(r1);
        const float phi = 6.2831853 * r2;
        const vec3 direction = normalize(tangent * cos(phi) * sin_theta +
                                         bitangent * sin(phi) * sin_theta + normal * cos_theta);
        sum += sdfTraceOnce(origin, direction);
    }
    const vec3 gi = sum * 0.25;
    color0 = vec4(0.0, 0.0, 0.0, 1.0);
    gi_color = vec4(gi, 1.0);
}
