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

    if (g_failures == 0) {
        std::printf("[OK] 复制相关性：距离/所有权/无限制/边界/统计/编码\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项失败\n", g_failures);
    return 1;
}
