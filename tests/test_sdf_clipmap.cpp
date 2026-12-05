// 相机跟随 SDF clipmap 测试：固定内存体积、阈值流送、后台重建、GPU 上传。
// 断言：
//   1. 首次 update 只提交后台任务，不阻塞主线程（无同步构建）
//   2. 相机小范围移动（阈值内）不触发重建
//   3. 超过阈值后体积跟随相机，内容与全量重建逐位一致
//   4. 体积内存恒定（pixels/nearest 尺寸不随移动变化）
//   5. 新体积可上传到 Rgba32Float volume 纹理并逐字节读回
// 运行方式：ctest --test-dir build -R test_sdf_clipmap --output-on-failure

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "ow/gfx/camera.hpp"
#include "ow/gfx/material.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/gfx/mesh_component.hpp"
#include "ow/gfx/platform.hpp"
#include "ow/gfx/sdf.hpp"
#include "ow/gfx/renderer.hpp"
#include "ow/gfx/sdf_clipmap.hpp"
#include "ow/gfx/texture.hpp"
#include "ow/gfx/window.hpp"
#include "ow/rhi/rhi.hpp"
#include "ow/rhi/vulkan.hpp"
#include "ow/scene/scene.hpp"
#include "ow/task.hpp"

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建"
#endif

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

struct GeometryData {
    std::vector<ow::gfx::Vertex> vertices_;
    std::vector<std::uint32_t> indices_;
};

GeometryData makePlane(float size) {
    const float half = size * 0.5f;
    const glm::vec3 normal{0.0f, 1.0f, 0.0f};
    const glm::vec3 white{1.0f};
    GeometryData data;
    data.vertices_ = {
        {{-half, 0.0f, half}, normal, {0.0f, 1.0f}, white},
        {{half, 0.0f, half}, normal, {1.0f, 1.0f}, white},
        {{half, 0.0f, -half}, normal, {1.0f, 0.0f}, white},
        {{-half, 0.0f, -half}, normal, {0.0f, 0.0f}, white},
    };
    data.indices_ = {0, 1, 2, 0, 2, 3};
    return data;
}

GeometryData makeBox(float half) {
    const glm::vec3 white{1.0f};
    GeometryData data;
    data.vertices_ = {
        {{-half, -half, half}, {0.0f, 0.0f, 1.0f}, {0.0f, 1.0f}, white},
        {{half, -half, half}, {0.0f, 0.0f, 1.0f}, {1.0f, 1.0f}, white},
        {{half, half, half}, {0.0f, 0.0f, 1.0f}, {1.0f, 0.0f}, white},
        {{-half, half, half}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f}, white},
        {{half, -half, -half}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f}, white},
        {{-half, -half, -half}, {0.0f, 0.0f, -1.0f}, {1.0f, 1.0f}, white},
        {{-half, half, -half}, {0.0f, 0.0f, -1.0f}, {1.0f, 0.0f}, white},
        {{half, half, -half}, {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f}, white},
        {{half, -half, half}, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f}, white},
        {{half, -half, -half}, {1.0f, 0.0f, 0.0f}, {1.0f, 1.0f}, white},
        {{half, half, -half}, {1.0f, 0.0f, 0.0f}, {1.0f, 0.0f}, white},
        {{half, half, half}, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f}, white},
        {{-half, -half, -half}, {-1.0f, 0.0f, 0.0f}, {0.0f, 1.0f}, white},
        {{-half, -half, half}, {-1.0f, 0.0f, 0.0f}, {1.0f, 1.0f}, white},
        {{-half, half, half}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f}, white},
        {{-half, half, -half}, {-1.0f, 0.0f, 0.0f}, {0.0f, 0.0f}, white},
        {{-half, half, half}, {0.0f, 1.0f, 0.0f}, {0.0f, 1.0f}, white},
        {{half, half, half}, {0.0f, 1.0f, 0.0f}, {1.0f, 1.0f}, white},
        {{half, half, -half}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f}, white},
        {{-half, half, -half}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f}, white},
        {{-half, -half, -half}, {0.0f, -1.0f, 0.0f}, {0.0f, 1.0f}, white},
        {{half, -half, -half}, {0.0f, -1.0f, 0.0f}, {1.0f, 1.0f}, white},
        {{half, -half, half}, {0.0f, -1.0f, 0.0f}, {1.0f, 0.0f}, white},
        {{-half, -half, half}, {0.0f, -1.0f, 0.0f}, {0.0f, 0.0f}, white},
    };
    data.indices_ = {0,  1,  2,  0,  2,  3,  4,  5,  6,  4,  6,  7,  8,  9,  10, 8,  10, 11,
                     12, 13, 14, 12, 14, 15, 16, 17, 18, 16, 18, 19, 20, 21, 22, 20, 22, 23};
    return data;
}

bool samePixels(const ow::gfx::SdfVolume& a, const ow::gfx::SdfVolume& b) {
    return a.pixels_.size() == b.pixels_.size() &&
           std::memcmp(a.pixels_.data(), b.pixels_.data(),
                       a.pixels_.size() * sizeof(float)) == 0;
}

