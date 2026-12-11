// 地形叠加编辑层测试：笔刷增量、应用/撤销/提交、快照恢复与非法状态。

#include <ow/gfx/terrain.hpp>
#include <ow/gfx/terrain_edit.hpp>

#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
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

    std::vector<float> heights(25, 0.0f);
    Terrain terrain(5, 100.0f, std::move(heights));
    TerrainEditLayer layer(5);
    check(layer.empty() && layer.revision() == 0, "初始空层");

    // 半径 40 世界单位 → 索引半径 1.6，覆盖中心采样 (2,2)
    layer.addBrush(terrain, 0.0f, 0.0f, 40.0f, 2.0f);
    check(!layer.empty() && layer.revision() == 1, "笔刷写入增量");
    check(layer.deltaAt(2, 2) > 1.5f, "中心增量接近 delta");
    check(layer.deltaAt(0, 0) == 0.0f, "半径外无增量");

    const std::vector<float> snapshot = layer.snapshot();
    layer.applyTo(terrain);
    check(layer.applied(), "apply 标记已应用");
    check(terrain.heights()[12] > 1.5f, "应用后地形中心抬高");
    check(terrain.revision() > 0, "地形 revision 增加");
    const std::uint32_t applied_revision = terrain.revision();

    bool threw = false;
    try {
        layer.applyTo(terrain);
    } catch (const std::logic_error&) {
        threw = true;
    }
    check(threw, "重复 apply 抛异常");
    check(terrain.revision() == applied_revision, "重复 apply 未改动地形");

    layer.revertFrom(terrain);
    check(!layer.applied(), "revert 清除应用标记");
    check(terrain.heights()[12] == 0.0f, "撤销后地形恢复");

    layer.applyTo(terrain);
    threw = false;
    try {
        layer.setDelta(0, 0, 1.0f);
    } catch (const std::logic_error&) {
        threw = true;
    }
    check(threw, "应用状态下拒绝修改增量");

    layer.revertFrom(terrain);
    layer.commitTo(terrain);
    check(layer.empty() && !layer.applied(), "commit 清空层");
    check(terrain.heights()[12] > 1.5f, "commit 保留地形结果");

    layer.restore(snapshot);
    check(!layer.empty(), "快照恢复增量");
    check(layer.deltaAt(2, 2) > 1.5f, "恢复后中心增量");

    // 分辨率不一致
    std::vector<float> small_heights(16, 0.0f);
    Terrain small(4, 50.0f, std::move(small_heights));
    threw = false;
    try {
        layer.applyTo(small);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "分辨率不一致拒绝应用");

    // 快照长度校验
    threw = false;
    try {
        layer.restore(std::span<const float>(snapshot.data(), 3));
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "快照长度不一致拒绝恢复");

    // 非有限/越界增量忽略
    const std::uint32_t revision_before = layer.revision();
    layer.setDelta(0, 0, std::numeric_limits<float>::quiet_NaN());
    layer.setDelta(99, 0, 1.0f);
    check(layer.revision() == revision_before, "非法增量被忽略");

    // 多次笔刷叠加
    layer.clear();
    layer.addBrush(terrain, 0.0f, 0.0f, 100.0f, 1.0f);
    layer.addBrush(terrain, 0.0f, 0.0f, 100.0f, 1.0f);
    check(layer.deltaAt(2, 2) > 1.8f, "多次笔刷增量叠加");

    if (g_failures == 0) {
        std::printf("[OK] 地形叠加编辑层全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
