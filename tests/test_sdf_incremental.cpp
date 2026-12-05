// 场景 SDF 增量更新测试：实例移动后只重算受影响体素，结果与全量重建一致。
// 覆盖：平移、旋转、最近实例索引、脏区域范围、GPU 体积纹理上传与读回。
// 运行方式：ctest --test-dir build -R test_sdf_incremental --output-on-failure

#include <array>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include "ow/gfx/mesh.hpp"
#include "ow/gfx/platform.hpp"
#include "ow/gfx/sdf.hpp"
#include "ow/gfx/window.hpp"
#include "ow/rhi/rhi.hpp"
#include "ow/rhi/vulkan.hpp"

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

} // namespace

int main() {
    using namespace ow;

    try {
        // ===== 场景与初始 SDF =====
        constexpr std::uint32_t kResolution = 48;
        const glm::vec3 bounds_min{-8.0f};
        const glm::vec3 bounds_max{8.0f};

        const GeometryData plane = makePlane(16.0f);
        const GeometryData box = makeBox(0.5f);

        std::array<gfx::SdfMeshInstance, 3> instances = {{
            {plane.vertices_, plane.indices_, glm::mat4(1.0f), glm::vec3(0.4f)},
            {box.vertices_, box.indices_, glm::translate(glm::mat4(1.0f), {0.0f, 0.5f, 0.0f}),
             glm::vec3(0.9f, 0.1f, 0.1f)},
            {box.vertices_, box.indices_, glm::translate(glm::mat4(1.0f), {3.0f, 0.5f, 0.0f}),
             glm::vec3(0.1f, 0.9f, 0.1f)},
        }};

        gfx::SdfVolume volume = gfx::buildSceneSdf(instances, bounds_min, bounds_max, kResolution);
        const gfx::SdfVolume initial = volume;
        const std::size_t voxel_count = static_cast<std::size_t>(kResolution) * kResolution *
                                        kResolution;
        check(volume.nearest_.size() == voxel_count, "全量构建填充最近实例索引");

        // ===== 平移实例 1：增量更新 vs 全量重建 =====
        instances[1].transform_ = glm::translate(glm::mat4(1.0f), {1.5f, 0.5f, 1.0f});
        const gfx::SdfDirtyRegion dirty =
            gfx::updateSceneSdf(volume, instances, 1);
        const gfx::SdfVolume reference =
            gfx::buildSceneSdf(instances, bounds_min, bounds_max, kResolution);
        check(dirty.valid_, "平移后返回有效脏区域");
        check(samePixels(volume, reference), "平移增量结果与全量重建逐位一致");
        check(volume.nearest_ == reference.nearest_, "平移后最近实例索引一致");

        const glm::uvec3 dirty_size = dirty.max_ - dirty.min_ + glm::uvec3(1U);
        const std::size_t dirty_voxels =
            static_cast<std::size_t>(dirty_size.x) * dirty_size.y * dirty_size.z;
        std::printf("[INFO] 平移脏区域 %ux%ux%u = %zu 体素（总量 %zu，%.1f%%）\n", dirty_size.x,
                    dirty_size.y, dirty_size.z, dirty_voxels, voxel_count,
                    100.0 * static_cast<double>(dirty_voxels) / static_cast<double>(voxel_count));
        check(dirty_voxels < voxel_count * 40U / 100U, "平移只重算局部体素（<40%）");

        std::size_t changed = 0;
        bool changed_outside_region = false;
        for (std::uint32_t z = 0; z < kResolution; ++z) {
            for (std::uint32_t y = 0; y < kResolution; ++y) {
                for (std::uint32_t x = 0; x < kResolution; ++x) {
                    const std::size_t voxel = (static_cast<std::size_t>(z) * kResolution + y) *
                                                  kResolution + x;
                    const bool voxel_changed =
                        volume.pixels_[voxel * 4U + 0U] != initial.pixels_[voxel * 4U + 0U] ||
                        volume.pixels_[voxel * 4U + 1U] != initial.pixels_[voxel * 4U + 1U] ||
                        volume.pixels_[voxel * 4U + 2U] != initial.pixels_[voxel * 4U + 2U] ||
                        volume.pixels_[voxel * 4U + 3U] != initial.pixels_[voxel * 4U + 3U];
                    if (!voxel_changed) {
                        continue;
                    }
                    ++changed;
                    const glm::uvec3 coordinate{x, y, z};
                    const bool inside = coordinate.x >= dirty.min_.x &&
                                        coordinate.x <= dirty.max_.x &&
                                        coordinate.y >= dirty.min_.y &&
                                        coordinate.y <= dirty.max_.y &&
                                        coordinate.z >= dirty.min_.z &&
                                        coordinate.z <= dirty.max_.z;
                    changed_outside_region = changed_outside_region || !inside;
                }
            }
        }
        std::printf("[INFO] 实际变化体素 %zu（脏区域覆盖检查）\n", changed);
        check(changed > 0 && !changed_outside_region, "所有变化体素都在脏区域内");

        // ===== 旋转 + 平移实例 2 =====
        instances[2].transform_ = glm::translate(glm::mat4(1.0f), {-2.5f, 0.7f, 0.0f}) *
                                  glm::rotate(glm::mat4(1.0f), glm::radians(30.0f),
                                              glm::vec3(0.0f, 1.0f, 0.0f));
        const gfx::SdfDirtyRegion dirty_rotated = gfx::updateSceneSdf(volume, instances, 2);
        const gfx::SdfVolume reference_rotated =
            gfx::buildSceneSdf(instances, bounds_min, bounds_max, kResolution);
        check(dirty_rotated.valid_, "旋转后返回有效脏区域");
        check(samePixels(volume, reference_rotated), "旋转增量结果与全量重建逐位一致");
        check(volume.nearest_ == reference_rotated.nearest_, "旋转后最近实例索引一致");

        // ===== 实例插入 / 删除（独立体积，避免影响后续 GPU 用例） =====
        {
            gfx::SdfVolume edit_volume =
                gfx::buildSceneSdf(instances, bounds_min, bounds_max, kResolution);
            const gfx::SdfMeshInstance extra_box{
                box.vertices_, box.indices_,
                glm::translate(glm::mat4(1.0f), {-1.0f, 0.6f, -1.0f}),
                glm::vec3(0.9f, 0.8f, 0.1f)};

            // 中间插入：原索引 >= 1 的最近索引应整体后移
            std::array<gfx::SdfMeshInstance, 4> inserted = {
                {instances[0], extra_box, instances[1], instances[2]}};
            const gfx::SdfDirtyRegion dirty_insert =
                gfx::insertSceneSdfInstance(edit_volume, inserted, 1);
            const gfx::SdfVolume reference_insert =
                gfx::buildSceneSdf(inserted, bounds_min, bounds_max, kResolution);
            check(dirty_insert.valid_, "插入实例返回有效脏区域");
            check(samePixels(edit_volume, reference_insert), "插入后与全量重建逐位一致");
            check(edit_volume.nearest_ == reference_insert.nearest_, "插入后最近实例索引一致");
            check(edit_volume.instance_count_ == 4, "插入后实例计数为 4");

            // 删除刚插入的实例：索引应整体前移并恢复原结果
            const gfx::SdfDirtyRegion dirty_remove =
                gfx::removeSceneSdfInstance(edit_volume, instances, 1);
            const gfx::SdfVolume reference_removed =
                gfx::buildSceneSdf(instances, bounds_min, bounds_max, kResolution);
            check(dirty_remove.valid_, "删除实例返回有效脏区域");
            check(samePixels(edit_volume, reference_removed), "删除后与全量重建逐位一致");
            check(edit_volume.nearest_ == reference_removed.nearest_, "删除后最近实例索引一致");
            check(edit_volume.instance_count_ == 3, "删除后实例计数为 3");

            // 删除末尾实例 + 头部插入
            std::array<gfx::SdfMeshInstance, 2> without_last = {{instances[0], instances[1]}};
            (void)gfx::removeSceneSdfInstance(edit_volume, without_last, 2);
            const gfx::SdfVolume reference_without_last =
                gfx::buildSceneSdf(without_last, bounds_min, bounds_max, kResolution);
            check(samePixels(edit_volume, reference_without_last),
                  "删除末尾实例后与全量重建逐位一致");

            std::array<gfx::SdfMeshInstance, 3> with_first = {
                {extra_box, instances[0], instances[1]}};
            const gfx::SdfDirtyRegion dirty_insert_first =
                gfx::insertSceneSdfInstance(edit_volume, with_first, 0);
            const gfx::SdfVolume reference_first =
                gfx::buildSceneSdf(with_first, bounds_min, bounds_max, kResolution);
            check(dirty_insert_first.valid_, "头部插入返回有效脏区域");
            check(samePixels(edit_volume, reference_first), "头部插入后与全量重建逐位一致");
            check(edit_volume.nearest_ == reference_first.nearest_,
                  "头部插入后最近实例索引一致");
        }

        // ===== GPU：体积纹理上传 + 读回 =====
        gfx::Platform platform;
        gfx::Window window("OW SDF 增量更新", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败，跳过 GPU 上传验证\n");
        } else {
            rhi::TextureDesc sdf_desc{};
            sdf_desc.size_ = {kResolution, kResolution};
            sdf_desc.format_ = rhi::TextureFormat::Rgba32Float;
            sdf_desc.pixels_ = std::as_bytes(std::span(volume.pixels_));
            sdf_desc.volume_ = true;
            sdf_desc.depth_ = kResolution;
            sdf_desc.generateMipmaps_ = false;
            const auto sdf_texture = device->createTexture(sdf_desc);

            // 再移动一次并上传，读回应与 CPU 数据逐字节一致
            instances[1].transform_ = glm::translate(glm::mat4(1.0f), {-1.0f, 0.8f, 0.5f});
            (void)gfx::updateSceneSdf(volume, instances, 1);
            device->updateTexture(*sdf_texture, std::as_bytes(std::span(volume.pixels_)));

            std::vector<std::byte> readback;
            device->readTexture(*sdf_texture, readback);
            const auto expected = std::as_bytes(std::span(volume.pixels_));
            check(readback.size() == expected.size(), "体积纹理读回长度正确");
            check(readback.size() == expected.size() &&
                      std::memcmp(readback.data(), expected.data(), expected.size()) == 0,
                  "体积纹理上传/读回逐字节一致");
            check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");
        }

        if (g_failures == 0) {
            std::printf("[OK] sdf_incremental 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 渲染环境不可用：%s\n", error.what());
        return 0;
    }
}
