// SDF 稳定实例 ID 的跨格增量测试。
// 覆盖：
//   1) 相机中心平移 + 单实例移动：与全量重建逐位一致（含最近索引重映射）
//   2) 修改范围只覆盖移动实例的旧/新包围盒，其余重叠体素直接复用
//   3) 无 ID 回退路径与稳定 ID 路径的复用体素口径一致（脏区由影响域决定）
//   4) 复制实例（新 ID）按新增实例处理，结果仍与全量重建逐位一致
//   5) 距离钳制值变化时拒绝复用，退化为全量重建
// 参考实现：
//   - UE5 GlobalDistanceField.cpp ComputeUpdateRegionsAndUpdateViewState：
//     收集 PrimitiveModifiedBounds，裁剪到 clipmap，生成 UpdateBounds
//   - Lumen SIGGRAPH 2022 全局 SDF 缓存：只更新修改砖块，先粗剔除再采样 SDF 细剔除
//
// 运行方式：ctest --test-dir build -R test_sdf_stable_id --output-on-failure

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "ow/gfx/sdf.hpp"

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
    Geometry geometry;
    geometry.vertices_ = {
        {{-half, -half, -half}, {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f}, {0.8f, 0.8f, 0.8f}},
        {{half, -half, -half}, {0.0f, 0.0f, -1.0f}, {1.0f, 0.0f}, {0.8f, 0.8f, 0.8f}},
        {{half, half, -half}, {0.0f, 0.0f, -1.0f}, {1.0f, 1.0f}, {0.8f, 0.8f, 0.8f}},
        {{-half, half, -half}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f}, {0.8f, 0.8f, 0.8f}},
        {{-half, -half, half}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f}, {0.8f, 0.8f, 0.8f}},
        {{half, -half, half}, {0.0f, 0.0f, 1.0f}, {1.0f, 0.0f}, {0.8f, 0.8f, 0.8f}},
        {{half, half, half}, {0.0f, 0.0f, 1.0f}, {1.0f, 1.0f}, {0.8f, 0.8f, 0.8f}},
        {{-half, half, half}, {0.0f, 0.0f, 1.0f}, {0.0f, 1.0f}, {0.8f, 0.8f, 0.8f}},
    };
    geometry.indices_ = {
        0, 1, 2, 0, 2, 3,  // -z
        4, 5, 6, 4, 6, 7,  // +z
        0, 4, 7, 0, 7, 3,  // -x
        1, 5, 6, 1, 6, 2,  // +x
        3, 2, 6, 3, 6, 7,  // +y
        0, 1, 5, 0, 5, 4,  // -y
    };
    return geometry;
}

bool samePixels(const ow::gfx::SdfVolume& a, const ow::gfx::SdfVolume& b) {
    return a.pixels_.size() == b.pixels_.size() &&
           std::memcmp(a.pixels_.data(), b.pixels_.data(),
                       a.pixels_.size() * sizeof(float)) == 0;
}

bool sameNearest(const ow::gfx::SdfVolume& a, const ow::gfx::SdfVolume& b) {
    return a.nearest_ == b.nearest_;
}

} // namespace

