// 网格 SDF 体素化（Lumen 场景表示）：CPU 生成无符号距离场 3D 纹理数据。
// 职责：
//   - 在给定世界包围盒内按分辨率逐体素求到网格表面的最近距离
//   - 同时记录表面反照率（R 通道 = 距离，GBA = albedo），供 fragment 软光追反弹使用
// 设计：
//   - 无符号距离（表面外为正；内部也为正），AO/GI 步进足够
//   - 三角形 AABB 剪枝：体素到三角形包围盒距离超过当前最近距离时跳过
// 线程安全：纯函数，无状态。
// 依赖：gfx::Vertex（位置）、标准库。

#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "ow/gfx/mesh.hpp"

namespace ow::gfx {

// SDF 体素数据：RGBA float，R = 世界空间无符号距离，GBA = 表面反照率
struct SdfVolume {
    std::uint32_t resolution_ = 0;
    glm::vec3 bounds_min_{0.0f};
    glm::vec3 bounds_max_{0.0f};
    std::vector<float> pixels_;  // resolution^3 * 4
};

// 网格 → SDF（resolution >= 2；三角形索引必须有效）。
// albedo 为记录到 GBA 的表面颜色（单色近似；后续可按三角形分色）。
[[nodiscard]] SdfVolume buildMeshSdf(std::span<const Vertex> vertices,
                                     std::span<const std::uint32_t> indices,
                                     const glm::vec3& bounds_min,
                                     const glm::vec3& bounds_max,
                                     std::uint32_t resolution,
                                     const glm::vec3& albedo = glm::vec3(0.8f));

// 场景 SDF 的单网格实例（顶点/索引 + 世界变换 + 反照率）
struct SdfMeshInstance {
    std::span<const Vertex> vertices_{};
    std::span<const std::uint32_t> indices_{};
    glm::mat4 transform_{1.0f};
    glm::vec3 albedo_{0.8f};
};

// 多网格合并 SDF：逐体素取所有实例表面的最近距离；
// GBA 记录最近实例的 albedo，供 GI 反弹按表面颜色着色。
[[nodiscard]] SdfVolume buildSceneSdf(std::span<const SdfMeshInstance> instances,
                                      const glm::vec3& bounds_min,
                                      const glm::vec3& bounds_max,
                                      std::uint32_t resolution);

} // namespace ow::gfx
