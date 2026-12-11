// 相机跟随的大世界 SDF clipmap：固定内存的有界体积，按需后台重建/流送。
// 职责：
//   - 维护围绕相机的固定边长 SDF 立方体（分辨率固定 → 内存有界）
//   - 相机偏离中心超过阈值时在 TaskScheduler 上重建，主线程不阻塞
//   - 新结果就绪后由主线程 update() 应用；旧结果继续服务直到应用
// 约束：
//   - update 只在主线程调用；instances 引用的顶点/索引在构建期间必须保持有效
//   - 同一时刻最多一个在途重建；析构等待在途任务（可能阻塞）
//   - 重建使用提交时刻的实例快照（变换是值拷贝）
// 依赖：TaskScheduler、SdfVolume/buildSceneSdf。

#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <cstddef>
#include <unordered_map>

#include <glm/glm.hpp>

#include "ow/gfx/sdf.hpp"
#include "ow/gfx/texture.hpp"
#include "ow/task.hpp"

namespace ow::scene {
class Scene;
}

namespace ow::gfx {

class SceneSdfClipmap {
public:
    struct Config {
        std::uint32_t resolution_ = 64;
        float extent_ = 32.0f;  // 立方体世界边长（米）
        // 相机偏离体积中心超过 extent*0.5 的该比例时触发重建
        float recenter_fraction_ = 0.25f;
        // SDF 距离钳制（0 = 体积对角线）。GI/AO 只用有限追踪范围，
        // 钳制后远景体素无需三角形测试（计入 skipped）。
        float sdf_max_distance_ = 0.0f;
    };

    SceneSdfClipmap(TaskScheduler& scheduler, Config config);
    ~SceneSdfClipmap();
    SceneSdfClipmap(const SceneSdfClipmap&) = delete;
    SceneSdfClipmap& operator=(const SceneSdfClipmap&) = delete;
    SceneSdfClipmap(SceneSdfClipmap&&) = delete;
    SceneSdfClipmap& operator=(SceneSdfClipmap&&) = delete;

    // 主线程每帧调用：应用已完成的重建；需要时提交新重建。
    // 返回 true 表示本次调用后 volume() 是新结果。
    // dynamic_instance_ids：需要逐帧跟踪变换的实例稳定 ID（刚体/角色）。
    // 相机未越过重建阈值、但其中任一实例变换变化时，在同一体积包围盒上
    // 提交 delta 重建（只刷新旧/新 AABB 影响的体素）。
    bool update(const glm::vec3& camera_position, std::span<const SdfMeshInstance> instances,
                std::span<const std::uint64_t> dynamic_instance_ids = {});
    // 从场景常驻网格收集实例并提交（只有当前常驻数据进入 SDF）
    bool update(const glm::vec3& camera_position, const scene::Scene& scene,
                std::span<const std::uint64_t> dynamic_instance_ids = {});

    // 阻塞等待在途重建并应用（测试/退出用）
    void wait();

    struct RebuildStats {
        std::size_t reused_voxels_ = 0;   // 重叠区域直接拷贝的体素
        std::size_t rebuilt_voxels_ = 0;  // 实际做了三角形测试的体素
        std::size_t skipped_voxels_ = 0;  // 重算但被距离钳制（无三角形测试）
        // 增量更新范围（UE GlobalDistanceField UpdateBounds 思路）：
        // 只扫描新增/删除/移动实例的旧/新包围盒
        std::size_t modified_instances_ = 0;
        std::size_t update_bounds_ = 0;
        std::size_t candidate_voxels_ = 0;
        bool full_rebuild_ = false;
        // 实例预处理几何缓存统计（UE SDF card 类比）
        std::size_t reused_instances_ = 0;
        std::size_t transformed_instances_ = 0;
        std::size_t rebuilt_instances_ = 0;
        std::size_t transformed_triangles_ = 0;
        // 本次重建是否由动态实例（刚体/角色）触发
        bool dynamic_update_ = false;
    };

    [[nodiscard]] const SdfVolume& volume() const noexcept { return *volume_; }
    // 最近一次完成重建的体素复用统计
    [[nodiscard]] const RebuildStats& lastRebuildStats() const noexcept { return stats_; }
    // 可选：绑定 Device 后，applyCompleted 在主线程自动上传体积纹理与
    // 材质层索引纹理（供 Renderer::setSceneSdf / setSdfReflectionTextures）。
    // 必须在主线程调用；换 Device 会先释放旧纹理。
    void setDevice(rhi::Device* device);
    [[nodiscard]] std::shared_ptr<Texture> volumeTexture() const noexcept {
        return volume_texture_;
    }
    [[nodiscard]] std::shared_ptr<Texture> layerTexture() const noexcept {
        return layer_texture_;
    }
    [[nodiscard]] bool hasVolume() const noexcept { return volume_ != nullptr; }
    [[nodiscard]] bool rebuilding() const noexcept { return building_.load(); }
    // 当前体积中心（无体积时返回原点）
    [[nodiscard]] glm::vec3 center() const noexcept;
    [[nodiscard]] const Config& config() const noexcept { return config_; }

private:
    struct CompletedVolume {
        std::shared_ptr<SdfVolume> volume_;
        std::vector<SdfMeshInstance> instances_;  // 该体积对应的实例快照
        std::size_t signature_ = 0;
        RebuildStats stats_;
        bool dynamic_ = false;
    };

    // 体积包围盒最小吸附到全局体素网格（保证相邻重建的体素中心重合）
    [[nodiscard]] glm::vec3 snapBoundsMin(const glm::vec3& bounds_min) const noexcept;
    // 实例集合签名：内容/变换/网格指针变化时禁止复用旧体素
    [[nodiscard]] static std::size_t instanceSignature(
        std::span<const SdfMeshInstance> instances) noexcept;
    void submitBuild(const glm::vec3& center, std::span<const SdfMeshInstance> instances,
                     std::size_t signature, bool allow_reuse, bool dynamic = false);
    // 任一被跟踪实例的变换相对当前体积快照发生变化（含新增/缺失）
    [[nodiscard]] bool dynamicInstancesChanged(
        std::span<const SdfMeshInstance> instances,
        std::span<const std::uint64_t> dynamic_instance_ids) const;
    bool applyCompleted();

    TaskScheduler& scheduler_;
    Config config_;
    TaskHandle handle_;
    std::shared_ptr<SdfVolume> volume_;
    std::mutex mutex_;
    std::shared_ptr<CompletedVolume> completed_;
    // 当前体积对应的实例列表（跨格增量/内容签名的基准）
    std::vector<SdfMeshInstance> volume_instances_;
    // 稳定 ID → volume_instances_ 下标（动态实例变换比较用）
    std::unordered_map<std::uint64_t, std::size_t> volume_instance_lookup_;
    std::atomic<bool> ready_{false};
    std::atomic<bool> building_{false};
    std::size_t volume_signature_ = 0;
    RebuildStats stats_{};
    // 跨重建复用实例预处理几何；只在后台构建任务内使用
    std::shared_ptr<SdfInstanceCache> instance_cache_ =
        std::make_shared<SdfInstanceCache>();
    rhi::Device* device_ = nullptr;
    std::shared_ptr<Texture> volume_texture_;
    std::shared_ptr<Texture> layer_texture_;
    void uploadVolumeTextures();
};

} // namespace ow::gfx
