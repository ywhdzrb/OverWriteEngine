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

#include <glm/glm.hpp>

#include "ow/gfx/sdf.hpp"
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
    };

    SceneSdfClipmap(TaskScheduler& scheduler, Config config);
    ~SceneSdfClipmap();
    SceneSdfClipmap(const SceneSdfClipmap&) = delete;
    SceneSdfClipmap& operator=(const SceneSdfClipmap&) = delete;
    SceneSdfClipmap(SceneSdfClipmap&&) = delete;
    SceneSdfClipmap& operator=(SceneSdfClipmap&&) = delete;

    // 主线程每帧调用：应用已完成的重建；需要时提交新重建。
    // 返回 true 表示本次调用后 volume() 是新结果。
    bool update(const glm::vec3& camera_position, std::span<const SdfMeshInstance> instances);
    // 从场景常驻网格收集实例并提交（只有当前常驻数据进入 SDF）
    bool update(const glm::vec3& camera_position, const scene::Scene& scene);

    // 阻塞等待在途重建并应用（测试/退出用）
    void wait();

    [[nodiscard]] const SdfVolume& volume() const noexcept { return *volume_; }
    [[nodiscard]] bool hasVolume() const noexcept { return volume_ != nullptr; }
    [[nodiscard]] bool rebuilding() const noexcept { return building_.load(); }
    // 当前体积中心（无体积时返回原点）
    [[nodiscard]] glm::vec3 center() const noexcept;
    [[nodiscard]] const Config& config() const noexcept { return config_; }

private:
    void submitBuild(const glm::vec3& center, std::span<const SdfMeshInstance> instances);
    bool applyCompleted();

    TaskScheduler& scheduler_;
    Config config_;
    TaskHandle handle_;
    std::shared_ptr<SdfVolume> volume_;
    std::mutex mutex_;
    std::shared_ptr<SdfVolume> completed_;
    std::atomic<bool> ready_{false};
    std::atomic<bool> building_{false};
};

} // namespace ow::gfx
