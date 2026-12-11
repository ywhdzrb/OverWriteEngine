// 网格 SDF 体素化（场景 SDF 表示）：CPU 生成无符号距离场 3D 纹理数据。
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
#include <memory>
#include <span>
#include <vector>

#include <glm/glm.hpp>

#include "ow/gfx/mesh.hpp"
#include "ow/rhi/rhi.hpp"

namespace ow::scene {
class Scene;
}

namespace ow::gfx {

class Texture;

// SDF 体素数据：RGBA float，R = 世界空间无符号距离，GBA = 表面反照率
struct SdfVolume {
    std::uint32_t resolution_ = 0;
    glm::vec3 bounds_min_{0.0f};
    glm::vec3 bounds_max_{0.0f};
    std::vector<float> pixels_;  // resolution^3 * 4
    // 每体素自发辐射 RGB（resolution^3 * 4，A 未用）：GI 命中处直接累加。
    // 与 pixels_ 并行；未构建/旧路径可为空（GI 视为 0）。
    std::vector<float> emission_;
    // 每体素最近实例索引（与 pixels_ 一一对应；0xFFFF = 无实例）。
    // buildSceneSdf 填充；buildMeshSdf 不填充（增量更新需要它）。
    std::vector<std::uint16_t> nearest_;
    // 每体素材质的 albedo 纹理层索引（0 = 无纹理，i+1 = 第 i 层）。
    // 用于光追反射的纹理化颜色采样；与 nearest_ 并行。
    std::vector<std::uint8_t> layer_;
    // 每体素材质的三平面 UV 缩放编码（= round(clamp(uv_scale,0,2.55)*100)）。
    // 0 = 未构建（shader 回退默认 0.25），与 layer_ 并行。
    std::vector<std::uint8_t> uv_scale_;
    // 每体素参考切线的八面体编码（2 字节/体素：低字节 oct.x、高字节 oct.y；
    // 字节值 = round((分量 + 1) * 127) + 1 ∈ [1,255]，低字节 0 表示未构建）。
    // 与 nearest_/layer_ 并行，供 SDF 反射法线贴图构造切线基；
    // 空或低字节 0 时 shader 回退任意切线基。
    std::vector<std::uint8_t> tangent_;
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
    // 自发辐射亮度（HDR，线性）。GI 在命中处累加；0 = 不自发光。
    glm::vec3 emission_{0.0f};
    // 材质 albedo 纹理层索引（0 = 无纹理，用 albedo_ 单色；i+1 = 第 i 层）。
    // 2D 纹理数组由 Renderer::setSdfReflectionTextures 绑定；体素索引为 uint8，
    // 层数上限 255，实际数组层数由创建方与 GPU 决定。
    std::uint32_t albedo_layer_ = 0;
    // 反射三平面 UV 缩放（世界坐标乘该值；0.25 = 4m 平铺）。
    // 上限 2.55（uint8 / 100），0 回退默认 0.25。
    float uv_scale_ = 0.25f;
    // 局部空间参考切线（与 UV 的 U 方向平行），作为 UV 退化三角形
    // （无 UV 或 UV 面积为零）的切线回退；默认 +X。
    // 有 UV 的三角形按逐三角形切线构建，不读该值。
    glm::vec3 tangent_{1.0f, 0.0f, 0.0f};
};

// 预处理后的三角形（局部或世界空间；min/max 为三角形 AABB）
struct SdfTriangle {
    glm::vec3 a_{0.0f};
    glm::vec3 b_{0.0f};
    glm::vec3 c_{0.0f};
    glm::vec3 min_{0.0f};
    glm::vec3 max_{0.0f};
    // 从顶点 UV 推导的局部空间切线（零向量 = UV 退化，用实例参考切线回退）
    glm::vec3 tangent_{0.0f};
};

// 单个实例预处理后的世界空间三角形与包围盒（SDF 采样用）
struct SdfPreparedInstance {
    std::vector<SdfTriangle> triangles_;
    glm::vec3 min_{0.0f};
    glm::vec3 max_{0.0f};
    glm::vec3 albedo_{0.0f};
    glm::vec3 emission_{0.0f};
    std::uint32_t albedo_layer_ = 0;
    float uv_scale_ = 0.25f;
    // 世界空间参考切线（已按实例变换旋转并归一化）
    glm::vec3 tangent_{1.0f, 0.0f, 0.0f};
};

// 实例预处理几何缓存（UE Mesh SDF / card 缓存的 CPU 类比）。
// 两层缓存：
//   - 局部空间三角形按几何身份（顶点/索引指针 + 尺寸 + 修订号）共享
//   - 世界空间三角形按稳定实例 ID 缓存
// 效果：静止实例零拷贝复用；移动实例只重算自己的世界三角形；
//      删除+新增（无 ID/新 ID）的实例没有可复用的实例状态，需要重建。
// 线程约束：单线程独占使用，不跨线程并发（clipmap 在后台任务内持有）。
class SdfInstanceCache {
public:
    struct Stats {
        std::size_t reused_instances_ = 0;       // 几何与变换都命中
        std::size_t transformed_instances_ = 0;  // 几何命中，仅变换/反照率变化
        std::size_t rebuilt_instances_ = 0;      // 无实例缓存（无 ID/新 ID/换网格）
        std::size_t geometry_builds_ = 0;        // 局部几何缓存未命中次数
        std::size_t transformed_triangles_ = 0;  // 重算世界坐标的三角形数
        std::size_t rebuilt_triangles_ = 0;      // 从顶点数据重建的三角形数
        std::size_t evicted_instances_ = 0;      // 本轮未出现而逐出的实例数
    };

