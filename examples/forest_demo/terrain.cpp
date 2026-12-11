// 程序化地形函数实现（源自作者的另一原型项目 vulkan-atelier）。噪声全部是确定性的，
// 保证地形网格、植被散布与相机贴地完全一致。
// 世界 700m 见方：中央森林谷地、北侧山脉、东侧湖泊、西侧草原丘陵、南侧峡谷。

#include "terrain.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace forest_demo {
namespace {

float hash2(int x, int z) {
    uint32_t h = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(z) * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return static_cast<float>((h ^ (h >> 16)) & 0xffffffu) / 16777215.0f;
}

float valueNoise(float x, float z) {
    float fx = std::floor(x);
    float fz = std::floor(z);
    int ix = static_cast<int>(fx);
    int iz = static_cast<int>(fz);
    float tx = x - fx;
    float tz = z - fz;
    tx = tx * tx * (3.0f - 2.0f * tx);
    tz = tz * tz * (3.0f - 2.0f * tz);
    float a = hash2(ix, iz);
    float b = hash2(ix + 1, iz);
    float c = hash2(ix, iz + 1);
    float d = hash2(ix + 1, iz + 1);
    return (a * (1.0f - tx) + b * tx) * (1.0f - tz) + (c * (1.0f - tx) + d * tx) * tz;
}

float fbm(float x, float z, int octaves) {
    float sum = 0.0f;
    float amp = 1.0f;
    float norm = 0.0f;
    for (int i = 0; i < octaves; ++i) {
        sum += valueNoise(x, z) * amp;
        norm += amp;
        x = x * 2.03f + 17.1f;
        z = z * 2.03f - 9.7f;
        amp *= 0.5f;
    }
    return sum / norm;
}

// 山脊噪声：把噪声折叠成尖脊，平方后脊线更锐利。
float ridged(float x, float z, int octaves) {
    float sum = 0.0f;
    float amp = 1.0f;
    float norm = 0.0f;
    for (int i = 0; i < octaves; ++i) {
        float n = 1.0f - std::abs(valueNoise(x, z) * 2.0f - 1.0f);
        sum += n * n * amp;
        norm += amp;
        x = x * 2.07f + 3.3f;
        z = z * 2.07f + 8.9f;
        amp *= 0.5f;
    }
    return sum / norm;
}

float smoothstepf(float a, float b, float x) {
    float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// 森林谷地中心 (0,-55) 的归一化距离，权重在 55m 内满、150m 外归零。
float valleyMask(float x, float z) {
    float d = std::sqrt(x * x + (z + 55.0f) * (z + 55.0f));
    return 1.0f - smoothstepf(55.0f, 150.0f, d);
}

}  // namespace

float lakeDistance(float x, float z) {
    // 湖岸往森林方向鼓出一块，形成半岛和浅湾。
    float dx = (x - 150.0f) / 100.0f;
    float dz = (z - 30.0f) / 65.0f;
    float warp = (valueNoise(x * 0.025f, z * 0.025f) - 0.5f) * 0.12f;
    return std::sqrt(dx * dx + dz * dz) + warp;
}

float terrainHeight(float x, float z) {
    // 低频基础丘陵。
    float base = (fbm(x * 0.0030f, z * 0.0030f, 4) - 0.5f) * 14.0f;

    // 北侧山系：z=-225 起坡，z=-340 达到主峰。
    float mountain_w = smoothstepf(225.0f, 335.0f, -z);
    float ridge = ridged(x * 0.0032f, z * 0.0032f, 4);
    float ridge2 = ridged(x * 0.0080f + 31.0f, z * 0.0080f - 12.0f, 3);
    float mountain = mountain_w * (6.0f + ridge * 70.0f + ridge2 * 34.0f);

    // 西侧草原丘陵。
    float hill_w = smoothstepf(90.0f, 260.0f, -x);
    float hills = hill_w * (3.0f + fbm(x * 0.0085f, z * 0.0085f, 3) * 26.0f);

    float h = base + mountain + hills;

    // 东侧湖盆：湖心挖到 -4.5m，岸线平滑过渡回地形。
    float ld = lakeDistance(x, z);
    float lake = 1.0f - smoothstepf(0.82f, 1.26f, ld);
    h = h * (1.0f - lake) + (-4.5f + ld * 2.9f) * lake;

    // 南侧峡谷：东西向的 V 形深沟，边缘用噪声扭曲。
    float south_w = smoothstepf(190.0f, 235.0f, z);
    float wander = (valueNoise(x * 0.009f, z * 0.009f) - 0.5f) * 22.0f;
    float cd = std::abs(z - 262.0f + wander);
    float canyon = (1.0f - smoothstepf(9.0f, 42.0f, cd)) * south_w;
    h -= canyon * (22.0f + fbm(x * 0.016f, z * 0.016f, 2) * 12.0f);

    // 森林谷地压平，保留一点起伏。
    float valley = valleyMask(x, z);
    float floor_h = -0.45f + (fbm(x * 0.05f, z * 0.05f, 2) - 0.5f) * 0.8f;
    h = h * (1.0f - valley * 0.90f) + floor_h * (valley * 0.90f);

    // 地表细节。
    h += (fbm(x * 0.09f, z * 0.09f, 2) - 0.5f) * 0.35f;
    return h;
}

float terrainHeightVisual(float x, float z) {
    float h = terrainHeight(x, z);
    float slope = terrainSlope(x, z);
    float snow = smoothstepf(24.0f, 38.0f, h) * (1.0f - smoothstepf(0.85f, 1.0f, slope));
    return h + snow * (0.35f + slope * 1.1f);
}

float terrainSlope(float x, float z) {
    constexpr float e = 1.0f;
    float hx = terrainHeight(x + e, z) - terrainHeight(x - e, z);
    float hz = terrainHeight(x, z + e) - terrainHeight(x, z - e);
    glm::vec3 n = glm::normalize(glm::vec3(-hx, 2.0f * e, -hz));
    return 1.0f - n.y;
}

glm::vec4 terrainBlend(float x, float z, float height) {
    return terrainBlendSlope(x, z, height, terrainSlope(x, z));
}

glm::vec4 terrainBlendSlope(float x, float z, float height, float slope) {
    float ld = lakeDistance(x, z);

    // 岩石：陡坡为主，中高海拔叠加，用噪声打碎边界。
    float rock = smoothstepf(0.10f, 0.30f, slope) * 0.95f +
                 smoothstepf(10.0f, 26.0f, height) * 0.85f;
    rock = std::clamp(rock + (fbm(x * 0.07f, z * 0.07f, 2) - 0.5f) * 0.30f, 0.0f, 1.0f);

    // 雪：雪线以上，陡壁挂不住雪。
    float snow = smoothstepf(42.0f, 62.0f, height) * (1.0f - smoothstepf(0.85f, 1.0f, slope));
    snow = std::clamp(snow + (fbm(x * 0.035f, z * 0.035f, 2) - 0.5f) * 0.18f, 0.0f, 1.0f);

    // 沙：湖岸水线附近。
    float shore = 1.0f - smoothstepf(0.99f, 1.10f, ld);
    float sand = shore * (1.0f - smoothstepf(0.5f, 2.6f, height));
    sand = std::clamp(sand * (1.0f - rock * 0.8f), 0.0f, 1.0f);

    // 草：湿度噪声决定草原/林地，谷地与山脚偏泥土。
    float moisture = fbm(x * 0.013f + 7.0f, z * 0.013f - 3.0f, 3);
    float grass = (1.0f - rock) * (1.0f - snow) * (1.0f - sand) * (0.35f + 0.75f * moisture);
    float valley = valleyMask(x, z);
    grass *= 1.0f - valley * 0.55f;
    grass = std::clamp(grass, 0.0f, 1.0f);

    // 归一化，保证权重和为 1，泥土 = 余量。
    float sum = grass + rock + sand + snow;
    if (sum > 1.0f) {
        grass /= sum;
        rock /= sum;
        sand /= sum;
        snow /= sum;
    }
    return glm::vec4(grass, rock, sand, snow);
}

float forestDensity(float x, float z) {
    float h = terrainHeight(x, z);
    if (h < -0.9f || h > 36.0f) return 0.0f;
    float slope = terrainSlope(x, z);
    if (slope > 0.34f) return 0.0f;
    float ld = lakeDistance(x, z);
    if (ld < 1.16f) return 0.0f;

    float patch = fbm(x * 0.014f, z * 0.014f, 3);
    float noise_mask = smoothstepf(0.40f, 0.62f, patch);
    float valley = valleyMask(x, z);
    float density = valley * (0.65f + 0.60f * noise_mask);

    // 山坡低处的零星林地。
    float mountain_w = smoothstepf(120.0f, 230.0f, -z);
    density += mountain_w * noise_mask * 0.30f * (1.0f - smoothstepf(16.0f, 30.0f, h));

    // 草原基本无树。
    float hill_w = smoothstepf(130.0f, 260.0f, -x);
    density *= 1.0f - hill_w * 0.9f;

    // 峡谷两侧保持裸岩。
    if (z > 220.0f) density *= 1.0f - smoothstepf(220.0f, 255.0f, z) * 0.8f;
    return std::clamp(density, 0.0f, 1.0f);
}

float meadowDensity(float x, float z) {
    float h = terrainHeight(x, z);
    if (h < -0.7f || h > 45.0f) return 0.0f;
    float slope = terrainSlope(x, z);
    if (slope > 0.30f) return 0.0f;
    float ld = lakeDistance(x, z);
    if (ld < 1.02f) return 0.0f;

    float hill_w = smoothstepf(70.0f, 190.0f, -x);
    float valley = valleyMask(x, z);
    float density = 0.20f + hill_w * 0.95f;
    density *= 1.0f - valley * 0.50f;
    density *= 1.0f - smoothstepf(26.0f, 42.0f, h);
    return std::clamp(density, 0.0f, 1.0f);
}

bool underLake(float x, float z) {
    return lakeDistance(x, z) < 1.06f && terrainHeight(x, z) < kLakeWaterY;
}

}  // namespace forest_demo
