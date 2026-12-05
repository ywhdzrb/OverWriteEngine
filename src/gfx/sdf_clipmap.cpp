// 相机跟随 SDF clipmap 实现：后台重建 + 主线程应用。

#include "ow/gfx/sdf_clipmap.hpp"

#include <algorithm>
#include <bit>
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
        const std::size_t signature = instanceSignature(instances);
        // 有旧体积时走增量/重叠复用；实例集合/内容变化由 delta 路径处理
        const bool allow_reuse = volume_ != nullptr;
        submitBuild(camera_position, instances, signature, allow_reuse);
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
                                  std::span<const SdfMeshInstance> instances,
                                  std::size_t signature, bool allow_reuse) {
    // 实例快照：变换/反照率按值拷贝，顶点/索引引用由调用方保证存活
    auto snapshot = std::make_shared<std::vector<SdfMeshInstance>>(instances.begin(),
                                                                  instances.end());
    const glm::vec3 half = glm::vec3(config_.extent_ * 0.5f);
    // 吸附到全局体素网格：相邻重建的体素中心重合，重叠区域才能直接拷贝
    const glm::vec3 bounds_min = snapBoundsMin(center_position - half);
    const glm::vec3 bounds_max = bounds_min + glm::vec3(config_.extent_);
    const std::uint32_t resolution = config_.resolution_;
    // 旧体积与旧实例快照：允许跨格增量（实例集合变化由 delta 身份匹配处理）
    std::shared_ptr<SdfVolume> previous = allow_reuse ? volume_ : nullptr;
    std::vector<SdfMeshInstance> previous_instances =
        allow_reuse ? volume_instances_ : std::vector<SdfMeshInstance>{};
    std::shared_ptr<SdfInstanceCache> instance_cache = instance_cache_;
    building_ = true;
    handle_ = scheduler_.submit([this, snapshot, previous, previous_instances, bounds_min,
                                 bounds_max, resolution, signature, instance_cache] {
        try {
            std::size_t reused_voxels = 0;
            std::size_t skipped_voxels = 0;
            SdfDeltaStats delta_stats{};
            SdfVolume built;
            if (previous != nullptr) {
                built = buildSceneSdfWithDeltaReuse(
                    *previous, previous_instances, *snapshot, bounds_min, bounds_max,
                    resolution, &reused_voxels, &skipped_voxels,
                    config_.sdf_max_distance_, &delta_stats, instance_cache.get());
            } else {
                // 首次构建预热实例缓存，后续重建可直接复用静止实例
                (void)instance_cache->prepare(*snapshot);
                built = buildSceneSdf(*snapshot, bounds_min, bounds_max, resolution,
                                      config_.sdf_max_distance_);
            }
            const std::size_t total = static_cast<std::size_t>(resolution) * resolution *
                                      resolution;
            auto completed = std::make_shared<CompletedVolume>();
            completed->volume_ = std::make_shared<SdfVolume>(std::move(built));
            completed->instances_ = *snapshot;
            completed->signature_ = signature;
            const SdfInstanceCache::Stats& cache_stats = instance_cache->lastStats();
            completed->stats_ = {reused_voxels, total - reused_voxels - skipped_voxels,
                                 skipped_voxels, delta_stats.modified_instances_,
                                 delta_stats.update_bounds_, delta_stats.candidate_voxels_,
                                 delta_stats.full_rebuild_, cache_stats.reused_instances_,
                                 cache_stats.transformed_instances_,
                                 cache_stats.rebuilt_instances_,
                                 cache_stats.transformed_triangles_};
            {
                std::lock_guard lock(mutex_);
                completed_ = std::move(completed);
            }
            ready_ = true;
        } catch (...) {
            building_ = false;
            throw;  // TaskScheduler 在 wait() 时重抛
        }
        building_ = false;
    });
}

glm::vec3 SceneSdfClipmap::snapBoundsMin(const glm::vec3& bounds_min) const noexcept {
    const float voxel = config_.extent_ / static_cast<float>(config_.resolution_);
    return glm::round(bounds_min / voxel) * voxel;
}

std::size_t SceneSdfClipmap::instanceSignature(
    std::span<const SdfMeshInstance> instances) noexcept {
    std::size_t hash = 1469598103934665603ULL;
    const auto mix = [&hash](std::size_t value) {
        hash ^= value;
        hash *= 1099511628211ULL;
    };
    for (const SdfMeshInstance& instance : instances) {
        mix(reinterpret_cast<std::uintptr_t>(instance.vertices_.data()));
        mix(instance.vertices_.size());
        mix(reinterpret_cast<std::uintptr_t>(instance.indices_.data()));
        mix(instance.indices_.size());
        for (int column = 0; column < 4; ++column) {
            for (int row = 0; row < 4; ++row) {
                mix(std::bit_cast<std::uint32_t>(instance.transform_[column][row]));
            }
        }
        for (int channel = 0; channel < 3; ++channel) {
            mix(std::bit_cast<std::uint32_t>(instance.albedo_[channel]));
        }
        mix(reinterpret_cast<std::uintptr_t>(instance.mesh_holder_.get()));
        // 内容哈希：同一网格指针下数据更新（Mesh 修订号变化）也必须触发全量重建
        mix(static_cast<std::size_t>(instance.mesh_revision_));
    }
    return hash;
}

bool SceneSdfClipmap::applyCompleted() {
    if (!ready_.load()) {
        return false;
    }
    std::lock_guard lock(mutex_);
    if (completed_ == nullptr) {
        return false;
    }
    volume_ = std::move(completed_->volume_);
    volume_instances_ = std::move(completed_->instances_);
    volume_signature_ = completed_->signature_;
    stats_ = completed_->stats_;
    completed_.reset();
    ready_ = false;
    return true;
}

} // namespace ow::gfx