    SdfInstanceCache();
    ~SdfInstanceCache();
    SdfInstanceCache(const SdfInstanceCache&) = delete;
    SdfInstanceCache& operator=(const SdfInstanceCache&) = delete;
    SdfInstanceCache(SdfInstanceCache&&) noexcept;
    SdfInstanceCache& operator=(SdfInstanceCache&&) noexcept;

    // 返回与 instances 一一对应的预处理实例指针。指针由缓存持有，
    // 在下一次 prepare/clear 前有效；stats 通过 lastStats() 读取。
    [[nodiscard]] std::vector<const SdfPreparedInstance*> prepare(
        std::span<const SdfMeshInstance> instances);
    void clear();
    [[nodiscard]] const Stats& lastStats() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// 多网格合并 SDF：逐体素取所有实例表面的最近距离；
// GBA 记录最近实例的 albedo，nearest_ 记录实例索引。
// max_distance > 0 时距离场钳制到该值（远景体素不做三角形测试，供 AO/GI
// 有限追踪范围使用）；0 = 体积对角线（不钳制）。
// 把体积的 layer_ 打包为 Rgba8Unorm 3D 纹理（R = 层索引，G = UV 缩放，
// B/A = 参考切线八面体编码），供 Renderer::setSdfLayerTexture 绑定；
// 无 layer_（旧路径）返回 nullptr。
[[nodiscard]] std::shared_ptr<Texture> createSdfLayerTexture(
    rhi::Device& device, const SdfVolume& volume);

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
// 设计参照全局 SDF 缓存的 UpdateBounds 与脏区重算：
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
    float max_distance = 0.0f, SdfDeltaStats* stats = nullptr,
    SdfInstanceCache* instance_cache = nullptr);

// 重算若干体素砖块（砖块原点为体素坐标，砖块对齐；越界部分裁剪）。
// 多线程调用时砖块必须互不重叠，volume 的数组已预分配（不扩容）。
// 返回实际重算的砖块数。
std::size_t updateSdfBricks(SdfVolume& volume,
                            std::span<const SdfMeshInstance> instances,
                            std::span<const glm::ivec3> brick_origins,
                            std::uint32_t brick_size);

// 从场景收集 SDF 实例：所有可见实体中带 MeshComponent 的常驻网格。
// 返回的 spans 指向 Mesh 的 CPU 副本，mesh_holder_ 持有网格保证生命周期。
[[nodiscard]] std::vector<SdfMeshInstance> collectSceneSdfInstances(const scene::Scene& scene);

} // namespace ow::gfx
