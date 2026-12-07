// 复制相关性过滤测试：距离阈值、所有权例外、无限距离、边界与统计。纯 CPU。

#include <ow/net/codec.hpp>
#include <ow/net/delta.hpp>
#include <ow/net/replication.hpp>

#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

ow::net::EntityState makeEntity(std::uint32_t id, float x) {
    ow::net::EntityState entity;
    entity.id_ = id;
    entity.position_ = {x, 0.0f, 0.0f};
    return entity;
}

ow::net::WorldSnapshot makeSnapshot(std::uint32_t tick,
                                    std::vector<ow::net::EntityState> entities) {
    ow::net::WorldSnapshot snapshot;
    snapshot.tick_ = tick;
    snapshot.acknowledged_input_ = tick + 1U;
    snapshot.entities_ = std::move(entities);
    return snapshot;
}

bool contains(const ow::net::WorldSnapshot& snapshot, std::uint32_t id) {
    for (const auto& entity : snapshot.entities_) {
        if (entity.id_ == id) {
            return true;
        }
    }
    return false;
}

} // namespace

int main() {
    using namespace ow::net;

    // 1. 距离 + 所有权例外
    {
        OwnershipTable ownership;
        ownership.setOwner(4, 7);  // peer 7 拥有远处实体
        ownership.setOwner(3, 8);  // 其他客户端拥有中距离实体

        const WorldSnapshot snapshot = makeSnapshot(
            100, {makeEntity(1, 0.0f), makeEntity(2, 5.0f), makeEntity(3, 150.0f),
                  makeEntity(4, 200.0f)});
        ReplicationRule rule;
        rule.max_distance_ = 100.0f;
        ReplicationFilterStats stats;
        const WorldSnapshot filtered =
            filterSnapshotForPeer(snapshot, ownership, {0.0f, 0.0f, 0.0f}, 7, rule, &stats);

        check(filtered.tick_ == 100 && filtered.acknowledged_input_ == 101,
              "过滤保留 tick/ack");
        check(filtered.entities_.size() == 3, "过滤后实体数");
        check(contains(filtered, 1) && contains(filtered, 2), "近处实体保留");
        check(!contains(filtered, 3), "远处非己方实体剔除");
        check(contains(filtered, 4), "远处己方实体保留");
        check(stats.total_ == 4 && stats.relevant_ == 3 && stats.distance_culled_ == 1 &&
                  stats.owner_kept_ == 1,
              "过滤统计");

        // 关闭所有权例外：远处己方实体也剔除
        rule.always_replicate_owned_ = false;
        const WorldSnapshot no_owner =
            filterSnapshotForPeer(snapshot, ownership, {0.0f, 0.0f, 0.0f}, 7, rule);
        check(no_owner.entities_.size() == 2 && !contains(no_owner, 4),
              "关闭所有权例外后按距离剔除");
    }

    // 2. 不限距离（0 / 负数 / NaN）与边界
    {
        OwnershipTable ownership;
        const WorldSnapshot snapshot = makeSnapshot(1, {makeEntity(1, 0.0f), makeEntity(2, 100.0f)});
        ReplicationRule rule;
        rule.max_distance_ = 0.0f;
        check(filterSnapshotForPeer(snapshot, ownership, {}, 1, rule).entities_.size() == 2,
              "距离 0 不限");
        rule.max_distance_ = -5.0f;
        check(filterSnapshotForPeer(snapshot, ownership, {}, 1, rule).entities_.size() == 2,
              "负距离不限");
        rule.max_distance_ = std::numeric_limits<float>::quiet_NaN();
        check(filterSnapshotForPeer(snapshot, ownership, {}, 1, rule).entities_.size() == 2,
              "NaN 距离不限");

        rule.max_distance_ = 100.0f;
        check(filterSnapshotForPeer(snapshot, ownership, {}, 1, rule).entities_.size() == 2,
              "恰好等于距离上限保留");
    rule.max_distance_ = 99.999f;
        check(filterSnapshotForPeer(snapshot, ownership, {}, 1, rule).entities_.size() == 1,
              "略超距离上限剔除");

        // 极端阈值：float 平方会溢出/下溢，double 计算应严格
        rule.max_distance_ = 1e20f;
        check(filterSnapshotForPeer(makeSnapshot(1, {makeEntity(1, 1e30f)}), ownership, {},
                                    1, rule)
                      .entities_.empty(),
              "大阈值下 1e30 距离剔除");
        rule.max_distance_ = 1e-30f;
        check(filterSnapshotForPeer(makeSnapshot(1, {makeEntity(1, 1e-25f)}), ownership, {},
                                    1, rule)
                      .entities_.empty(),
              "小阈值下 1e-25 距离剔除");
        rule.max_distance_ = std::numeric_limits<float>::max();
        check(filterSnapshotForPeer(makeSnapshot(1, {makeEntity(1, 1e30f)}), ownership, {},
                                    1, rule)
                      .entities_.size() == 1,
              "FLT_MAX 阈值保留远实体");
        rule.max_distance_ = std::numeric_limits<float>::infinity();
        check(filterSnapshotForPeer(makeSnapshot(1, {makeEntity(1, 1e30f)}), ownership, {},
                                    1, rule)
                      .entities_.size() == 1,
              "无穷阈值不限距离");
    }

    // 3. 空快照与 peer 位置偏移
    {
        OwnershipTable ownership;
        const WorldSnapshot empty = makeSnapshot(5, {});
        ReplicationRule rule;
        ReplicationFilterStats stats;
        const WorldSnapshot filtered =
            filterSnapshotForPeer(empty, ownership, {100.0f, 0.0f, 0.0f}, 1, rule, &stats);
        check(filtered.entities_.empty() && stats.total_ == 0 && stats.relevant_ == 0,
              "空快照");

        WorldSnapshot snapshot = makeSnapshot(1, {makeEntity(1, 0.0f), makeEntity(2, 0.0f)});
        snapshot.entities_[1].position_ = {1000.0f, 0.0f, 0.0f};
        const WorldSnapshot offset =
            filterSnapshotForPeer(snapshot, ownership, {1000.0f, 0.0f, 0.0f}, 1, rule, nullptr);
        check(offset.entities_.size() == 1 && contains(offset, 2), "按 peer 位置计算距离");
    }

    // 4. 与快照编码/增量组合
    {
        OwnershipTable ownership;
        const WorldSnapshot snapshot =
            makeSnapshot(10, {makeEntity(1, 0.0f), makeEntity(2, 500.0f)});
        ReplicationRule rule;
        rule.max_distance_ = 100.0f;
        const WorldSnapshot filtered =
            filterSnapshotForPeer(snapshot, ownership, {}, 1, rule);
        const auto encoded = encodeSnapshot(filtered);
        const auto decoded = decodeSnapshot(encoded);
        check(decoded.has_value() && decoded->entities_.size() == 1 &&
                  decoded->entities_[0].id_ == 1,
              "过滤后快照可编码解码");

        const SnapshotDelta delta = makeSnapshotDelta(makeSnapshot(9, {}), filtered);
        const auto applied = applySnapshotDelta(makeSnapshot(9, {}), delta);
        check(applied.has_value() && applied->entities_.size() == 1,
              "过滤后快照可做增量");
    }

    // 5. 复制优先级与带宽预算
    {
        OwnershipTable ownership;
        ownership.setOwner(5, 7);  // peer 7 拥有远处实体

        const WorldSnapshot snapshot =
            makeSnapshot(20, {makeEntity(1, 10.0f), makeEntity(2, 1.0f), makeEntity(3, 500.0f),
                              makeEntity(4, 50.0f), makeEntity(5, 300.0f)});
        ReplicationRule rule;
        rule.max_distance_ = 1000.0f;

        const float near_priority =
            replicationPriority(snapshot.entities_[1], ownership, {}, 7, rule);
        const float far_priority =
            replicationPriority(snapshot.entities_[0], ownership, {}, 7, rule);
        const float owned_priority =
            replicationPriority(snapshot.entities_[4], ownership, {}, 7, rule);
        check(near_priority > far_priority, "近处优先级高于远处");
        check(owned_priority > near_priority && owned_priority > 2.0f, "己方实体优先级最高");
        check(near_priority > 0.0f && far_priority > 0.0f, "优先级为正值");

        ReplicationBudget budget;
        budget.max_entities_ = 3;
        ReplicationSelectionStats stats;
        const WorldSnapshot selected = selectReplicationSnapshot(
            snapshot, ownership, {}, 7, rule, budget, &stats);
        check(selected.entities_.size() == 3, "按实体数预算截断");
        // 保留：owned(5) + 最近(2) + 次近(1)
        check(contains(selected, 5) && contains(selected, 2) && contains(selected, 1),
              "预算优先保留己方与近处实体");
        check(!contains(selected, 3) && !contains(selected, 4), "远处实体被预算丢弃");
        check(stats.filtered_ == 5 && stats.selected_ == 3 && stats.dropped_ == 2,
              "预算统计");
        // 输出保持原快照顺序
        bool ordered = true;
        for (std::size_t index = 0; index + 1 < selected.entities_.size(); ++index) {
            ordered = ordered && selected.entities_[index].id_ <
                                     selected.entities_[index + 1].id_;
        }
        check(ordered, "预算截断后保持快照顺序");

        // 字节预算：每实体 44B，允许 2 个
        budget.max_entities_ = 0;
        budget.bytes_per_entity_ = 44;
        budget.max_bytes_ = 100;
        const WorldSnapshot byte_limited =
            selectReplicationSnapshot(snapshot, ownership, {}, 7, rule, budget, nullptr);
        check(byte_limited.entities_.size() == 2, "按字节预算截断");

        // 0 = 不限
        budget.max_bytes_ = 0;
        budget.max_entities_ = 0;
        const WorldSnapshot unlimited =
            selectReplicationSnapshot(snapshot, ownership, {}, 7, rule, budget, nullptr);
        check(unlimited.entities_.size() == 5, "预算 0 不限");

        // 先相关性过滤再预算：距离外的实体不占预算
        rule.max_distance_ = 200.0f;  // 保留 1/2/4/5，剔除 3
        budget.max_entities_ = 3;
        const WorldSnapshot filtered_then_budget =
            selectReplicationSnapshot(snapshot, ownership, {}, 7, rule, budget, nullptr);
        check(filtered_then_budget.entities_.size() == 3 &&
                  !contains(filtered_then_budget, 3),
              "先相关性后预算");
    }

    // 6. 多客户端复制路由
    {
        OwnershipTable ownership;
        const WorldSnapshot snapshot =
            makeSnapshot(30, {makeEntity(1, 0.0f), makeEntity(2, 10.0f), makeEntity(3, 100.0f),
                              makeEntity(4, 110.0f), makeEntity(5, -80.0f)});
        ReplicationRule rule;
        rule.max_distance_ = 50.0f;

        ReplicationRouter router;
        router.addPeer(7);
        router.addPeer(8);
        router.addPeer(7);  // 重复添加幂等
        check(router.peerCount() == 2, "路由 peer 数量");
        router.setPeerPosition(7, {0.0f, 0.0f, 0.0f});
        router.setPeerPosition(8, {100.0f, 0.0f, 0.0f});
        ReplicationBudget small;
        small.max_entities_ = 2;
        router.setPeerBudget(7, small);

        const auto snapshots = router.buildSnapshots(snapshot, ownership, rule);
        check(snapshots.size() == 2, "每 peer 一份快照");
        const auto find_peer = [&snapshots](std::uint32_t id) -> const PeerSnapshot* {
            for (const auto& entry : snapshots) {
                if (entry.peer_id_ == id) {
                    return &entry;
                }
            }
            return nullptr;
        };
        const PeerSnapshot* peer7 = find_peer(7);
        const PeerSnapshot* peer8 = find_peer(8);
        check(peer7 != nullptr && peer7->snapshot_.entities_.size() == 2,
              "peer7 预算截断");
        check(peer7 != nullptr && contains(peer7->snapshot_, 1) && contains(peer7->snapshot_, 2),
              "peer7 看到近处实体");
        check(peer8 != nullptr && peer8->snapshot_.entities_.size() == 2 &&
                  contains(peer8->snapshot_, 3) && contains(peer8->snapshot_, 4),
              "peer8 看到自身附近实体");

        // 位置/预算更新与移除
        router.setPeerPosition(7, {100.0f, 0.0f, 0.0f});
        router.setPeerBudget(7, ReplicationBudget{});
        const auto updated = router.buildSnapshots(snapshot, ownership, rule);
        const auto find_updated = [&updated](std::uint32_t id) -> const PeerSnapshot* {
            for (const auto& entry : updated) {
                if (entry.peer_id_ == id) {
                    return &entry;
                }
            }
            return nullptr;
        };
        const PeerSnapshot* moved = find_updated(7);
        check(moved != nullptr && contains(moved->snapshot_, 3) && !contains(moved->snapshot_, 1),
              "peer 位置更新后视图变化");
        check(router.peerBudget(7).max_entities_ == 0, "预算重置");
        check(router.peerBudget(999).max_entities_ == 0, "未知 peer 返回默认预算");
        router.removePeer(8);
        check(router.peerCount() == 1 && router.buildSnapshots(snapshot, ownership, rule).size() == 1,
              "移除 peer");
    }

    if (g_failures == 0) {
        std::printf("[OK] 复制相关性：距离/所有权/无限制/边界/统计/编码\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项失败\n", g_failures);
    return 1;
}
