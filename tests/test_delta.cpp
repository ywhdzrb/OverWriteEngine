// 快照增量测试：差分/应用、字段掩码、出生/销毁、编码解码、畸形包拒绝、
// 带宽对比与随机往返。纯 CPU，不创建窗口/网络。

#include <ow/net/codec.hpp>
#include <ow/net/delta.hpp>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <unordered_map>
#include <vector>

#include <glm/gtc/quaternion.hpp>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

ow::net::EntityState makeEntity(std::uint32_t id, const glm::vec3& position,
                                const glm::quat& rotation = glm::quat{1.0f, 0.0f, 0.0f, 0.0f},
                                const glm::vec3& scale = glm::vec3{1.0f}) {
    ow::net::EntityState entity;
    entity.id_ = id;
    entity.position_ = position;
    entity.rotation_ = rotation;
    entity.scale_ = scale;
    return entity;
}

ow::net::WorldSnapshot makeSnapshot(std::uint32_t tick, std::uint32_t ack,
                                    std::vector<ow::net::EntityState> entities) {
    ow::net::WorldSnapshot snapshot;
    snapshot.tick_ = tick;
    snapshot.acknowledged_input_ = ack;
    snapshot.entities_ = std::move(entities);
    return snapshot;
}

const ow::net::EntityDelta* findChange(const ow::net::SnapshotDelta& delta, std::uint32_t id) {
    for (const auto& entity : delta.changed_) {
        if (entity.id_ == id) {
            return &entity;
        }
    }
    return nullptr;
}

bool sameVec3(const glm::vec3& a, const glm::vec3& b) {
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

bool sameQuat(const glm::quat& a, const glm::quat& b) {
    return a.w == b.w && a.x == b.x && a.y == b.y && a.z == b.z;
}

bool sameEntity(const ow::net::EntityState& a, const ow::net::EntityState& b) {
    return a.id_ == b.id_ && sameVec3(a.position_, b.position_) &&
           sameQuat(a.rotation_, b.rotation_) && sameVec3(a.scale_, b.scale_);
}

bool sameSnapshotByMap(const ow::net::WorldSnapshot& a, const ow::net::WorldSnapshot& b) {
    if (a.tick_ != b.tick_ || a.acknowledged_input_ != b.acknowledged_input_ ||
        a.entities_.size() != b.entities_.size()) {
        return false;
    }
    std::unordered_map<std::uint32_t, const ow::net::EntityState*> map;
    for (const auto& entity : a.entities_) {
        map.emplace(entity.id_, &entity);
    }
    for (const auto& entity : b.entities_) {
        const auto found = map.find(entity.id_);
        if (found == map.end() || !sameEntity(*found->second, entity)) {
            return false;
        }
    }
    return true;
}

void putU32(std::vector<std::byte>& data, std::size_t offset, std::uint32_t value) {
    data[offset] = static_cast<std::byte>(value & 0xFFU);
    data[offset + 1] = static_cast<std::byte>((value >> 8U) & 0xFFU);
    data[offset + 2] = static_cast<std::byte>((value >> 16U) & 0xFFU);
    data[offset + 3] = static_cast<std::byte>((value >> 24U) & 0xFFU);
}

} // namespace

