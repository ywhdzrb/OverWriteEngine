#version 450

// 后处理合成：场景 + Bloom → 曝光/白平衡 → tonemap 前调色 → Uchimura/GT tonemap
// → tonemap 后调色（LGG / split toning / 高光染色）→ 色差 → 暗角 → 颗粒 → dither。
//
// 为什么不用 ACES：ACES 会压中间调、去饱和并把黄/橙往绿/粉扭转，二次元需要的
// 高饱和皮肤和干净的暗面会变灰。这里用 Uchimura(GT) 曲线并按亮度保色相混合，
// 默认参数下的观感与旧版接近，但高光/肤色更干净。
//
// set1 = 场景颜色，set2 = Bloom 结果（TextureSlot::Normal）。

layout(location = 0) in vec2 in_uv;

layout(set = 1, binding = 0) uniform sampler2D scene_texture;
layout(set = 2, binding = 0) uniform sampler2D bloom_texture;

layout(push_constant) uniform CompositePush {
    vec4 params;         // x = Bloom 强度, y = 曝光档数, z = 后段饱和度, w = 后段对比度
    vec4 white_balance;  // rgb = 白平衡增益, w = 暗角强度
    vec4 grade;          // x = lift, y = gain, z = 颗粒强度, w = 颗粒时间
    vec4 tint;           // rgb = 暗部染色（乘性）, w = 强度
    vec4 tone;           // x = hue-safe k, y = 前段对比, z = 前段饱和, w = dither
    vec4 highlight;      // rgb = 高光染色, w = 强度
    vec4 ca;             // x = 径向色差强度
} pc;

layout(location = 0) out vec4 out_color;

const vec3 LUMA = vec3(0.2126, 0.7152, 0.0722);

// Uchimura / Gran Turismo 式 tonemap（P=1, a=1, m=0.22, l=0.4, c=1.33）
vec3 uchimura(vec3 x) {
    const float P = 1.0;
    const float a = 1.0;
    const float m = 0.22;
    const float l = 0.4;
    const float c = 1.33;
    const float b = 0.0;
    const float l0 = ((P - m) * l) / a;
    const float S0 = m + l0;
    const float S1 = m + a * l0;
    // 肩部指数：保证 x→∞ 时 S→P（曲线单调、不出现负数）
    const float C2 = (a * P) / (P - S1);
    vec3 w0 = vec3(1.0) - smoothstep(0.0, m, x);  // toe
    vec3 w2 = step(m + l0, x);                    // shoulder
    vec3 w1 = vec3(1.0) - w0 - w2;                // 线性段
    vec3 T = m * pow(max(x, vec3(0.0)) / m, vec3(c)) + b;
    vec3 L = m + a * (x - m);
    vec3 S = P - (P - S1) * exp(-C2 * max(x - S0, vec3(0.0)) / P);
    return clamp(T * w0 + L * w1 + S * w2, 0.0, 1.0);
}

// 双路径：逐通道曲线 vs 亮度保色相，按 k 混合（k 大更保色相）
vec3 tonemapAnime(vec3 color, float k) {
    const float luma = max(dot(color, LUMA), 1e-4);
    const vec3 per_channel = uchimura(color);
    const vec3 hue_safe = color * (uchimura(vec3(luma)).r / luma);
    return mix(per_channel, hue_safe, k);
}

// 忽略 NaN/负值的亮度权重
float safeLuma(vec3 color) {
    return max(dot(color, LUMA), 0.0);
}

void main() {
    // 径向色差：只在画面外圈按 r^2 加权，二次元里几乎不可察觉
    vec2 uv = in_uv;
    if (pc.ca.x > 0.0) {
        const vec2 centered = in_uv - 0.5;
        const float r2 = dot(centered, centered);
        const float amount = pc.ca.x * r2;
        const vec2 dir = centered * amount;
        uv = in_uv + dir;
    }

    vec3 scene = texture(scene_texture, uv).rgb;
    vec3 bloom = texture(bloom_texture, uv).rgb;
    // Bloom 抗泛白：画面里接近纯白且低饱和的大块（天空、云）少发光
    const float bloom_max = max(scene.r, max(scene.g, scene.b));
    const float bloom_min = min(scene.r, min(scene.g, scene.b));
    if (bloom_max > 0.98 && (bloom_max - bloom_min) < 0.05) {
        bloom *= 0.2;
    }

    // 曝光与白平衡在 tonemap 之前：先统一线性辐射亮度
    vec3 color = (scene + bloom * pc.params.x) * exp2(pc.params.y) * pc.white_balance.rgb;

    // tonemap 前调色：pivot 0.18 对比 + 饱和度（饱和在曲线前做一部分，避免被压掉）
    color = max((color - 0.18) * pc.tone.y + 0.18, 0.0);
    color = mix(vec3(safeLuma(color)), color, pc.tone.z);

    // tonemap
    color = tonemapAnime(color, pc.tone.x);

    // tonemap 后：暗部染色（冷紫/暖棕） → LGG → 对比 → 饱和 → 高光染色
    const float luma = safeLuma(color);
    const float shadow_mask = 1.0 - smoothstep(0.0, 0.55, luma);
    color = mix(color, color * pc.tint.rgb, shadow_mask * pc.tint.w);

    color = color * pc.grade.y + pc.grade.x;
    color = (color - 0.5) * pc.params.w + 0.5;
    color = mix(vec3(safeLuma(color)), color, pc.params.z);

    const float highlight_mask = smoothstep(0.55, 1.0, safeLuma(color));
    color = mix(color, color * pc.highlight.rgb, highlight_mask * pc.highlight.w);

    // 暗角（乘性，非线性压暗，避免弄脏画面边缘）
    const vec2 centered = in_uv - 0.5;
    color *= clamp(1.0 - dot(centered, centered) * pc.white_balance.w, 0.0, 1.0);

    // 颗粒：单色、很轻，用来打散大面积渐变（天空）的色带
    if (pc.grade.z > 0.0) {
        const vec2 p = in_uv * vec2(1920.0, 1080.0) + pc.grade.w * vec2(37.0, 17.0);
        const float noise = fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453);
        color += (noise - 0.5) * pc.grade.z;
    }

    // IGN 抖动：8 bit 输出前加 1/255 噪点，消除天空色带
    if (pc.tone.w > 0.0) {
        const float ign = fract(52.9829189 * fract(dot(gl_FragCoord.xy,
                                                       vec2(0.06711056, 0.00583715))));
        color += (ign - 0.5) * pc.tone.w;
    }

    out_color = vec4(clamp(color, 0.0, 1.0), 1.0);
}
