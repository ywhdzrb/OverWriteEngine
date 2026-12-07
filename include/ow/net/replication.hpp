// 服务器复制相关性过滤：按客户端位置与实体所有权裁剪快照，减少无关实体带宽。
// 纯数据层；每个客户端维护自己的基线快照，过滤后的快照再走 SnapshotDelta 编码。
// 线程安全：无共享状态，纯函数可并发调用。

#pragma once

#include <cstddef>
#include <cstdint>

#include <glm/glm.hpp>

#include "ow/net/ownership.hpp"
#include "ow/net/types.hpp"

namespace ow::net {

struct ReplicationRule {
    // 距离上限（米）：0 = 不限距离；实体位置到 peer 位置超过该值且非自己拥有时剔除
    float max_distance_ = 100.0f;
    // 自己拥有的实体无论距离都复制（载具/角色通常需要）
    bool always_replicate_owned_ = true;
};

struct ReplicationFilterStats {
    std::size_t total_ = 0;       // 输入实体数
    std::size_t relevant_ = 0;    // 输出实体数
    std::size_t distance_culled_ = 0;  // 因距离剔除
    std::size_t owner_kept_ = 0;  // 因所有权保留（可能同时近）
};

// 过滤快照：保留 tick_/acknowledged_input_，实体按 rule 裁剪。
// 距离按连续位置与 peer_position 的欧氏距离计算；max_distance_ <= 0 或非有限时不限距离。
// 未登记 owner 的实体按距离处理。
[[nodiscard]] WorldSnapshot filterSnapshotForPeer(
    const WorldSnapshot& snapshot, const OwnershipTable& ownership,
    const glm::vec3& peer_position, std::uint32_t peer_id,
    const ReplicationRule& rule, ReplicationFilterStats* stats = nullptr);

// 实体复制优先级：己方实体最高（2 + 1/(1+d)），其余按距离衰减（1/(1+d)）。
// 相关性过滤之后用来决定带宽不够时先发谁。
[[nodiscard]] float replicationPriority(const EntityState& entity,
                                        const OwnershipTable& ownership,
                                        const glm::vec3& peer_position,
                                        std::uint32_t peer_id,
                                        const ReplicationRule& rule) noexcept;

// 每客户端发送预算：0 = 不限；两者都设置时先到者生效。
struct ReplicationBudget {
    std::size_t max_entities_ = 0;
    std::size_t bytes_per_entity_ = 44;  // id + 位置/旋转/缩放 + 字段掩码的粗略成本
    std::size_t max_bytes_ = 0;
};

// 先按 rule 过滤，再按优先级从高到低截断（稳定排序，同优先级保持快照顺序），
// 输出仍按原快照顺序排列，便于增量编码。stats 统计输入/输出与截断数量。
struct ReplicationSelectionStats {
    std::size_t filtered_ = 0;   // 相关性过滤后
    std::size_t selected_ = 0;   // 预算截断后
    std::size_t dropped_ = 0;    // 因预算丢弃
};

[[nodiscard]] WorldSnapshot selectReplicationSnapshot(
    const WorldSnapshot& snapshot, const OwnershipTable& ownership,
    const glm::vec3& peer_position, std::uint32_t peer_id, const ReplicationRule& rule,
    const ReplicationBudget& budget, ReplicationSelectionStats* stats = nullptr);

} // namespace ow::net
