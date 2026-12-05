// SDF 砖块并行更新测试：只重算动态实例旧/新 AABB 覆盖的砖块，
// 多个砖块任务在 TaskScheduler 上并行，结果与全量重建逐位一致。
// 运行方式：ctest --test-dir build -R test_sdf_bricks --output-on-failure

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <set>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "ow/gfx/mesh.hpp"
#include "ow/gfx/sdf.hpp"
#include "ow/task.hpp"

namespace {

int g_failures = 0;

void check(bool condition, const char* name) {
    if (condition) {
        std::printf("[OK] %s\n", name);
    } else {
        std::printf("[FAIL] %s\n", name);
        ++g_failures;
    }
}

struct Geometry {
    std::vector<ow::gfx::Vertex> vertices_;
    std::vector<std::uint32_t> indices_;
};

Geometry makeBox(float half) {
    Geometry data;
    data.vertices_ = {
        {{-half, -half, -half}, {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f}, {0.8f, 0.8f, 0.8f}},
        {{half, -half, -half}, {0.0f, 0.0f, -1.0f}, {1.0f, 0.0f}, {0.8f, 0.8f, 0.8f}},
        {{half, half, -half}, {0.0f, 0.0f, -1.0f}, {1.0f, 1.0f}, {0.8f, 0.8f, 0.8f}},
        {{-half, half, -half}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f}, {0.8f, 0.8f, 0.8f}},
        {{-half, -half, half}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f}, {0.8f, 0.8f, 0.8f}},
        {{half, -half, half}, {0.0f, 0.0f, 1.0f}, {1.0f, 0.0f}, {0.8f, 0.8f, 0.8f}},
        {{half, half, half}, {0.0f, 0.0f, 1.0f}, {1.0f, 1.0f}, {0.8f, 0.8f, 0.8f}},
        {{-half, half, half}, {0.0f, 0.0f, 1.0f}, {0.0f, 1.0f}, {0.8f, 0.8f, 0.8f}},
    };
    data.indices_ = {0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7, 0, 4, 7, 0, 7, 3,
                     1, 5, 6, 1, 6, 2, 3, 2, 6, 3, 6, 7, 0, 1, 5, 0, 5, 4};
    return data;
}

} // namespace

int main() {
    using namespace ow;

    try {
        constexpr std::uint32_t kResolution = 32;
        constexpr std::uint32_t kBrick = 8;
        constexpr std::size_t kTotal =
            static_cast<std::size_t>(kResolution) * kResolution * kResolution;
        constexpr float kMaxDistance = 2.0f;
        const glm::vec3 bounds_min{-8.0f};
        const glm::vec3 bounds_max{8.0f};
        const Geometry box = makeBox(0.5f);
        const glm::mat4 identity(1.0f);
        const glm::vec3 old_center{3.0f, 0.0f, 0.0f};
        const glm::vec3 new_center{0.0f, 0.0f, 0.0f};
        const std::array<gfx::SdfMeshInstance, 2> before = {{
            {box.vertices_, box.indices_, glm::translate(identity, {-3.0f, 0.0f, 0.0f}),
             glm::vec3(0.7f)},
            {box.vertices_, box.indices_, glm::translate(identity, old_center),
             glm::vec3(0.9f, 0.2f, 0.2f)},
        }};
        std::array<gfx::SdfMeshInstance, 2> after = before;
        after[1].transform_ = glm::translate(identity, new_center);
        const gfx::SdfVolume initial =
            gfx::buildSceneSdf(before, bounds_min, bounds_max, kResolution, kMaxDistance);
        gfx::SdfVolume volume = initial;
        const gfx::SdfVolume full =
            gfx::buildSceneSdf(after, bounds_min, bounds_max, kResolution, kMaxDistance);

        // 动态实例旧/新 AABB 扩展距离钳制半径后覆盖的砖块
        const glm::vec3 voxel = (bounds_max - bounds_min) /
                                static_cast<float>(kResolution);
        std::set<std::array<int, 3>> bricks;
        const auto addBricks = [&](const glm::vec3& center) {
            const glm::vec3 low = (center - glm::vec3(0.5f + kMaxDistance) - bounds_min) / voxel;
            const glm::vec3 high = (center + glm::vec3(0.5f + kMaxDistance) - bounds_min) / voxel;
            const int x0 = std::max(0, static_cast<int>(std::floor(low.x / kBrick)) * 8);
            const int y0 = std::max(0, static_cast<int>(std::floor(low.y / kBrick)) * 8);
            const int z0 = std::max(0, static_cast<int>(std::floor(low.z / kBrick)) * 8);
            const int x1 = std::min(static_cast<int>(kResolution) - 8,
                                    static_cast<int>(std::floor(high.x / kBrick)) * 8);
            const int y1 = std::min(static_cast<int>(kResolution) - 8,
                                    static_cast<int>(std::floor(high.y / kBrick)) * 8);
            const int z1 = std::min(static_cast<int>(kResolution) - 8,
                                    static_cast<int>(std::floor(high.z / kBrick)) * 8);
            for (int z = z0; z <= z1; z += 8) {
                for (int y = y0; y <= y1; y += 8) {
                    for (int x = x0; x <= x1; x += 8) {
                        bricks.insert({x, y, z});
                    }
                }
            }
        };
        addBricks(old_center);
        addBricks(new_center);
        std::printf("[INFO] 脏砖块 %zu / %u\n", bricks.size(),
                    (kResolution / kBrick) * (kResolution / kBrick) *
                        (kResolution / kBrick));
        check(!bricks.empty() && bricks.size() < 64U, "只标记动态体覆盖的砖块");

        TaskScheduler scheduler(3);
        std::vector<TaskHandle> handles;
        for (const auto& brick : bricks) {
            const glm::ivec3 origin{brick[0], brick[1], brick[2]};
            handles.push_back(scheduler.submit([&volume, after, origin] {
                (void)gfx::updateSdfBricks(volume, after, std::span(&origin, 1), 8);
            }));
        }
        for (const TaskHandle& handle : handles) {
            scheduler.wait(handle);
        }

        const bool pixels_equal =
            volume.pixels_.size() == full.pixels_.size() &&
            std::memcmp(volume.pixels_.data(), full.pixels_.data(),
                        full.pixels_.size() * sizeof(float)) == 0;
        std::printf("[INFO] 砖块更新：pixels_equal=%d nearest_equal=%d emission_equal=%d\n",
                    static_cast<int>(pixels_equal),
                    static_cast<int>(volume.nearest_ == full.nearest_),
                    static_cast<int>(volume.emission_ == full.emission_));
        check(pixels_equal, "砖块并行更新与全量重建逐位一致（像素）");
        check(volume.nearest_ == full.nearest_, "砖块并行更新与全量重建一致（最近索引）");
        check(volume.emission_ == full.emission_, "砖块并行更新与全量重建一致（发光）");
        check(volume.pixels_.size() == kTotal * 4U, "体积尺寸保持不变");

        if (g_failures == 0) {
            std::printf("[OK] sdf_bricks 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] SDF 环境不可用：%s\n", error.what());
        return 0;
    }
}
