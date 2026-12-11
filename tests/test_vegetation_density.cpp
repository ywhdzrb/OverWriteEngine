// 植被撒点密度曲线测试：高度/坡度调制、确定性、乱序曲线与全拒绝。

#include <ow/gfx/terrain.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (condition) {
        std::printf("[OK] %s\n", what);
    } else {
        std::printf("[FAIL] %s\n", what);
        ++g_failures;
    }
}

} // namespace

int main() {
    using namespace ow::gfx;

    // 17x17 斜坡：高度沿 x 从 0 线性到 10（坡度约 5.7°，法线 Y ≈ 0.995）
    constexpr std::uint32_t kResolution = 17;
    std::vector<float> heights(kResolution * kResolution);
    for (std::uint32_t iz = 0; iz < kResolution; ++iz) {
        for (std::uint32_t ix = 0; ix < kResolution; ++ix) {
            heights[static_cast<std::size_t>(iz) * kResolution + ix] =
                static_cast<float>(ix) * 10.0f / 16.0f;
        }
    }
    Terrain terrain(kResolution, 100.0f, std::move(heights));

    VegetationScatterConfig base;
    base.count_ = 100;
    base.min_normal_y_ = 0.75f;
    base.min_scale_ = 0.8f;
    base.max_scale_ = 1.4f;
    base.seed_ = 12345U;

    const std::vector<VegetationPlacement> plain = scatterVegetation(terrain, base);
    check(plain.size() == 100, "无密度曲线撒满候选数");
    bool heights_in_range = true;
    for (const VegetationPlacement& placement : plain) {
        heights_in_range = heights_in_range && placement.position_.y >= 0.0f &&
                           placement.position_.y <= 10.0f + 1e-3f;
    }
    check(heights_in_range, "撒点高度在斜坡范围内");

    // 确定性
    const std::vector<VegetationPlacement> plain_again = scatterVegetation(terrain, base);
    check(plain_again.size() == plain.size() &&
              plain_again.front().position_ == plain.front().position_,
          "相同种子结果确定");

    // 高度密度：5m 以下拒绝，6m 以上全保留，中间线性过渡
    VegetationScatterConfig height_curve = base;
    height_curve.height_density_ = {
        {0.0f, 0.0f}, {5.0f, 0.0f}, {6.0f, 1.0f}, {10.0f, 1.0f}};
    const std::vector<VegetationPlacement> high = scatterVegetation(terrain, height_curve);
    check(!high.empty() && high.size() < plain.size(), "高度密度减少撒点数量");
    bool all_high = true;
    for (const VegetationPlacement& placement : high) {
        all_high = all_high && placement.position_.y >= 5.0f - 1e-3f;
    }
    check(all_high, "高度密度只保留高海拔点");
    std::printf("[INFO] 高度密度：%zu / %zu\n", high.size(), plain.size());

    // 乱序关键点与排序结果一致
    VegetationScatterConfig shuffled = height_curve;
    shuffled.height_density_ = {
        {10.0f, 1.0f}, {0.0f, 0.0f}, {6.0f, 1.0f}, {5.0f, 0.0f}};
    const std::vector<VegetationPlacement> shuffled_result =
        scatterVegetation(terrain, shuffled);
    check(shuffled_result.size() == high.size(), "乱序密度曲线结果一致");

    // 坡度密度：全部拒绝 / 全部保留
    VegetationScatterConfig reject_slope = base;
    reject_slope.slope_density_ = {{0.0f, 0.0f}, {1.0f, 0.0f}};
    check(scatterVegetation(terrain, reject_slope).empty(), "坡度密度为零时全拒绝");
    VegetationScatterConfig keep_slope = base;
    keep_slope.slope_density_ = {{0.0f, 1.0f}, {1.0f, 1.0f}};
    check(scatterVegetation(terrain, keep_slope).size() == plain.size(),
          "坡度密度为一时全部保留");

    // 密度曲线不改变比例/朝向的取值域
    bool scale_in_range = true;
    for (const VegetationPlacement& placement : high) {
        scale_in_range = scale_in_range && placement.scale_ >= 0.8f &&
                         placement.scale_ <= 1.4f;
    }
    check(scale_in_range, "密度调制不改变缩放范围");

    if (g_failures == 0) {
        std::printf("[OK] 植被密度曲线全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
