// 复制相关性过滤实现：所有权例外 + 距离阈值。
#include "ow/net/replication.hpp"

#include <cmath>
#include <limits>

namespace ow::net {

WorldSnapshot filterSnapshotForPeer(const WorldSnapshot& snapshot,
                                    const OwnershipTable& ownership,
                                    const glm::vec3& peer_position, std::uint32_t peer_id,
                                    const ReplicationRule& rule,
                                    ReplicationFilterStats* stats) {
    WorldSnapshot filtered;
    filtered.tick_ = snapshot.tick_;
    filtered.acknowledged_input_ = snapshot.acknowledged_input_;
    filtered.entities_.reserve(snapshot.entities_.size());

    const bool limited = std::isfinite(rule.max_distance_) && rule.max_distance_ > 0.0f;
    // double 计算平方距离：float 在 1e20/1e-30 阈值会溢出/下溢
    const double max_distance_squared =
        limited ? static_cast<double>(rule.max_distance_) *
                      static_cast<double>(rule.max_distance_)
                : 0.0;

    std::size_t distance_culled = 0;
    std::size_t owner_kept = 0;
    for (const EntityState& entity : snapshot.entities_) {
        const bool owned =
            rule.always_replicate_owned_ && ownership.isOwnedBy(entity.id_, peer_id);
        if (owned) {
            ++owner_kept;
            filtered.entities_.push_back(entity);
            continue;
        }
        if (limited) {
            const double dx = static_cast<double>(entity.position_.x) - peer_position.x;
            const double dy = static_cast<double>(entity.position_.y) - peer_position.y;
            const double dz = static_cast<double>(entity.position_.z) - peer_position.z;
            if (dx * dx + dy * dy + dz * dz > max_distance_squared) {
                ++distance_culled;
                continue;
            }
        }
        filtered.entities_.push_back(entity);
    }

    if (stats != nullptr) {
        stats->total_ = snapshot.entities_.size();
        stats->relevant_ = filtered.entities_.size();
        stats->distance_culled_ = distance_culled;
        stats->owner_kept_ = owner_kept;
    }
    return filtered;
}

} // namespace ow::net