int main() {
    using namespace ow::net;

    const glm::quat turn_90 =
        glm::angleAxis(glm::radians(90.0f), glm::vec3{0.0f, 1.0f, 0.0f});

    // 1. 无变化差分与带 tick/ack 的应用
    {
        const WorldSnapshot base = makeSnapshot(100, 10, {makeEntity(1, {1.0f, 2.0f, 3.0f}),
                                                          makeEntity(2, {4.0f, 5.0f, 6.0f})});
        const WorldSnapshot next = makeSnapshot(101, 11, base.entities_);
        const SnapshotDelta delta = makeSnapshotDelta(base, next);
        check(delta.changed_.empty() && delta.removed_.empty(), "无变化差分为空");
        const auto applied = applySnapshotDelta(base, delta);
        check(applied.has_value() && applied->tick_ == 101 &&
                  applied->acknowledged_input_ == 11 && sameSnapshotByMap(*applied, next),
              "无变化差分应用");
        check(encodeSnapshotDelta(delta).size() == 28U, "空差分编码长度");
    }

    // 2. 字段掩码、出生、销毁
    {
        WorldSnapshot base = makeSnapshot(200, 20, {makeEntity(1, {0.0f, 0.0f, 0.0f}),
                                                    makeEntity(2, {1.0f, 0.0f, 0.0f}),
                                                    makeEntity(3, {2.0f, 0.0f, 0.0f})});
        WorldSnapshot next = makeSnapshot(201, 21, {makeEntity(1, {5.0f, 0.0f, 0.0f}),
                                                    makeEntity(2, {1.0f, 0.0f, 0.0f}, turn_90,
                                                               {2.0f, 2.0f, 2.0f}),
                                                    makeEntity(4, {9.0f, 0.0f, 0.0f})});
        const SnapshotDelta delta = makeSnapshotDelta(base, next);
        check(delta.base_tick_ == 200 && delta.tick_ == 201, "差分 tick");
        check(delta.changed_.size() == 3, "差分变更数量");
        const EntityDelta* move = findChange(delta, 1);
        const EntityDelta* rotate = findChange(delta, 2);
        const EntityDelta* spawn = findChange(delta, 4);
        check(move != nullptr && move->changed_ == kEntityFieldPosition, "位置掩码");
        check(rotate != nullptr &&
                  rotate->changed_ == (kEntityFieldRotation | kEntityFieldScale),
              "旋转+缩放掩码");
        check(spawn != nullptr && spawn->changed_ == kEntityFieldAll, "出生全字段");
        check(delta.removed_.size() == 1 && delta.removed_[0] == 3, "销毁列表");

        const auto applied = applySnapshotDelta(base, delta);
        check(applied.has_value() && sameSnapshotByMap(*applied, next), "差分应用结果");
        check(applied.has_value() && applied->entities_[0].id_ == 1 &&
                  applied->entities_[1].id_ == 2 && applied->entities_[2].id_ == 4,
              "应用顺序：基线顺序 + 出生追加");

        const auto encoded = encodeSnapshotDelta(delta);
        const auto decoded = decodeSnapshotDelta(encoded);
        check(decoded.has_value(), "差分编码解码");
        const auto roundtrip = decoded.has_value() ? applySnapshotDelta(base, *decoded)
                                                   : std::nullopt;
        check(roundtrip.has_value() && sameSnapshotByMap(*roundtrip, next),
              "编码解码后应用");

        const std::size_t full_bytes = encodeSnapshot(next).size();
        check(encoded.size() < full_bytes, "差分小于全量");
    }

    // 3. 带宽：200 个实体只动 2 个
    {
        std::vector<EntityState> base_entities;
        std::vector<EntityState> next_entities;
        base_entities.reserve(200);
        next_entities.reserve(200);
        for (std::uint32_t id = 1; id <= 200; ++id) {
            base_entities.push_back(makeEntity(
                id, {static_cast<float>(id), 0.0f, 0.0f}));
            next_entities.push_back(base_entities.back());
        }
        next_entities[3].position_.y = 1.0f;
        next_entities[150].scale_.x = 2.0f;
        const WorldSnapshot base = makeSnapshot(300, 0, std::move(base_entities));
        const WorldSnapshot next = makeSnapshot(301, 0, std::move(next_entities));
        const SnapshotDelta delta = makeSnapshotDelta(base, next);
        const auto encoded = encodeSnapshotDelta(delta);
        check(encoded.size() < 120U, "差分带宽远小于全量");
        check(encodeSnapshot(next).size() > 8000U, "全量带宽对照");
        const auto decoded = decodeSnapshotDelta(encoded);
        check(decoded.has_value() && applySnapshotDelta(base, *decoded).has_value(),
              "带宽场景往返");
    }

    // 4. 畸形包解码拒绝
    {
        const WorldSnapshot base = makeSnapshot(400, 0, {makeEntity(1, {0.0f, 0.0f, 0.0f})});
        const WorldSnapshot next = makeSnapshot(401, 0, {makeEntity(1, {1.0f, 0.0f, 0.0f})});
        const std::vector<std::byte> valid = encodeSnapshotDelta(makeSnapshotDelta(base, next));
        check(valid.size() == 28U + 8U + 12U, "单位置变更编码长度");

        std::vector<std::byte> bad = valid;
        bad.pop_back();
        check(!decodeSnapshotDelta(bad).has_value(), "截断包拒绝");

        bad = valid;
        bad[0] = std::byte{0};
        check(!decodeSnapshotDelta(bad).has_value(), "坏 magic 拒绝");

        bad = valid;
        bad[4] = std::byte{2};
        check(!decodeSnapshotDelta(bad).has_value(), "坏版本拒绝");

        bad = valid;
        putU32(bad, 20, 0xFFFFFFFFU);
        check(!decodeSnapshotDelta(bad).has_value(), "变更数超限拒绝");

        bad = valid;
        bad[32] = std::byte{0};
        check(!decodeSnapshotDelta(bad).has_value(), "空掩码拒绝");

        bad = valid;
        bad[32] = std::byte{8};
        check(!decodeSnapshotDelta(bad).has_value(), "越界掩码拒绝");

        bad = valid;
        bad[33] = std::byte{1};
        check(!decodeSnapshotDelta(bad).has_value(), "非零对齐字节拒绝");

        bad = valid;
        putU32(bad, 36, 0x7FC00000U);
        check(!decodeSnapshotDelta(bad).has_value(), "NaN 位置拒绝");

        bad = valid;
        bad.push_back(std::byte{0});
        check(!decodeSnapshotDelta(bad).has_value(), "尾随字节拒绝");

        // 两条变更包：把第二个实体 ID 改成第一个，解码必须拒绝重复
        SnapshotDelta two_changes;
        two_changes.base_tick_ = 400;
        two_changes.changed_.push_back(
            {.id_ = 1, .changed_ = kEntityFieldPosition, .position_ = {1.0f, 0.0f, 0.0f}});
        two_changes.changed_.push_back(
            {.id_ = 2, .changed_ = kEntityFieldPosition, .position_ = {2.0f, 0.0f, 0.0f}});
        std::vector<std::byte> duplicate = encodeSnapshotDelta(two_changes);
        for (std::size_t i = 0; i < 4U; ++i) {
            duplicate[48U + i] = duplicate[28U + i];
        }
        check(!decodeSnapshotDelta(duplicate).has_value(), "重复变更 ID 拒绝");

        // 变更 + 删除重叠
        SnapshotDelta overlap;
        overlap.base_tick_ = 400;
        overlap.changed_.push_back(
            {.id_ = 1, .changed_ = kEntityFieldPosition, .position_ = {1.0f, 0.0f, 0.0f}});
        overlap.removed_.push_back(2);
        std::vector<std::byte> overlap_bytes = encodeSnapshotDelta(overlap);
        for (std::size_t i = 0; i < 4U; ++i) {
            overlap_bytes[48U + i] = overlap_bytes[28U + i];
        }
        check(!decodeSnapshotDelta(overlap_bytes).has_value(), "变更/删除重叠拒绝");

        // 删除列表重复
        SnapshotDelta duplicate_removed;
        duplicate_removed.base_tick_ = 400;
        duplicate_removed.removed_ = {2, 3};
        std::vector<std::byte> removed_bytes = encodeSnapshotDelta(duplicate_removed);
        for (std::size_t i = 0; i < 4U; ++i) {
            removed_bytes[32U + i] = removed_bytes[28U + i];
        }
        check(!decodeSnapshotDelta(removed_bytes).has_value(), "重复删除 ID 拒绝");
    }

    // 5. 重复/重叠 ID 与 apply 失败路径
    {
        SnapshotDelta delta;
        delta.base_tick_ = 1;
        delta.changed_.push_back({.id_ = 7, .changed_ = kEntityFieldPosition});
        delta.changed_.push_back({.id_ = 7, .changed_ = kEntityFieldScale});
        bool threw = false;
        try {
            (void)encodeSnapshotDelta(delta);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "编码拒绝重复变更 ID");

        delta.removed_.push_back(7);
        const WorldSnapshot base = makeSnapshot(1, 0, {});
        check(!applySnapshotDelta(base, delta).has_value(), "apply 拒绝变更/删除重叠");

        SnapshotDelta spawn_only_position;
        spawn_only_position.base_tick_ = 1;
        spawn_only_position.changed_.push_back(
            {.id_ = 8, .changed_ = kEntityFieldPosition, .position_ = {1.0f, 0.0f, 0.0f}});
        check(!applySnapshotDelta(base, spawn_only_position).has_value(),
              "apply 拒绝缺全字段的出生");

        SnapshotDelta remove_missing;
        remove_missing.base_tick_ = 1;
        remove_missing.removed_.push_back(9);
        check(!applySnapshotDelta(base, remove_missing).has_value(),
              "apply 拒绝删除不存在实体");

        const WorldSnapshot other_base = makeSnapshot(2, 0, {});
        SnapshotDelta empty;
        empty.base_tick_ = 1;
        check(!applySnapshotDelta(other_base, empty).has_value(), "apply 拒绝基线 tick 不匹配");

        SnapshotDelta nan_delta;
        nan_delta.base_tick_ = 1;
        EntityDelta nan_entity;
        nan_entity.id_ = 1;
        nan_entity.changed_ = kEntityFieldPosition;
        nan_entity.position_.x = std::numeric_limits<float>::quiet_NaN();
        nan_delta.changed_.push_back(nan_entity);
        threw = false;
        try {
            (void)encodeSnapshotDelta(nan_delta);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "编码拒绝非有限值");
        check(!applySnapshotDelta(makeSnapshot(1, 0, {makeEntity(1, {})}), nan_delta).has_value(),
              "apply 拒绝非有限值");

        // 基线 ID 重复：make 抛异常，apply 返回 nullopt
        const WorldSnapshot duplicate_base =
            makeSnapshot(1, 0, {makeEntity(1, {}), makeEntity(1, {})});
        threw = false;
        try {
            (void)makeSnapshotDelta(duplicate_base, makeSnapshot(2, 0, {}));
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "make 拒绝基线重复 ID");
        SnapshotDelta duplicate_base_delta;
        duplicate_base_delta.base_tick_ = 1;
        check(!applySnapshotDelta(duplicate_base, duplicate_base_delta).has_value(),
              "apply 拒绝基线重复 ID");

        // 1488 个全字段出生超过单包 65507B，必须拒绝而不是发出超大包
        SnapshotDelta huge_spawn;
        huge_spawn.base_tick_ = 1;
        for (std::uint32_t id = 1; id <= kMaxSnapshotDeltaEntities; ++id) {
            huge_spawn.changed_.push_back(
                {.id_ = id, .changed_ = kEntityFieldAll});
        }
        threw = false;
        try {
            (void)encodeSnapshotDelta(huge_spawn);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "超大出生包拒绝");
    }

    // 6. 随机往返
    {
        std::uint32_t state = 0x12345678U;
        auto random01 = [&state] {
            state = state * 1664525U + 1013904223U;
            return static_cast<float>(state >> 8U) * (1.0f / 16777216.0f);
        };
        bool random_ok = true;
        for (int round = 0; round < 100; ++round) {
            std::vector<EntityState> base_entities;
            for (std::uint32_t id = 1; id <= 20; ++id) {
                base_entities.push_back(makeEntity(
                    id, {random01(), random01(), random01()}, glm::quat{1.0f, 0.0f, 0.0f, 0.0f},
                    {random01() + 0.1f, random01() + 0.1f, random01() + 0.1f}));
            }
            std::vector<EntityState> next_entities;
            for (EntityState entity : base_entities) {
                if (random01() < 0.2f) {
                    continue;  // 销毁
                }
                if (random01() < 0.5f) {
                    entity.position_.x += random01();
                }
                if (random01() < 0.3f) {
                    entity.rotation_ =
                        glm::angleAxis(random01() * 3.0f, glm::vec3{0.0f, 1.0f, 0.0f});
                }
                if (random01() < 0.3f) {
                    entity.scale_.y += random01();
                }
                next_entities.push_back(entity);
            }
            if (random01() < 0.7f) {
                next_entities.push_back(makeEntity(
                    100U + static_cast<std::uint32_t>(round), {random01(), 0.0f, random01()}));
            }
            const WorldSnapshot base = makeSnapshot(1000U + round, round, std::move(base_entities));
            const WorldSnapshot next =
                makeSnapshot(1001U + round, round + 1, std::move(next_entities));
            const SnapshotDelta delta = makeSnapshotDelta(base, next);
            const auto applied = applySnapshotDelta(base, delta);
            const auto encoded = encodeSnapshotDelta(delta);
            const auto decoded = decodeSnapshotDelta(encoded);
            const auto wire_applied = decoded.has_value() ? applySnapshotDelta(base, *decoded)
                                                          : std::nullopt;
            if (!applied.has_value() || !sameSnapshotByMap(*applied, next) ||
                !wire_applied.has_value() || !sameSnapshotByMap(*wire_applied, next)) {
                random_ok = false;
                break;
            }
        }
        check(random_ok, "随机往返");
    }

    if (g_failures == 0) {
        std::printf("[OK] 快照增量：差分/出生销毁/编解码/带宽/畸形拒绝\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项失败\n", g_failures);
    return 1;
}