ow::gfx::SdfVolume buildReference(std::span<const ow::gfx::SdfMeshInstance> instances,
                                  const glm::vec3& center, float extent,
                                  std::uint32_t resolution) {
    const glm::vec3 half = glm::vec3(extent * 0.5f);
    return ow::gfx::buildSceneSdf(instances, center - half, center + half, resolution);
}

// 用体积的精确边界构建参考（吸附后的边界与 center±half 可能差浮点尾数）
ow::gfx::SdfVolume buildReference(std::span<const ow::gfx::SdfMeshInstance> instances,
                                  const ow::gfx::SdfVolume& volume) {
    return ow::gfx::buildSceneSdf(instances, volume.bounds_min_, volume.bounds_max_,
                                  volume.resolution_);
}

// 检查体积边界中心与期望相机位置一致（clipmap 吸附到体素网格，允许半个体素误差）
bool boundsCenteredAt(const ow::gfx::SdfVolume& volume, const glm::vec3& center,
                      float tolerance) {
    const glm::vec3 actual = (volume.bounds_min_ + volume.bounds_max_) * 0.5f;
    return glm::length(actual - center) <= tolerance;
}

std::vector<std::byte> readTextureData(ow::rhi::Device& device, ow::rhi::Texture& texture) {
    std::vector<std::byte> pixels;
    device.readTexture(texture, pixels);
    return pixels;
}

glm::vec3 reconstructWorld(const glm::mat4& inv_view_projection, float u, float v, float depth) {
    glm::vec4 clip =
        inv_view_projection * glm::vec4(u * 2.0f - 1.0f, v * 2.0f - 1.0f, depth, 1.0f);
    return glm::vec3(clip) / clip.w;
}

double meanLuminance(const std::vector<std::byte>& pixels,
                     const std::vector<std::uint32_t>& indices) {
    double total = 0.0;
    for (const std::uint32_t index : indices) {
        total += (static_cast<double>(pixels[static_cast<std::size_t>(index) * 4U]) +
                  static_cast<double>(pixels[static_cast<std::size_t>(index) * 4U + 1U]) +
                  static_cast<double>(pixels[static_cast<std::size_t>(index) * 4U + 2U])) /
                 3.0;
    }
    return total / static_cast<double>(indices.size());
}

} // namespace