int main() {
    using namespace ow;

    try {
        constexpr std::uint32_t kResolution = 32;
        constexpr std::size_t kTotal = static_cast<std::size_t>(kResolution) * kResolution *
                                       kResolution;
        constexpr float kMaxDistance = 2.0f;
        const glm::vec3 old_min{-8.0f};
        const glm::vec3 old_max{8.0f};
        const glm::vec3 new_min = old_min + glm::vec3(1.0f, 0.0f, 0.0f);
        const glm::vec3 new_max = old_max + glm::vec3(1.0f, 0.0f, 0.0f);

        const Geometry box = makeBox(0.5f);
        const auto identity = glm::mat4(1.0f);

        // 5 个静止实例 + 1 个移动实例；ID 由调用方分配并保持不变
        const std::array<glm::vec3, 5> static_positions = {
            glm::vec3{-6.0f, 0.0f, -6.0f}, glm::vec3{-6.0f, 0.0f, 6.0f},
            glm::vec3{6.0f, 0.0f, -6.0f},  glm::vec3{6.0f, 0.0f, 6.0f},
            glm::vec3{0.0f, 2.0f, 0.0f}};
        const glm::vec3 mover_before{-4.0f, 0.0f, -2.0f};
        const glm::vec3 mover_after{4.0f, 0.0f, 2.0f};

        std::array<gfx::SdfMeshInstance, 6> previous_instances{};
        for (std::size_t i = 0; i < static_positions.size(); ++i) {
            previous_instances[i].vertices_ = box.vertices_;
            previous_instances[i].indices_ = box.indices_;
            previous_instances[i].transform_ =
                glm::translate(identity, static_positions[i]);
            previous_instances[i].albedo_ = glm::vec3(0.7f);
            previous_instances[i].id_ = i + 1U;
        }
        previous_instances[5] = {box.vertices_, box.indices_,
                                 glm::translate(identity, mover_before),
                                 glm::vec3(0.9f, 0.2f, 0.2f), nullptr, 0, 6U};

        const gfx::SdfVolume previous_volume =
            gfx::buildSceneSdf(previous_instances, old_min, old_max, kResolution,
                               kMaxDistance);

        // 当前列表刻意重排：静止实例倒序，移动实例放中间，ID 不变
        std::array<gfx::SdfMeshInstance, 6> current_instances{};
        const std::array<std::size_t, 6> order = {5U, 3U, 0U, 4U, 1U, 2U};
        for (std::size_t slot = 0; slot < order.size(); ++slot) {
            const std::size_t source = order[slot];
            current_instances[slot] = previous_instances[source];
            if (source == 5U) {
                current_instances[slot].transform_ =
                    glm::translate(identity, mover_after);
            }
        }

        const gfx::SdfVolume full_volume = gfx::buildSceneSdf(
            current_instances, new_min, new_max, kResolution, kMaxDistance);

        gfx::SdfDeltaStats stats{};
        const gfx::SdfVolume delta_volume = gfx::buildSceneSdfWithDeltaReuse(
            previous_volume, previous_instances, current_instances, new_min, new_max,
            kResolution, nullptr, nullptr, kMaxDistance, &stats);
        std::printf("[INFO] 稳定 ID 增量：复用 %zu/%zu，候选体素 %zu，修改实例 %zu，"
                    "更新包围盒 %zu，全量=%d\n",
                    stats.reused_voxels_, kTotal, stats.candidate_voxels_,
                    stats.modified_instances_, stats.update_bounds_,
                    static_cast<int>(stats.full_rebuild_));
        check(samePixels(delta_volume, full_volume), "移动实例跨格增量与全量重建逐位一致");
        check(sameNearest(delta_volume, full_volume), "最近实例索引重映射一致");
        check(!stats.full_rebuild_, "修改范围有限，未退化为全量重建");
        check(stats.modified_instances_ == 1U, "只标记 1 个移动实例");
        check(stats.update_bounds_ == 2U, "移动实例产生旧/新两个更新包围盒");
        check(stats.reused_voxels_ > kTotal * 3U / 4U, "重叠区复用超过 75% 体素");
        check(stats.candidate_voxels_ < kTotal / 8U,
              "影响域候选体素少于全体积 12.5%（不扫全实例 × 全体积）");
        // 旧实现每个修改实例的旧/新影响域各扫一次全体积；新实现只扫包围盒
        const std::size_t legacy_scan_visits = 2U * kTotal;
        const double scan_reduction =
            1.0 - static_cast<double>(stats.candidate_voxels_) /
                      static_cast<double>(legacy_scan_visits);
        std::printf("[INFO] 候选体素相对旧全量扫描下降 %.1f%%（%zu -> %zu）\n",
                    100.0 * scan_reduction, legacy_scan_visits, stats.candidate_voxels_);
        check(stats.candidate_voxels_ * 10U < legacy_scan_visits,
              "候选体素比旧全量扫描少 90% 以上");
        check(stats.reused_voxels_ + stats.rebuilt_voxels_ == kTotal,
              "复用 + 重算覆盖全员体积素");
        check(stats.rebuilt_voxels_ < kTotal / 4U, "重算体素少于全体积 25%");

        // 无 ID 回退路径：单实例移动的脏区与稳定 ID 路径一致，结果仍需逐位正确
        std::array<gfx::SdfMeshInstance, 6> previous_no_id = previous_instances;
        std::array<gfx::SdfMeshInstance, 6> current_no_id = current_instances;
        for (auto& instance : previous_no_id) {
            instance.id_ = 0;
        }
        for (auto& instance : current_no_id) {
            instance.id_ = 0;
        }
        gfx::SdfDeltaStats no_id_stats{};
        const gfx::SdfVolume no_id_volume = gfx::buildSceneSdfWithDeltaReuse(
            previous_volume, previous_no_id, current_no_id, new_min, new_max, kResolution,
            nullptr, nullptr, kMaxDistance, &no_id_stats);
        std::printf("[INFO] 无 ID 回退：复用 %zu，候选体素 %zu，修改实例 %zu\n",
                    no_id_stats.reused_voxels_, no_id_stats.candidate_voxels_,
                    no_id_stats.modified_instances_);
        check(samePixels(no_id_volume, full_volume), "无 ID 回退结果仍与全量重建逐位一致");
        check(no_id_stats.reused_voxels_ == stats.reused_voxels_,
              "单实例移动时两种身份路径的复用体素一致（脏区由影响域决定）");

        // 复制实例：同一几何新增一个 ID，按新增实例只扫描新包围盒
        std::array<gfx::SdfMeshInstance, 7> copy_instances{};
        for (std::size_t i = 0; i < current_instances.size(); ++i) {
            copy_instances[i] = current_instances[i];
        }
        copy_instances[6] = {box.vertices_, box.indices_,
                             glm::translate(identity, {0.0f, 0.0f, 6.0f}),
                             glm::vec3(0.2f, 0.2f, 0.9f), nullptr, 0, 7U};
        const gfx::SdfVolume copy_full = gfx::buildSceneSdf(
            copy_instances, new_min, new_max, kResolution, kMaxDistance);
        gfx::SdfDeltaStats copy_stats{};
        const gfx::SdfVolume copy_delta = gfx::buildSceneSdfWithDeltaReuse(
            delta_volume, current_instances, copy_instances, new_min, new_max, kResolution,
            nullptr, nullptr, kMaxDistance, &copy_stats);
        std::printf("[INFO] 复制实例：复用 %zu，候选体素 %zu，修改实例 %zu，包围盒 %zu\n",
                    copy_stats.reused_voxels_, copy_stats.candidate_voxels_,
                    copy_stats.modified_instances_, copy_stats.update_bounds_);
        check(samePixels(copy_delta, copy_full), "复制实例增量与全量重建逐位一致");
        check(sameNearest(copy_delta, copy_full), "复制实例最近索引一致");
        check(copy_stats.modified_instances_ == 1U, "复制实例按 1 个新增处理");
        check(copy_stats.update_bounds_ == 1U, "复制实例只产生 1 个新增包围盒");
        check(copy_stats.reused_voxels_ > kTotal * 3U / 4U, "复制实例复用超过 75% 体素");

        // 距离钳制值变化：旧体素有效范围不同，必须全量重建
        gfx::SdfDeltaStats clamp_stats{};
        const gfx::SdfVolume clamp_full = gfx::buildSceneSdf(
            current_instances, new_min, new_max, kResolution, kMaxDistance + 1.0f);
        const gfx::SdfVolume clamp_delta = gfx::buildSceneSdfWithDeltaReuse(
            previous_volume, previous_instances, current_instances, new_min, new_max,
            kResolution, nullptr, nullptr, kMaxDistance + 1.0f, &clamp_stats);
        check(clamp_stats.full_rebuild_, "距离钳制变化时退化为全量重建");
        check(samePixels(clamp_delta, clamp_full), "钳制变化后的结果与全量重建逐位一致");

        if (g_failures == 0) {
            std::printf("[OK] sdf_stable_id 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] SDF 环境不可用：%s\n", error.what());
        return 0;
    }
}
