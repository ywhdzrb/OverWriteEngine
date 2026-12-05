// 相机跟随 SDF clipmap 实现：后台重建 + 主线程应用。

#include "ow/gfx/sdf_clipmap.hpp"

#include <algorithm>
#include <stdexcept>
#include <vector>

#include "ow/scene/scene.hpp"
#include "ow/task.hpp"

namespace ow::gfx {

SceneSdfClipmap::SceneSdfClipmap(TaskScheduler& scheduler, Config config)
    : scheduler_(scheduler), config_(config) {
    if (config_.resolution_ < 2) {
        throw std::invalid_argument("SDF clipmap 分辨率至少为 2");
    }
    if (config_.extent_ <= 0.0f) {
        throw std::invalid_argument("SDF clipmap 边长必须为正");
    }
    config_.recenter_fraction_ = std::clamp(config_.recenter_fraction_, 0.02f, 1.0f);
}

SceneSdfClipmap::~SceneSdfClipmap() {
    wait();
}

bool SceneSdfClipmap::update(const glm::vec3& camera_position,
                             std::span<const SdfMeshInstance> instances) {
    const bool applied = applyCompleted();
    if (building_.load()) {
        return applied;
    }
    const float threshold = config_.extent_ * 0.5f * config_.recenter_fraction_;
    const glm::vec2 camera_xz{camera_position.x, camera_position.z};
    const glm::vec2 center_xz = volume_ != nullptr
                                    ? glm::vec2(center().x, center().z)
                                    : glm::vec2(camera_position.x, camera_position.z);
    if (volume_ == nullptr || glm::length(camera_xz - center_xz) > threshold) {
        submitBuild(camera_position, instances);
    }
    return applied;
}

bool SceneSdfClipmap::update(const glm::vec3& camera_position, const scene::Scene& scene) {
    const std::vector<SdfMeshInstance> instances = collectSceneSdfInstances(scene);
    return update(camera_position, instances);
}

void SceneSdfClipmap::wait() {
    if (handle_.done()) {
        applyCompleted();
        return;
    }
    scheduler_.wait(handle_);
    applyCompleted();
}

glm::vec3 SceneSdfClipmap::center() const noexcept {
    if (volume_ == nullptr) {
        return glm::vec3(0.0f);
    }
    return (volume_->bounds_min_ + volume_->bounds_max_) * 0.5f;
}

void SceneSdfClipmap::submitBuild(const glm::vec3& center_position,
                                  std::span<const SdfMeshInstance> instances) {
    // 实例快照：变换/反照率按值拷贝，顶点/索引引用由调用方保证存活
    auto snapshot = std::make_shared<std::vector<SdfMeshInstance>>(instances.begin(),
                                                                  instances.end());
    const glm::vec3 half = glm::vec3(config_.extent_ * 0.5f);
    const glm::vec3 bounds_min = center_position - half;
    const glm::vec3 bounds_max = center_position + half;
    const std::uint32_t resolution = config_.resolution_;
    building_ = true;
    handle_ = scheduler_.submit([this, snapshot, bounds_min, bounds_max, resolution] {
        try {
            SdfVolume built = buildSceneSdf(*snapshot, bounds_min, bounds_max, resolution);
            {
                std::lock_guard lock(mutex_);
                completed_ = std::make_shared<SdfVolume>(std::move(built));
            }
            ready_ = true;
        } catch (...) {
            building_ = false;
            throw;  // TaskScheduler 在 wait() 时重抛
        }
        building_ = false;
    });
}

bool SceneSdfClipmap::applyCompleted() {
    if (!ready_.load()) {
        return false;
    }
    std::lock_guard lock(mutex_);
    if (completed_ == nullptr) {
        return false;
    }
    volume_ = std::move(completed_);
    completed_.reset();
    ready_ = false;
    return true;
}

} // namespace ow::gfx
