// 快照缓冲/插值实现：丢弃旧包，线性插值位置/缩放，slerp 旋转。
#include "ow/net/snapshot_buffer.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_map>

#include <glm/gtc/quaternion.hpp>

namespace ow::net {
namespace {

const EntityState* findEntity(const WorldSnapshot& snapshot, std::uint32_t id) {
    for (const EntityState& entity : snapshot.entities_) {
        if (entity.id_ == id) {
            return &entity;
        }
    }
    return nullptr;
}

// 返回 target 落在的相邻快照；越界时夹到端点。
void bracket(const std::vector<WorldSnapshot>& snapshots, std::uint32_t tick,
             const WorldSnapshot*& a, const WorldSnapshot*& b, float& t) {
    a = nullptr;
    b = nullptr;
    t = 0.0f;
    if (snapshots.empty()) {
        return;
    }
    if (tick <= snapshots.front().tick_) {
        a = &snapshots.front();
        b = a;
        return;
    }
    if (tick >= snapshots.back().tick_) {
        a = &snapshots.back();
        b = a;
        return;
    }
    const auto upper = std::upper_bound(
        snapshots.begin(), snapshots.end(), tick,
        [](std::uint32_t value, const WorldSnapshot& snapshot) {
            return value < snapshot.tick_;
        });
    b = &*upper;
    a = &*(upper - 1);
    const std::uint32_t span = b->tick_ - a->tick_;
    t = span > 0U ? static_cast<float>(tick - a->tick_) / static_cast<float>(span) : 0.0f;
}

EntityState interpolate(const EntityState& a, const EntityState& b, float t) {
    EntityState result;
    result.id_ = a.id_;
    result.position_ = glm::mix(a.position_, b.position_, t);
    result.rotation_ = glm::slerp(a.rotation_, b.rotation_, t);
    result.scale_ = glm::mix(a.scale_, b.scale_, t);
    return result;
}

} // namespace

SnapshotBuffer::SnapshotBuffer(std::size_t capacity)
    : capacity_(std::max<std::size_t>(capacity, 2U)) {}

void SnapshotBuffer::push(WorldSnapshot snapshot) {
    if (!snapshots_.empty() && snapshot.tick_ <= snapshots_.back().tick_) {
        return;
    }
    snapshots_.push_back(std::move(snapshot));
    if (snapshots_.size() > capacity_) {
        snapshots_.erase(snapshots_.begin());
    }
}

std::optional<EntityState> SnapshotBuffer::sampleEntity(std::uint32_t id,
                                                        std::uint32_t tick) const {
    const WorldSnapshot* a = nullptr;
    const WorldSnapshot* b = nullptr;
    float t = 0.0f;
    bracket(snapshots_, tick, a, b, t);
    if (a == nullptr || b == nullptr) {
        return std::nullopt;
    }
    const EntityState* entity_a = findEntity(*a, id);
    const EntityState* entity_b = findEntity(*b, id);
    if (entity_a == nullptr && entity_b == nullptr) {
        return std::nullopt;
    }
    if (a == b || entity_a == nullptr) {
        return *entity_b;
    }
    if (entity_b == nullptr) {
        return *entity_a;
    }
    return interpolate(*entity_a, *entity_b, t);
}

std::optional<WorldSnapshot> SnapshotBuffer::sample(std::uint32_t tick) const {
    const WorldSnapshot* a = nullptr;
    const WorldSnapshot* b = nullptr;
    float t = 0.0f;
    bracket(snapshots_, tick, a, b, t);
    if (a == nullptr || b == nullptr) {
        return std::nullopt;
    }
    WorldSnapshot result;
    result.tick_ = tick;
    result.acknowledged_input_ = b->acknowledged_input_;
    if (a == b) {
        result.entities_ = a->entities_;
        return result;
    }
    // 建 id 索引，避免大快照时 O(n²)
    std::unordered_map<std::uint32_t, const EntityState*> map_a;
    std::unordered_map<std::uint32_t, const EntityState*> map_b;
    map_a.reserve(a->entities_.size());
    map_b.reserve(b->entities_.size());
    for (const EntityState& entity : a->entities_) {
        map_a.emplace(entity.id_, &entity);
    }
    for (const EntityState& entity : b->entities_) {
        map_b.emplace(entity.id_, &entity);
    }
    result.entities_.reserve(a->entities_.size() + b->entities_.size());
    for (const EntityState& entity : a->entities_) {
        const auto other = map_b.find(entity.id_);
        result.entities_.push_back(other != map_b.end()
                                       ? interpolate(entity, *other->second, t)
                                       : entity);
    }
    for (const EntityState& entity : b->entities_) {
        if (map_a.find(entity.id_) == map_a.end()) {
            result.entities_.push_back(entity);
        }
    }
    return result;
}

std::uint32_t SnapshotBuffer::latestTick() const noexcept {
    return snapshots_.empty() ? 0U : snapshots_.back().tick_;
}

std::uint32_t SnapshotBuffer::oldestTick() const noexcept {
    return snapshots_.empty() ? 0U : snapshots_.front().tick_;
}

std::uint32_t SnapshotBuffer::latestAcknowledgedInput() const noexcept {
    return snapshots_.empty() ? 0U : snapshots_.back().acknowledged_input_;
}

std::size_t SnapshotBuffer::size() const noexcept {
    return snapshots_.size();
}

void SnapshotBuffer::clear() noexcept {
    snapshots_.clear();
}

} // namespace ow::net
