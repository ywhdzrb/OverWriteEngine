// 复制相关性过滤实现：所有权例外 + 距离阈值 + 优先级/带宽预算。
#include "ow/net/replication.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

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

float replicationPriority(const EntityState& entity, const OwnershipTable& ownership,
                          const glm::vec3& peer_position, std::uint32_t peer_id,
                          const ReplicationRule& rule) noexcept {
    const double dx = static_cast<double>(entity.position_.x) - peer_position.x;
    const double dy = static_cast<double>(entity.position_.y) - peer_position.y;
    const double dz = static_cast<double>(entity.position_.z) - peer_position.z;
    const double distance_squared = dx * dx + dy * dy + dz * dz;
    const double distance = std::sqrt(distance_squared);
    const double base = std::isfinite(distance) ? 1.0 / (1.0 + distance) : 0.0;
    if (rule.always_replicate_owned_ && ownership.isOwnedBy(entity.id_, peer_id)) {
        return static_cast<float>(2.0 + base);
    }
    return static_cast<float>(base);
}

WorldSnapshot selectReplicationSnapshot(
    const WorldSnapshot& snapshot, const OwnershipTable& ownership,
    const glm::vec3& peer_position, std::uint32_t peer_id, const ReplicationRule& rule,
    const ReplicationBudget& budget, ReplicationSelectionStats* stats) {
    WorldSnapshot filtered =
        filterSnapshotForPeer(snapshot, ownership, peer_position, peer_id, rule, nullptr);

    struct Scored {
        std::size_t index_ = 0;
        float priority_ = 0.0f;
    };
    std::vector<Scored> scored;
    scored.reserve(filtered.entities_.size());
    for (std::size_t index = 0; index < filtered.entities_.size(); ++index) {
        scored.push_back({index, replicationPriority(filtered.entities_[index], ownership,
                                                     peer_position, peer_id, rule)});
    }
    // 稳定排序：同优先级保持快照顺序，避免每帧抖动
    std::stable_sort(scored.begin(), scored.end(),
                     [](const Scored& left, const Scored& right) {
                         return left.priority_ > right.priority_;
                     });

    std::vector<bool> keep(filtered.entities_.size(), false);
    std::size_t selected = 0;
    std::size_t bytes = 0;
    for (const Scored& item : scored) {
        if (budget.max_entities_ > 0 && selected >= budget.max_entities_) {
            break;
        }
        if (budget.max_bytes_ > 0 && bytes + budget.bytes_per_entity_ > budget.max_bytes_) {
            break;
        }
        keep[item.index_] = true;
        bytes += budget.bytes_per_entity_;
        ++selected;
    }

    WorldSnapshot out;
    out.tick_ = filtered.tick_;
    out.acknowledged_input_ = filtered.acknowledged_input_;
    out.entities_.reserve(selected);
    for (std::size_t index = 0; index < filtered.entities_.size(); ++index) {
        if (keep[index]) {
            out.entities_.push_back(filtered.entities_[index]);
        }
    }
    if (stats != nullptr) {
        stats->filtered_ = filtered.entities_.size();
        stats->selected_ = out.entities_.size();
        stats->dropped_ = filtered.entities_.size() - out.entities_.size();
    }
    return out;
}

void ReplicationRouter::addPeer(std::uint32_t peer_id) {
    if (findPeer(peer_id) == nullptr) {
        Peer peer;
        peer.peer_id_ = peer_id;
        peers_.push_back(peer);
    }
}

void ReplicationRouter::removePeer(std::uint32_t peer_id) {
    std::erase_if(peers_, [peer_id](const Peer& peer) {
        return peer.peer_id_ == peer_id;
    });
}

void ReplicationRouter::setPeerPosition(std::uint32_t peer_id, const glm::vec3& position) {
    if (Peer* peer = findPeer(peer_id); peer != nullptr) {
        peer->position_ = position;
    }
}

void ReplicationRouter::setPeerBudget(std::uint32_t peer_id, const ReplicationBudget& budget) {
    if (Peer* peer = findPeer(peer_id); peer != nullptr) {
        peer->budget_ = budget;
    }
}

const ReplicationBudget& ReplicationRouter::peerBudget(std::uint32_t peer_id) const {
    static const ReplicationBudget kDefault;
    const Peer* peer = findPeer(peer_id);
    return peer != nullptr ? peer->budget_ : kDefault;
}

std::size_t ReplicationRouter::peerCount() const noexcept {
    return peers_.size();
}

std::vector<PeerSnapshot> ReplicationRouter::buildSnapshots(
    const WorldSnapshot& snapshot, const OwnershipTable& ownership,
    const ReplicationRule& rule) const {
    std::vector<PeerSnapshot> result;
    result.reserve(peers_.size());
    for (const Peer& peer : peers_) {
        PeerSnapshot entry;
        entry.peer_id_ = peer.peer_id_;
        entry.snapshot_ = selectReplicationSnapshot(snapshot, ownership, peer.position_,
                                                    peer.peer_id_, rule, peer.budget_,
                                                    nullptr);
        result.push_back(std::move(entry));
    }
    return result;
}

ReplicationRouter::Peer* ReplicationRouter::findPeer(std::uint32_t peer_id) noexcept {
    for (Peer& peer : peers_) {
        if (peer.peer_id_ == peer_id) {
            return &peer;
        }
    }
    return nullptr;
}

const ReplicationRouter::Peer* ReplicationRouter::findPeer(
    std::uint32_t peer_id) const noexcept {
    for (const Peer& peer : peers_) {
        if (peer.peer_id_ == peer_id) {
            return &peer;
        }
    }
    return nullptr;
}

} // namespace ow::net
