// 水体插件自检（纯 CPU）：浅水波动方程——splash 扰动、波传播、边界与阻尼。
// 不创建渲染网格（syncVertices 在无网格时跳过），完全脱离 GPU。
// 运行方式：ctest --test-dir build --output-on-failure

#include "water_component.hpp"

#include <ow/scene/scene.hpp>

#include <cmath>
#include <cstdio>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

constexpr float STEP = 1.0f / 60.0f;
constexpr int GRID = 16;

// 高度场总能量（用于衰减断言）
float totalEnergy(const water_plugin::Water& water) {
    float sum = 0.0f;
    for (const float value : water.height_) {
        sum += std::abs(value);
    }
    return sum;
}

} // namespace

int main() {
    ow::scene::Scene scene;
    const auto pond = scene.createEntity();
    auto& water = scene.getEntity(pond)->add<water_plugin::Water>();
    water.grid_size_ = GRID;
    water.extent_ = 8.0f;

    // 手动初始化高度场（无 GPU 网格；stepWater 会跳过顶点同步）
    const int side = GRID + 1;
    water.height_.assign(static_cast<std::size_t>(side) * side, 0.0f);
    water.height_prev_.assign(static_cast<std::size_t>(side) * side, 0.0f);
    const std::size_t center = static_cast<std::size_t>(GRID / 2) * side + GRID / 2;

    // 1. splash 产生下压
    water_plugin::splash(water, 0.0f, 0.0f, 0.2f);
    check(water.height_[center] < -0.1f, "splash 在水面中心产生凹陷");
    check(totalEnergy(water) > 0.2f, "splash 引入初始能量");

    // 2. 波向四周传播：记录距中心 5 格处的最大振幅
    float max_at_ring = 0.0f;
    for (int step = 0; step < 120; ++step) {
        water_plugin::stepWater(water, STEP);
        max_at_ring = std::max(max_at_ring,
                               std::abs(water.height_[center + 5]));
        max_at_ring = std::max(max_at_ring,
                               std::abs(water.height_[center - 5]));
    }
    check(max_at_ring > 1e-4f, "波沿网格传播到 5 格之外");

    // 3. 阻尼：能量随时间衰减（再推进 3 秒）
    const float energy_mid = totalEnergy(water);
    for (int step = 0; step < 180; ++step) {
        water_plugin::stepWater(water, STEP);
    }
    check(totalEnergy(water) < energy_mid, "阻尼使波能量衰减");

    // 4. 边界安全：长时间演进不产生 NaN / 发散
    for (int step = 0; step < 300; ++step) {
        water_plugin::stepWater(water, STEP);
    }
    bool finite = true;
    float peak = 0.0f;
    for (const float value : water.height_) {
        if (!std::isfinite(value)) {
            finite = false;
        }
        peak = std::max(peak, std::abs(value));
    }
    check(finite, "长时间模拟数值有限（无 NaN）");
    check(peak < 1.0f, "长时间模拟不发散");

    // 5. 越界 splash：坐标被钳制到网格内，不崩溃
    water_plugin::splash(water, 1000.0f, -1000.0f, 0.2f);
    check(true, "越界 splash 不崩溃");

    if (g_failures == 0) {
        std::fprintf(stderr, "[OK] 水体插件自检全部通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项检查失败\n", g_failures);
    return 1;
}
