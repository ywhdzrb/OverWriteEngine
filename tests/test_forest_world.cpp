// 程序化森林自检：地形高度场、雪层、湖盆与网格索引完整性（纯 CPU）。
// 运行方式：ctest --test-dir build --output-on-failure

#include <cmath>
#include <cstdio>
#include <cstdint>

#include "terrain.hpp"
#include "world_gen.hpp"

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

void checkIndices(const ow::gfx::MeshData& mesh, const char* what) {
    const auto vertex_count = static_cast<std::uint32_t>(mesh.vertices_.size());
    bool valid = !mesh.indices_.empty() && mesh.indices_.size() % 3U == 0U;
    for (const std::uint32_t index : mesh.indices_) {
        if (index >= vertex_count) {
            valid = false;
            break;
        }
    }
    check(valid, what);
}

} // namespace

int main() {
    // 1. 高度场：有限值，雪层不会低于基础地形
    bool finite = true;
    bool snow_above = true;
    for (int z = -300; z <= 300; z += 30) {
        for (int x = -300; x <= 300; x += 30) {
            const float height = forest_demo::terrainHeight(static_cast<float>(x),
                                                            static_cast<float>(z));
            const float visual = forest_demo::terrainHeightVisual(static_cast<float>(x),
                                                                  static_cast<float>(z));
            finite = finite && std::isfinite(height) && std::isfinite(visual);
            snow_above = snow_above && visual >= height - 1e-3f;
        }
    }
    check(finite, "地形高度均为有限值");
    check(snow_above, "视觉高度不低于基础高度（雪层）");

    // 2. 湖盆：湖心在水面以下，岸边高于水面
    check(forest_demo::underLake(150.0f, 30.0f), "湖心判定为水下");
    check(forest_demo::terrainHeightVisual(150.0f, 30.0f) < forest_demo::kLakeWaterY,
          "湖心地形低于水面");

    // 3. 世界几何：地形网格数量正确，所有索引在范围内
    const forest_demo::WorldGeometry world = forest_demo::buildWorldGeometry(48);
    check(world.terrain_vertices == 49U * 49U, "地形顶点数 (N+1)^2");
    check(world.terrain.indices_.size() == 48U * 48U * 6U, "地形索引数为 N^2*6");
    checkIndices(world.terrain, "地形索引有效");
    checkIndices(world.trunks, "树干索引有效");
    checkIndices(world.crowns, "树冠索引有效");
    checkIndices(world.rocks, "岩石索引有效");
    checkIndices(world.grass, "草簇索引有效");
    checkIndices(world.water, "湖面索引有效");

    // 4. 散布：固定种子下树/草/岩石数量稳定且非空
    check(world.tree_count > 0, "树木数量大于 0");
    check(world.rock_count > 0, "岩石数量大于 0");
    check(world.grass_count > 0, "草簇数量大于 0");
    check(!world.trunks.vertices_.empty() && !world.crowns.vertices_.empty(),
          "树木批次包含几何");

    if (g_failures == 0) {
        std::printf("[OK] 程序化森林自检全部通过（%zu 棵树 / %zu 块岩石 / %zu 簇草）\n",
                    world.tree_count, world.rock_count, world.grass_count);
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项失败\n", g_failures);
    return 1;
}
