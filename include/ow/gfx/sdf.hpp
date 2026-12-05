// 网格 SDF 体素化（Lumen 场景表示）：CPU 生成无符号距离场 3D 纹理数据。
// 职责：
//   - 在给定世界包围盒内按分辨率逐体素求到网格表面的最近距离
//   - 记录最近实例的反照率（GBA）与索引，支持实例移动后的增量更新
// 设计：
//   - 无符号距离（表面外为正；内部也为正），AO/GI 步进足够
//   - 三角形 AABB 剪枝：体素到三角形包围盒距离超过当前最近距离时跳过
//   - 增量更新：只重算"旧最近实例为被移动实例"或"新包围盒可能更近"的体素
// 线程安全：纯函数/调用方独占 volume；无全局状态。
// 依赖：gfx::Vertex（位置）、标准库。

#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "ow/gfx/mesh.hpp"

namespace ow::scene {
class Scene;
}

namespace ow::gfx {

// SDF 体素数据：RGBA float，R = 世界空间无符号距离，GBA = 表面反照率
struct SdfVolume {
    std::uint32_t resolution_ = 0;
    glm::vec3 bounds_min_{0.0f};
    glm::vec3 bounds_max_{0.0f};
    std::vector<float> pixels_;  // resolution^3 * 4
    // 每体素最近实例索引（与 pixels_ 一一对应；0xFFFF = 无实例）。
    // buildSceneSdf 填充；buildMeshSdf 不填充（增量更新需要它）。
    std::vector<std::uint16_t> nearest_;
    // 构建时的实例数量（增量插入/删除用于校验列表长度）
    std::uint32_t instance_count_ = 0;
    // 构建时实际使用的距离钳制上限（体积对角线 = 未钳制）。
    // 增量更新据此确定旧/新影响域的扫描范围，并与新构建的钳制值比较。
    float field_limit_ = 0.0f;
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
    // 可选：CPU 几何持有者。场景收集器用它保证异步构建期间 spans 有效；
    // 手工构造的实例可留空（调用方保证数据存活）
    std::shared_ptr<const Mesh> mesh_holder_{};
    // 采集时的网格修订号快照（跨格/增量身份比较用；Mesh 共享时不能读实时值）
    std::uint64_t mesh_revision_ = 0;
    // 调用方提供的稳定实例 ID（0 = 未提供，回退到指针/内容身份）。
    // 实例移动/列表重建时 ID 不变，delta 可复用未受影响的重叠体素。
    std::uint64_t id_ = 0;
};

// 多网格合并 SDF：逐体素取所有实例表面的最近距离；
// GBA 记录最近实例的 albedo，nearest_ 记录实例索引。
// max_distance > 0 时距离场钳制到该值（远景体素不做三角形测试，供 AO/GI
// 有限追踪范围使用）；0 = 体积对角线（不钳制）。
[[nodiscard]] SdfVolume buildSceneSdf(std::span<const SdfMeshInstance> instances,
                                      const glm::vec3& bounds_min,
                                      const glm::vec3& bounds_max,
                                      std::uint32_t resolution,
                                      float max_distance = 0.0f);

// 增量更新影响的体素范围（闭区间，体素坐标）
struct SdfDirtyRegion {
    bool valid_ = false;
    glm::uvec3 min_{0};
    glm::uvec3 max_{0};
};

// 实例移动/改色后增量更新体素：
//   - 旧最近实例索引等于 instance_index 的体素（旧位置影响域）
//   - 新包围盒到体素距离不超过当前存储距离的体素（新位置可能成为最近）
// 只重算这些体素并更新最近实例索引；返回实际重算的范围。
// 约束：
//   - volume 必须由 buildSceneSdf 生成（nearest_ 有效且尺寸一致）
//   - instances 为移动后的当前列表；不支持插入/删除/重排（需全量重建）
//   - 实例数量不超过 65535（索引为 uint16）
[[nodiscard]] SdfDirtyRegion updateSceneSdf(SdfVolume& volume,
                                            std::span<const SdfMeshInstance> instances,
                                            std::uint32_t instance_index);

// 插入实例：instances 为插入后的完整列表（原相对顺序不变，新实例位于 inserted_index）。
// 原索引 >= inserted_index 的最近索引整体 +1；只重算新实例可能更近的体素。
[[nodiscard]] SdfDirtyRegion insertSceneSdfInstance(SdfVolume& volume,
                                                    std::span<const SdfMeshInstance> instances,
                                                    std::uint32_t inserted_index);

// 删除实例：instances 为删除后的完整列表（原相对顺序不变）。
// 最近索引等于 removed_index 的体素重算，大于 removed_index 的整体 -1。
[[nodiscard]] SdfDirtyRegion removeSceneSdfInstance(SdfVolume& volume,
                                                    std::span<const SdfMeshInstance> instances,
                                                    std::uint32_t removed_index);

// 在旧体积基础上构建新体积：要求分辨率相同、体素尺寸一致且
// bounds_min 之差为体素尺寸的整数倍（全局体素网格对齐）。
// 重叠区域的 pixels_/nearest_ 直接拷贝，只重算新区域；
// reused_voxels 返回复用的体素数。对齐不满足时退化为全量构建。
// skipped_voxels 返回"重算但无需任何三角形测试"的体素（钳制到 max_distance）。
[[nodiscard]] SdfVolume buildSceneSdfWithReuse(const SdfVolume& previous,
                                               std::span<const SdfMeshInstance> instances,
                                               const glm::vec3& bounds_min,
                                               const glm::vec3& bounds_max,
                                               std::uint32_t resolution,
                                               std::size_t* reused_voxels = nullptr,
                                               std::size_t* skipped_voxels = nullptr,
                                               float max_distance = 0.0f);

// 跨格增量的统计输出。
// 设计参照 UE5 GlobalDistanceField 的 UpdateBounds 与 Lumen 的全局 SDF 缓存：
//   - 只收集新增/删除/移动实例的修改包围盒，而不是每帧扫全实例 × 全体积
//   - 修改包围盒按旧/新距离场影响半径扩展后裁剪到体积内
//   - 移动实例同时扫描旧 AABB（旧最近域）与新 AABB（新影响域）
struct SdfDeltaStats {
    std::size_t reused_voxels_ = 0;    // 重叠区直接拷贝的体素
    std::size_t rebuilt_voxels_ = 0;   // 重算体素（含 skipped）
    std::size_t skipped_voxels_ = 0;   // 重算但被距离钳制（无三角形测试）
    std::size_t modified_instances_ = 0;  // 新增/删除/移动的实例数
    std::size_t update_bounds_ = 0;       // 扫描的修改包围盒数（移动实例计 2）
    std::size_t candidate_voxels_ = 0;    // 修改包围盒覆盖的候选体素访问数
    bool full_rebuild_ = false;           // 修改范围/钳制不一致导致全量重建
};

// 跨格增量：允许实例集合变化（添加/删除/变换）。重叠区中"最近实例未变化"
// 的体素直接复用（索引按身份重映射）；受新增/变化实例影响、或原最近实例
// 消失的体素重算。稳定 ID（SdfMeshInstance::id_）优先用于身份匹配。
// 结果与全量重建逐位一致。
[[nodiscard]] SdfVolume buildSceneSdfWithDeltaReuse(
    const SdfVolume& previous, std::span<const SdfMeshInstance> previous_instances,
    std::span<const SdfMeshInstance> current_instances, const glm::vec3& bounds_min,
    const glm::vec3& bounds_max, std::uint32_t resolution,
    std::size_t* reused_voxels = nullptr, std::size_t* skipped_voxels = nullptr,
    float max_distance = 0.0f, SdfDeltaStats* stats = nullptr);

// 从场景收集 SDF 实例：所有可见实体中带 MeshComponent 的常驻网格。
// 返回的 spans 指向 Mesh 的 CPU 副本，mesh_holder_ 持有网格保证生命周期。
[[nodiscard]] std::vector<SdfMeshInstance> collectSceneSdfInstances(const scene::Scene& scene);

} // namespace ow::gfx