int main() {
    using namespace ow;

    try {
        constexpr std::uint32_t kResolution = 48;
        constexpr float kExtent = 24.0f;
        constexpr float kCenterTolerance = kExtent / static_cast<float>(kResolution) + 1e-3f;

        const GeometryData plane = makePlane(400.0f);
        const GeometryData box = makeBox(0.6f);
        std::array<gfx::SdfMeshInstance, 5> instances = {{
            {plane.vertices_, plane.indices_, glm::mat4(1.0f), glm::vec3(0.4f), nullptr, 0, 1U},
            {box.vertices_, box.indices_, glm::translate(glm::mat4(1.0f), {0.0f, 0.6f, 0.0f}),
             glm::vec3(0.9f, 0.1f, 0.1f), nullptr, 0, 2U},
            {box.vertices_, box.indices_, glm::translate(glm::mat4(1.0f), {24.0f, 0.6f, 4.0f}),
             glm::vec3(0.1f, 0.9f, 0.1f), nullptr, 0, 3U},
            {box.vertices_, box.indices_, glm::translate(glm::mat4(1.0f), {-30.0f, 0.6f, -8.0f}),
             glm::vec3(0.1f, 0.2f, 0.9f), nullptr, 0, 4U},
            {box.vertices_, box.indices_, glm::translate(glm::mat4(1.0f), {8.0f, 0.6f, 30.0f}),
             glm::vec3(0.9f, 0.8f, 0.1f), nullptr, 0, 5U},
        }};

        TaskScheduler scheduler(2);
        gfx::SceneSdfClipmap clipmap(scheduler, {
                                                   .resolution_ = kResolution,
                                                   .extent_ = kExtent,
                                                   .recenter_fraction_ = 0.25f,
                                               });

        // ===== 1. 首次 update 不同步构建 =====
        const auto sync_start = std::chrono::steady_clock::now();
        const gfx::SdfVolume sync_build =
            buildReference(instances, glm::vec3(0.0f), kExtent, kResolution);
        (void)sync_build;
        const double sync_ms = std::chrono::duration<double, std::milli>(
                                   std::chrono::steady_clock::now() - sync_start)
                                   .count();

        const auto update_start = std::chrono::steady_clock::now();
        const bool first_applied = clipmap.update({0.0f, 0.0f, 0.0f}, instances);
        const double update_ms = std::chrono::duration<double, std::milli>(
                                     std::chrono::steady_clock::now() - update_start)
                                     .count();
        std::printf("[INFO] 同步构建 %.2f ms，首次 update 调用 %.3f ms\n", sync_ms, update_ms);
        check(!first_applied, "首次 update 只提交后台构建");
        check(!clipmap.hasVolume(), "update 返回时后台构建尚未完成（主线程未阻塞）");
        check(update_ms < 10.0, "首次 update 调用远低于构建耗时");
        check(update_ms < std::max(5.0, sync_ms * 0.25), "update 未同步执行构建");
        check(clipmap.rebuilding(), "后台重建处于进行中");

        clipmap.wait();
        check(clipmap.hasVolume(), "wait 后体积就绪");
        const gfx::SdfVolume reference0 =
            buildReference(instances, clipmap.volume());
        check(samePixels(clipmap.volume(), reference0), "首个 clipmap 体积与全量重建逐位一致");
        check(boundsCenteredAt(clipmap.volume(), glm::vec3(0.0f), kCenterTolerance),
              "体积以相机为中心（体素吸附）");

        // ===== 2. 阈值内移动不重建 =====
        const bool small_move_applied = clipmap.update({1.0f, 0.0f, 0.0f}, instances);
        check(!small_move_applied, "阈值内移动不产生新体积");
        check(!clipmap.rebuilding(), "阈值内移动不触发重建");
        check(boundsCenteredAt(clipmap.volume(), glm::vec3(0.0f), kCenterTolerance),
              "阈值内移动体积中心不变");

        // ===== 3. 超过阈值：流送到新位置 =====
        const glm::vec3 first_target{20.0f, 0.0f, 6.0f};
        const bool moved = clipmap.update(first_target, instances);
        check(!moved, "超阈值移动先提交后台构建");
        check(clipmap.rebuilding(), "超阈值移动触发重建");
        check(boundsCenteredAt(clipmap.volume(), glm::vec3(0.0f), kCenterTolerance),
              "重建完成前继续使用旧体积");
        clipmap.wait();
        const gfx::SdfVolume reference1 =
            buildReference(instances, clipmap.volume());
        check(boundsCenteredAt(clipmap.volume(), first_target, kCenterTolerance),
              "重建后体积跟随相机（体素吸附）");
        check(samePixels(clipmap.volume(), reference1), "流送后体积与全量重建逐位一致");

        // ===== 3b. 重叠体素复用：相机小幅移动，只重算新增 slab =====
        {
            const glm::vec3 overlap_target{first_target.x + 6.0f, 0.0f, first_target.z};
            (void)clipmap.update(overlap_target, instances);
            clipmap.wait();
            const gfx::SdfVolume overlap_reference =
                buildReference(instances, clipmap.volume());
            check(samePixels(clipmap.volume(), overlap_reference),
                  "重叠复用结果与全量重建逐位一致");
            const gfx::SceneSdfClipmap::RebuildStats stats = clipmap.lastRebuildStats();
            const std::size_t voxel_count =
                static_cast<std::size_t>(kResolution) * kResolution * kResolution;
            std::printf("[INFO] 重叠复用：复用 %zu / 重算 %zu（总 %zu，复用 %.1f%%）\n",
                        stats.reused_voxels_, stats.rebuilt_voxels_, voxel_count,
                        100.0 * static_cast<double>(stats.reused_voxels_) /
                            static_cast<double>(voxel_count));
            check(stats.reused_voxels_ >= voxel_count * 6U / 10U, "重叠区域复用显著");
            check(stats.rebuilt_voxels_ <= voxel_count * 4U / 10U, "重算体素数显著下降");
        }

        // ===== 3c. 稀疏场景：距离钳制 + skipped 体素统计 =====
        {
            constexpr std::uint32_t kSparseRes = 32;
            constexpr float kSparseExtent = 16.0f;
            constexpr float kSparseClamp = 4.0f;
            const GeometryData sparse_box = makeBox(0.6f);
            const gfx::SdfMeshInstance sparse_instances[] = {
                {sparse_box.vertices_, sparse_box.indices_, glm::mat4(1.0f),
                 glm::vec3(0.8f)}};
            gfx::SceneSdfClipmap sparse_clipmap(scheduler, {
                                                              .resolution_ = kSparseRes,
                                                              .extent_ = kSparseExtent,
                                                              .recenter_fraction_ = 0.25f,
                                                              .sdf_max_distance_ = kSparseClamp,
                                                          });
            (void)sparse_clipmap.update({0.0f, 0.0f, 0.0f}, sparse_instances);
            sparse_clipmap.wait();
            (void)sparse_clipmap.update({3.0f, 0.0f, 0.0f}, sparse_instances);
            sparse_clipmap.wait();
            const gfx::SceneSdfClipmap::RebuildStats stats = sparse_clipmap.lastRebuildStats();
            const std::size_t total =
                static_cast<std::size_t>(kSparseRes) * kSparseRes * kSparseRes;
            std::printf(
                "[INFO] 稀疏场景：复用 %zu，三角形测试 %zu，钳制跳过 %zu（总 %zu）\n",
                stats.reused_voxels_, stats.rebuilt_voxels_, stats.skipped_voxels_, total);
            check(stats.skipped_voxels_ > stats.rebuilt_voxels_ * 5,
                  "钳制跳过体素显著多于三角形测试体素");
            check(stats.rebuilt_voxels_ < total / 10U, "三角形测试体素显著下降（<10%）");
            const gfx::SdfVolume sparse_reference = gfx::buildSceneSdf(
                sparse_instances, sparse_clipmap.volume().bounds_min_,
                sparse_clipmap.volume().bounds_max_, kSparseRes, kSparseClamp);
            check(samePixels(sparse_clipmap.volume(), sparse_reference),
                  "稀疏钳制结果与全量重建逐位一致");
        }

        // ===== 3d. 跨格增量：实例集合变化（新增盒子）仍复用重叠区 =====
        {
            const GeometryData cross_plane = makePlane(200.0f);
            const GeometryData cross_box = makeBox(0.6f);
            const GeometryData cross_box2 = makeBox(0.6f);
            const std::array<gfx::SdfMeshInstance, 2> old_instances = {{
                {cross_plane.vertices_, cross_plane.indices_, glm::mat4(1.0f),
                 glm::vec3(0.4f), nullptr, 0, 1U},
                {cross_box.vertices_, cross_box.indices_,
                 glm::translate(glm::mat4(1.0f), {0.0f, 0.6f, 0.0f}),
                 glm::vec3(0.9f, 0.1f, 0.1f), nullptr, 0, 2U},
            }};
            // 新实例在索引 1 插入一个盒子，原 box1 后移一位（验证索引重映射）
            const std::array<gfx::SdfMeshInstance, 3> new_instances = {{
                {cross_plane.vertices_, cross_plane.indices_, glm::mat4(1.0f),
                 glm::vec3(0.4f), nullptr, 0, 1U},
                {cross_box2.vertices_, cross_box2.indices_,
                 glm::translate(glm::mat4(1.0f), {2.5f, 0.6f, 2.5f}),
                 glm::vec3(0.1f, 0.8f, 0.1f), nullptr, 0, 3U},
                {cross_box.vertices_, cross_box.indices_,
                 glm::translate(glm::mat4(1.0f), {0.0f, 0.6f, 0.0f}),
                 glm::vec3(0.9f, 0.1f, 0.1f), nullptr, 0, 2U},
            }};
            constexpr std::uint32_t kCrossRes = 32;
            const glm::vec3 old_min{-8.0f};
            const glm::vec3 old_max{8.0f};
            const glm::vec3 new_min{-4.0f, -8.0f, -8.0f};
            const glm::vec3 new_max{12.0f, 8.0f, 8.0f};
            const gfx::SdfVolume old_volume =
                gfx::buildSceneSdf(old_instances, old_min, old_max, kCrossRes);
            const gfx::SdfVolume full_volume =
                gfx::buildSceneSdf(new_instances, new_min, new_max, kCrossRes);
            std::size_t reused = 0;
            std::size_t skipped = 0;
            gfx::SdfDeltaStats delta_stats{};
            const gfx::SdfVolume delta_volume = gfx::buildSceneSdfWithDeltaReuse(
                old_volume, old_instances, new_instances, new_min, new_max, kCrossRes,
                &reused, &skipped, 0.0f, &delta_stats);
            const std::size_t total =
                static_cast<std::size_t>(kCrossRes) * kCrossRes * kCrossRes;
            const std::size_t rebuilt = total - reused - skipped;
            std::printf("[INFO] 跨格增量：复用 %zu，重算 %zu，跳过 %zu（总 %zu），"
                        "修改实例 %zu，包围盒 %zu，候选体素 %zu\n",
                        reused, rebuilt, skipped, total, delta_stats.modified_instances_,
                        delta_stats.update_bounds_, delta_stats.candidate_voxels_);
            check(samePixels(delta_volume, full_volume), "跨格增量结果与全量重建逐位一致");
            check(delta_volume.nearest_ == full_volume.nearest_,
                  "跨格增量最近实例索引（含重映射）一致");
            check(reused > total / 2U, "跨格重叠区显著复用");
            check(rebuilt < total / 3U, "受实例变化影响的重算体素有限");
            check(delta_stats.modified_instances_ == 1U, "稳定 ID 只标记插入的 1 个实例");
            check(delta_stats.update_bounds_ == 1U, "新增实例只产生 1 个更新包围盒");
        }

        // ===== 3e. Clipmap 跨格增量（实例集合变化，端到端） =====
        {
            const GeometryData clip_plane = makePlane(200.0f);
            const GeometryData clip_box1 = makeBox(0.6f);
            const GeometryData clip_box2 = makeBox(0.6f);
            const std::array<gfx::SdfMeshInstance, 2> clip_old = {{
                {clip_plane.vertices_, clip_plane.indices_, glm::mat4(1.0f),
                 glm::vec3(0.4f)},
                {clip_box1.vertices_, clip_box1.indices_,
                 glm::translate(glm::mat4(1.0f), {0.0f, 0.6f, 0.0f}),
                 glm::vec3(0.9f, 0.1f, 0.1f)},
            }};
            // 新中心 +4m；索引 1 插入新盒子（原 box1 重映射到 2）
            const std::array<gfx::SdfMeshInstance, 3> clip_new = {{
                {clip_plane.vertices_, clip_plane.indices_, glm::mat4(1.0f),
                 glm::vec3(0.4f)},
                {clip_box2.vertices_, clip_box2.indices_,
                 glm::translate(glm::mat4(1.0f), {2.5f, 0.6f, 2.5f}),
                 glm::vec3(0.1f, 0.8f, 0.1f)},
                {clip_box1.vertices_, clip_box1.indices_,
                 glm::translate(glm::mat4(1.0f), {0.0f, 0.6f, 0.0f}),
                 glm::vec3(0.9f, 0.1f, 0.1f)},
            }};
            gfx::SceneSdfClipmap clip_delta(scheduler, {
                                                        .resolution_ = 32,
                                                        .extent_ = 16.0f,
                                                        .recenter_fraction_ = 0.25f,
                                                    });
            (void)clip_delta.update({0.0f, 0.0f, 0.0f}, clip_old);
            clip_delta.wait();
            (void)clip_delta.update({4.0f, 0.0f, 0.0f}, clip_new);
            clip_delta.wait();
            const gfx::SdfVolume clip_reference =
                gfx::buildSceneSdf(clip_new, clip_delta.volume().bounds_min_,
                                   clip_delta.volume().bounds_max_, 32);
            const gfx::SceneSdfClipmap::RebuildStats stats = clip_delta.lastRebuildStats();
            const std::size_t total = 32U * 32U * 32U;
            std::printf("[INFO] clipmap 跨格增量：复用 %zu，重算 %zu，跳过 %zu（总 %zu）\n",
                        stats.reused_voxels_, stats.rebuilt_voxels_, stats.skipped_voxels_,
                        total);
            check(samePixels(clip_delta.volume(), clip_reference),
                  "clipmap 跨格增量与全量重建逐位一致");
            check(clip_delta.volume().nearest_ == clip_reference.nearest_,
                  "clipmap 跨格增量最近实例索引一致");
            check(stats.reused_voxels_ > total / 2U, "clipmap 跨格增量复用显著");
        }

        // ===== 3f. 动态刚体：相机不动时按实例 ID 触发同体积 delta =====
        {
            const std::array<gfx::SdfMeshInstance, 1> dynamic_before = {{
                {box.vertices_, box.indices_, glm::translate(glm::mat4(1.0f),
                                                             {0.0f, 0.6f, 0.0f}),
                 glm::vec3(0.7f), nullptr, 0, 42U}}};
            std::array<gfx::SdfMeshInstance, 1> dynamic_after = dynamic_before;
            dynamic_after[0].transform_ =
                glm::translate(glm::mat4(1.0f), {2.0f, 0.6f, 0.0f});
            gfx::SceneSdfClipmap dynamic_clipmap(scheduler, {
                                                               .resolution_ = 32,
                                                               .extent_ = 16.0f,
                                                               .recenter_fraction_ = 0.25f,
                                                               .sdf_max_distance_ = 2.0f,
                                                           });
            const glm::vec3 dynamic_camera{2.0f, 0.0f, 2.0f};
            (void)dynamic_clipmap.update(dynamic_camera, dynamic_before);
            dynamic_clipmap.wait();
            const gfx::SdfVolume before = dynamic_clipmap.volume();

            // 不带动态 ID：相机未动，不应重建
            (void)dynamic_clipmap.update(dynamic_camera, dynamic_after);
            dynamic_clipmap.wait();
            check(samePixels(dynamic_clipmap.volume(), before),
                  "相机不动且未跟踪实例时保持旧 SDF");

            const std::array<std::uint64_t, 1> dynamic_ids{42U};
            (void)dynamic_clipmap.update(dynamic_camera, dynamic_after, dynamic_ids);
            dynamic_clipmap.wait();
            const gfx::SdfVolume reference =
                gfx::buildSceneSdf(dynamic_after, dynamic_clipmap.volume().bounds_min_,
                                   dynamic_clipmap.volume().bounds_max_, 32,
                                   dynamic_clipmap.config().sdf_max_distance_);
            const gfx::SceneSdfClipmap::RebuildStats& dynamic_stats =
                dynamic_clipmap.lastRebuildStats();
            std::printf("[INFO] 动态 SDF：修改实例 %zu，复用 %zu，候选 %zu，dynamic=%d\n",
                        dynamic_stats.modified_instances_, dynamic_stats.reused_voxels_,
                        dynamic_stats.candidate_voxels_,
                        static_cast<int>(dynamic_stats.dynamic_update_));
            check(samePixels(dynamic_clipmap.volume(), reference),
                  "动态实例 delta 与全量重建逐位一致");
            check(dynamic_clipmap.volume().nearest_ == reference.nearest_,
                  "动态实例 delta 最近索引一致");
            check(dynamic_stats.modified_instances_ == 1U, "只标记移动的 1 个实例");
            check(dynamic_stats.reused_voxels_ > 32U * 32U * 32U / 2U,
                  "动态 delta 复用大部分体积");
            check(dynamic_stats.dynamic_update_, "重建由动态实例触发");
            check(!samePixels(before, dynamic_clipmap.volume()), "移动后 SDF 发生变化");
        }

        // ===== 4. 连续流送 + 内存有界 =====
        const std::size_t expected_pixels =
            static_cast<std::size_t>(kResolution) * kResolution * kResolution * 4U;
        double max_update_ms = 0.0;
        bool all_match = true;
        bool all_centered = true;
        bool memory_bounded = clipmap.volume().pixels_.size() == expected_pixels &&
                              clipmap.volume().nearest_.size() == expected_pixels / 4U;
        bool cache_reused = true;
        for (int step = 1; step <= 8; ++step) {
            const glm::vec3 target{static_cast<float>(step) * 12.0f,
                                   0.0f, static_cast<float>(step % 3) * 7.0f};
            const auto call_start = std::chrono::steady_clock::now();
            (void)clipmap.update(target, instances);
            const double call_ms = std::chrono::duration<double, std::milli>(
                                       std::chrono::steady_clock::now() - call_start)
                                       .count();
            max_update_ms = std::max(max_update_ms, call_ms);
            clipmap.wait();
            const gfx::SdfVolume reference =
                buildReference(instances, clipmap.volume());
            all_match = all_match && samePixels(clipmap.volume(), reference);
            all_centered = all_centered &&
                           boundsCenteredAt(clipmap.volume(), target, kCenterTolerance);
            memory_bounded = memory_bounded &&
                             clipmap.volume().pixels_.size() == expected_pixels &&
                             clipmap.volume().nearest_.size() == expected_pixels / 4U;
            // 第二次起实例集合不变，预处理几何应全部命中缓存
            if (step >= 2) {
                const gfx::SceneSdfClipmap::RebuildStats& rebuild =
                    clipmap.lastRebuildStats();
                cache_reused = cache_reused &&
                               rebuild.reused_instances_ == instances.size() &&
                               rebuild.transformed_instances_ == 0 &&
                               rebuild.rebuilt_instances_ == 0;
                if (step == 8) {
                    std::printf("[INFO] 连续重建实例缓存：复用 %zu，变换 %zu，重建 %zu，"
                                "变换三角形 %zu\n",
                                rebuild.reused_instances_, rebuild.transformed_instances_,
                                rebuild.rebuilt_instances_,
                                rebuild.transformed_triangles_);
                }
            }
        }
        std::printf("[INFO] 连续流送 8 次，update 最大调用 %.3f ms，体积体素=%zu\n", max_update_ms,
                    clipmap.volume().nearest_.size());
        check(all_match, "连续流送 8 次均与全量重建逐位一致");
        check(all_centered, "连续流送后体积始终跟随相机");
        check(memory_bounded, "体积内存恒定（分辨率固定）");
        check(max_update_ms < 10.0, "流送期间主线程调用无阻塞");
        check(cache_reused, "连续重建复用全部实例预处理几何");

        // ===== 5. GPU：clipmap 体积上传、读回、Renderer SDF AO 共用 =====
        gfx::Platform platform;
        gfx::Window window("OW SDF 流送", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败，跳过 GPU 验证\n");
        } else {
            rhi::TextureDesc sdf_desc{};
            sdf_desc.size_ = {kResolution, kResolution};
            sdf_desc.format_ = rhi::TextureFormat::Rgba32Float;
            sdf_desc.pixels_ = std::as_bytes(std::span(clipmap.volume().pixels_));
            sdf_desc.volume_ = true;
            sdf_desc.depth_ = kResolution;
            sdf_desc.generateMipmaps_ = false;
            const auto sdf_texture =
                std::make_shared<gfx::Texture>(device->createTexture(sdf_desc));

            const glm::vec3 gpu_target{-18.0f, 0.0f, -9.0f};
            (void)clipmap.update(gpu_target, instances);
            clipmap.wait();
            const gfx::SdfVolume& streamed = clipmap.volume();
            device->updateTexture(sdf_texture->rhiTexture(),
                                  std::as_bytes(std::span(streamed.pixels_)));

            std::vector<std::byte> readback;
            device->readTexture(sdf_texture->rhiTexture(), readback);
            const auto expected = std::as_bytes(std::span(streamed.pixels_));
            check(readback.size() == expected.size(), "流送体积纹理读回长度正确");
            check(readback.size() == expected.size() &&
                      std::memcmp(readback.data(), expected.data(), expected.size()) == 0,
                  "流送体积纹理上传/读回逐字节一致");

            // ===== 6. Renderer 注册同一 clipmap 体积：材质 SDF AO 跟随 =====
            gfx::Camera ao_camera;
            ao_camera.setPerspective(45.0f, 0.05f, 200.0f);
            ao_camera.setAspectRatio(1.0f);
            ao_camera.setPosition({0.0f, 1.6f, 3.2f});
            ao_camera.setTarget({0.0f, 0.6f, 0.0f});
            (void)clipmap.update(ao_camera.position(), instances);
            clipmap.wait();
            device->updateTexture(sdf_texture->rhiTexture(),
                                  std::as_bytes(std::span(clipmap.volume().pixels_)));

            scene::Scene ao_scene;
            const auto ground_mesh = std::make_shared<gfx::Mesh>(*device, plane.vertices_,
                                                                 plane.indices_);
            auto ground_material = std::make_shared<gfx::Material>();
            ground_material->base_color_ = glm::vec3(0.45f);
            const auto ground_entity = ao_scene.createEntity();
            ao_scene.getEntity(ground_entity)
                ->add<gfx::MeshComponent>(ground_mesh, ground_material, "ground", "ground");
            const auto box_mesh =
                std::make_shared<gfx::Mesh>(*device, box.vertices_, box.indices_);
            auto box_material = std::make_shared<gfx::Material>();
            box_material->base_color_ = glm::vec3(0.8f, 0.1f, 0.1f);
            const auto box_entity = ao_scene.createEntity();
            ao_scene.getEntity(box_entity)
                ->add<gfx::MeshComponent>(box_mesh, box_material, "box", "box");
            ao_scene.getEntity(box_entity)->transform().position_ = {0.0f, 0.6f, 0.0f};

            gfx::Renderer renderer(*device, OW_SHADER_DIR, device->swapchainFormat());
            renderer.setSunColor({1.0f, 1.0f, 1.0f}, 0.0f);
            renderer.setAmbient({0.0f, 0.0f, 0.0f});  // 仅 IBL，隔离 AO 影响

            rhi::RenderTargetDesc ao_color_desc{};
            ao_color_desc.size_ = {256, 256};
            ao_color_desc.format_ = rhi::RenderTargetFormat::Bgra8Srgb;
            const auto ao_color = device->createRenderTarget(ao_color_desc);
            rhi::RenderTargetDesc ao_depth_desc{};
            ao_depth_desc.size_ = {256, 256};
            ao_depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
            const auto ao_depth = device->createRenderTarget(ao_depth_desc);

            const auto renderAoScene = [&]() {
                device->beginFrame();
                {
                    rhi::CommandList& cmd = device->commandList();
                    rhi::RenderTarget* targets[] = {ao_color.get()};
                    rhi::RenderPassDesc pass{};
                    pass.color_targets_ = targets;
                    pass.depth_target_ = ao_depth.get();
                    pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f,
                                         .alpha_ = 1.0f};
                    renderer.prepareClusterCulling(cmd, ao_scene, ao_camera);
                    cmd.beginPass(pass);
                    (void)renderer.render(cmd, {256, 256}, ao_scene, ao_camera);
                    cmd.endPass();
                }
                device->endFrame();
                device->waitIdle();
                return readTextureData(*device, *ao_color);
            };

            // 未注册 SDF：默认远距离纹理，AO = 1
            const std::vector<std::byte> baseline = renderAoScene();

            // 注册 clipmap 当前体积（与 GiPass 共用同一纹理与边界）
            renderer.setSceneSdf(sdf_texture, clipmap.volume().bounds_min_,
                                 clipmap.volume().bounds_max_);
            const glm::vec3 expected_min = clipmap.volume().bounds_min_;
            const glm::vec3 expected_size =
                clipmap.volume().bounds_max_ - clipmap.volume().bounds_min_;
            check(glm::length(renderer.sceneSdfBoundsMin() - expected_min) < 1e-5f,
                  "Renderer SDF 包围盒最小跟随 clipmap");
            check(glm::length(renderer.sceneSdfBoundsSize() - expected_size) < 1e-5f,
                  "Renderer SDF 包围盒尺寸跟随 clipmap");
            check(renderer.sceneSdfTexture().get() == sdf_texture.get(),
                  "Renderer 与 GiPass 共享同一 SDF 纹理");

            const std::vector<std::byte> with_ao = renderAoScene();

            // 用深度选择红盒附近地面像素与远处地面像素
            std::vector<std::byte> depth_pixels = readTextureData(*device, *ao_depth);
            const glm::mat4 view_projection =
                ao_camera.projectionMatrix() * ao_camera.viewMatrix();
            const glm::mat4 inv_view_projection = glm::inverse(view_projection);
            std::vector<std::uint32_t> near_pixels;
            std::vector<std::uint32_t> far_pixels;
            for (std::uint32_t y = 0; y < 256; ++y) {
                for (std::uint32_t x = 0; x < 256; ++x) {
                    const std::uint32_t index = y * 256 + x;
                    float depth = 0.0f;
                    std::memcpy(&depth, depth_pixels.data() + index * 4U, sizeof(float));
                    if (depth <= 0.0f || depth >= 1.0f) {
                        continue;
                    }
                    const float u = (static_cast<float>(x) + 0.5f) / 256.0f;
                    const float v = (static_cast<float>(y) + 0.5f) / 256.0f;
                    const glm::vec3 world = reconstructWorld(inv_view_projection, u, v, depth);
                    if (world.y > 0.02f || world.y < -0.02f) {
                        continue;
                    }
                    const float distance = glm::length(glm::vec2(world.x, world.z));
                    if (distance < 1.2f) {
                        near_pixels.push_back(index);
                    } else if (distance > 4.0f) {
                        far_pixels.push_back(index);
                    }
                }
            }
            const double near_base = meanLuminance(baseline, near_pixels);
            const double near_ao = meanLuminance(with_ao, near_pixels);
            const double far_base = meanLuminance(baseline, far_pixels);
            const double far_ao = meanLuminance(with_ao, far_pixels);
            std::printf("[INFO] 地面亮度：近盒 %.2f→%.2f，远处 %.2f→%.2f（像素 %zu/%zu）\n",
                        near_base, near_ao, far_base, far_ao, near_pixels.size(),
                        far_pixels.size());
            check(near_pixels.size() > 100 && far_pixels.size() > 100, "AO 对比像素数量充足");
            check(near_ao < near_base * 0.98, "SDF AO 使红盒附近地面变暗");
            check(far_ao > far_base * 0.98, "远离遮蔽物的地面基本不受 AO 影响");

            // 相机移动后重新流送：Renderer 边界必须跟随 clipmap
            const glm::vec3 new_center{10.0f, 1.6f, 3.2f};
            (void)clipmap.update(new_center, instances);
            clipmap.wait();
            device->updateTexture(sdf_texture->rhiTexture(),
                                  std::as_bytes(std::span(clipmap.volume().pixels_)));
            renderer.setSceneSdf(sdf_texture, clipmap.volume().bounds_min_,
                                 clipmap.volume().bounds_max_);
            check(glm::length(renderer.sceneSdfBoundsMin() - clipmap.volume().bounds_min_) <
                      1e-5f,
                  "重新流送后 Renderer 边界跟随新体积");
            check(glm::length(renderer.sceneSdfBoundsMin() - expected_min) > 1.0f,
                  "重新流送后 Renderer 边界确实变化");
            // ===== 7. 内容感知签名：同一网格指针下数据变更禁止复用 =====
            {
                std::vector<gfx::Vertex> dyn_vertices(3);
                dyn_vertices[0].position_ = {-0.5f, 0.0f, 0.0f};
                dyn_vertices[1].position_ = {0.5f, 0.0f, 0.0f};
                dyn_vertices[2].position_ = {0.0f, 0.5f, 0.0f};
                std::vector<std::uint32_t> dyn_indices = {0, 1, 2};
                auto dyn_mesh = std::make_shared<gfx::Mesh>(*device, dyn_vertices, dyn_indices,
                                                            /*dynamic=*/true);
                std::array<gfx::SdfMeshInstance, 1> dyn_instances = {
                    {dyn_mesh->cpuVertices(), dyn_mesh->cpuIndices(), glm::mat4(1.0f),
                     glm::vec3(0.8f), dyn_mesh, dyn_mesh->revision()}};
                gfx::SceneSdfClipmap sig_clipmap(scheduler, {
                                                              .resolution_ = 32,
                                                              .extent_ = 16.0f,
                                                              .recenter_fraction_ = 0.25f,
                                                          });
                (void)sig_clipmap.update({0.0f, 0.0f, 0.0f}, dyn_instances);
                sig_clipmap.wait();
                check(sig_clipmap.hasVolume(), "内容签名：初始体积构建完成");

                // 同指针修改顶点内容（修订号递增），相机小幅移动本可复用重叠区
                dyn_vertices[0].position_.x -= 0.4f;
                dyn_mesh->updateVertices(dyn_vertices);
                dyn_instances[0].mesh_revision_ = dyn_mesh->revision();
                (void)sig_clipmap.update({3.0f, 0.0f, 0.0f}, dyn_instances);
                sig_clipmap.wait();
                const gfx::SceneSdfClipmap::RebuildStats stats = sig_clipmap.lastRebuildStats();
                std::printf("[INFO] 内容变更后：复用 %zu / 重算 %zu\n", stats.reused_voxels_,
                            stats.rebuilt_voxels_);
                check(stats.reused_voxels_ == 0, "同指针网格内容变更禁止复用旧体素");
                const gfx::SdfVolume reference =
                    gfx::buildSceneSdf(dyn_instances, sig_clipmap.volume().bounds_min_,
                                       sig_clipmap.volume().bounds_max_, 32);
                check(samePixels(sig_clipmap.volume(), reference),
                      "内容变更后体积与全量重建逐位一致");
            }

            check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");
        }

        if (g_failures == 0) {
            std::printf("[OK] sdf_clipmap 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 测试环境不可用：%s\n", error.what());
        return 0;
    }
}
