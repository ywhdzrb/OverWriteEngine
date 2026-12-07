// 实体所有权与生命周期事件测试：归属表写权限、快照差异事件、编码解码与
// 畸形包拒绝。纯 CPU，不创建窗口/网络。

#include <ow/net/ownership.hpp>

#include <cstdio>
#include <cstddef>
#include <stdexcept>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

ow::net::EntityState makeEntity(std::uint32_t id) {
    ow::net::EntityState entity;
    entity.id_ = id;
    return entity;
}

ow::net::WorldSnapshot makeSnapshot(std::uint32_t tick, std::vector<std::uint32_t> ids) {
    ow::net::WorldSnapshot snapshot;
    snapshot.tick_ = tick;
    snapshot.entities_.reserve(ids.size());
    for (const std::uint32_t id : ids) {
        snapshot.entities_.push_back(makeEntity(id));
    }
    return snapshot;
}

bool sameEvent(const ow::net::EntityEvent& event, ow::net::EntityEventKind kind,
               std::uint32_t id, std::uint32_t owner) {
    return event.kind_ == kind && event.entity_id_ == id && event.owner_ == owner;
}

} // namespace

int main() {
    using ow::net::EntityEvent;
    using ow::net::EntityEventBatch;
    using ow::net::EntityEventKind;
    using ow::net::kServerPeer;
    using ow::net::OwnershipTable;

    // 1. 归属表：分配/换手/写权限/删除
    {
        OwnershipTable table;
        check(table.empty() && table.size() == 0, "空表");
        check(!table.ownerOf(1).has_value(), "未登记实体无 owner");
        check(table.canWrite(1, kServerPeer), "服务器可写未登记实体");
        check(!table.canWrite(1, 2), "客户端不可写未登记实体");

        check(table.setOwner(1, 2), "首次分配返回变化");
        check(table.size() == 1 && !table.empty(), "分配后表大小");
        check(table.ownerOf(1).value_or(0) == 2, "owner 查询");
        check(table.isOwnedBy(1, 2) && !table.isOwnedBy(1, 3), "isOwnedBy");
        check(table.canWrite(1, 2), "owner 可写");
        check(!table.canWrite(1, 3), "非 owner 不可写");
        check(table.canWrite(1, kServerPeer), "服务器可写已登记实体");

        check(!table.setOwner(1, 2), "同 owner 重复设置返回不变");
        check(table.setOwner(1, 3), "换手返回变化");
        check(table.ownerOf(1).value_or(0) == 3 && !table.canWrite(1, 2), "换手后写权限转移");

        check(table.removeEntity(1), "删除登记实体");
        check(!table.removeEntity(1), "重复删除");
        check(!table.ownerOf(1).has_value(), "删除后无 owner");
        check(!table.canWrite(1, 2), "删除后客户端不可写");

        table.setOwner(10, 1);
        table.setOwner(11, 2);
        check(table.size() == 2, "多实体登记");
        table.clear();
        check(table.empty(), "clear 清空");
    }

    // 2. 快照差异 → 生命周期事件
    {
        OwnershipTable ownership;
        ownership.setOwner(3, 7);

        const auto previous = makeSnapshot(10, {1, 2, 3});
        const auto current = makeSnapshot(11, {3, 4, 5});
        const std::vector<EntityEvent> events = ow::net::makeEntityEvents(previous, current, ownership);
        check(events.size() == 4, "事件数量（2 出生 + 2 销毁）");
        check(sameEvent(events[0], EntityEventKind::Spawned, 4, kServerPeer), "出生事件顺序与默认 owner");
        check(sameEvent(events[1], EntityEventKind::Spawned, 5, kServerPeer), "第二出生事件");
        check(sameEvent(events[2], EntityEventKind::Destroyed, 1, kServerPeer), "销毁事件顺序");
        check(sameEvent(events[3], EntityEventKind::Destroyed, 2, kServerPeer), "第二销毁事件");

        // 共同实体不产生事件；登记 owner 的出生实体带上 owner
        ownership.setOwner(4, 9);
        const std::vector<EntityEvent> with_owner =
            ow::net::makeEntityEvents(makeSnapshot(1, {9}),
                                      makeSnapshot(2, {4, 9}), ownership);
        check(with_owner.size() == 1, "共同实体无事件");
        check(sameEvent(with_owner[0], EntityEventKind::Spawned, 4, 9), "出生事件携带 owner");

        check(ow::net::makeEntityEvents(makeSnapshot(1, {}), makeSnapshot(2, {}), ownership).empty(),
              "空快照无事件");

        bool threw = false;
        try {
            (void)ow::net::makeEntityEvents(makeSnapshot(1, {1, 1}), makeSnapshot(2, {}), ownership);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "前一快照重复 ID 抛异常");

        threw = false;
        try {
            (void)ow::net::makeEntityEvents(makeSnapshot(1, {}), makeSnapshot(2, {2, 2}), ownership);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "当前快照重复 ID 抛异常");
    }

    // 3. 事件编码解码往返
    {
        EntityEventBatch batch;
        batch.tick_ = 12345;
        batch.events_.push_back({EntityEventKind::Spawned, 1, 7});
        batch.events_.push_back({EntityEventKind::Destroyed, 2, kServerPeer});
        batch.events_.push_back({EntityEventKind::Spawned, 3, kServerPeer});

        const std::vector<std::byte> encoded = ow::net::encodeEntityEvents(batch);
        check(encoded.size() == 12 + 3 * 9, "编码长度 12 + 9N");
        const auto decoded = ow::net::decodeEntityEvents(encoded);
        check(decoded.has_value(), "往返解码成功");
        if (decoded.has_value()) {
            check(decoded->tick_ == 12345 && decoded->events_.size() == 3, "往返 tick/数量");
            check(sameEvent(decoded->events_[0], EntityEventKind::Spawned, 1, 7), "往返出生事件");
            check(sameEvent(decoded->events_[1], EntityEventKind::Destroyed, 2, kServerPeer),
                  "往返销毁事件");
            check(sameEvent(decoded->events_[2], EntityEventKind::Spawned, 3, kServerPeer),
                  "往返第二出生事件");
        }

        EntityEventBatch empty;
        empty.tick_ = 99;
        const std::vector<std::byte> empty_encoded = ow::net::encodeEntityEvents(empty);
        check(empty_encoded.size() == 12, "空事件编码长度");
        const auto empty_decoded = ow::net::decodeEntityEvents(empty_encoded);
        check(empty_decoded.has_value() && empty_decoded->events_.empty() &&
                  empty_decoded->tick_ == 99,
              "空事件往返");

        // 上限内最大包
        EntityEventBatch full;
        full.tick_ = 1;
        for (std::uint32_t index = 0; index < ow::net::kMaxEntityEvents; ++index) {
            full.events_.push_back({EntityEventKind::Spawned, index + 1U, index});
        }
        const std::vector<std::byte> full_encoded = ow::net::encodeEntityEvents(full);
        check(full_encoded.size() == 12 + ow::net::kMaxEntityEvents * 9, "满事件包长度");
        check(full_encoded.size() <= 1024, "满事件包适配可靠通道");
        const auto full_decoded = ow::net::decodeEntityEvents(full_encoded);
        check(full_decoded.has_value() && full_decoded->events_.size() == ow::net::kMaxEntityEvents,
              "满事件包往返");

        // 编码拒绝
        EntityEventBatch too_many = full;
        too_many.events_.push_back({EntityEventKind::Spawned, 9999, kServerPeer});
        bool threw = false;
        try {
            (void)ow::net::encodeEntityEvents(too_many);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "超过事件上限抛异常");

        EntityEventBatch duplicate;
        duplicate.events_.push_back({EntityEventKind::Spawned, 1, kServerPeer});
        duplicate.events_.push_back({EntityEventKind::Destroyed, 1, kServerPeer});
        threw = false;
        try {
            (void)ow::net::encodeEntityEvents(duplicate);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "重复事件 ID 抛异常");

        EntityEventBatch bad_destroy;
        bad_destroy.events_.push_back({EntityEventKind::Destroyed, 1, 5});
        threw = false;
        try {
            (void)ow::net::encodeEntityEvents(bad_destroy);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "销毁事件携带 owner 抛异常");

        EntityEventBatch bad_kind;
        bad_kind.events_.push_back(
            {static_cast<EntityEventKind>(9), 1, kServerPeer});
        threw = false;
        try {
            (void)ow::net::encodeEntityEvents(bad_kind);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "未知事件类型抛异常");
    }

    // 4. 畸形包拒绝
    {
        EntityEventBatch batch;
        batch.tick_ = 1;
        batch.events_.push_back({EntityEventKind::Spawned, 1, 2});
        const std::vector<std::byte> good = ow::net::encodeEntityEvents(batch);

        check(!ow::net::decodeEntityEvents(std::span<const std::byte>{}).has_value(),
              "空包拒绝");

        std::vector<std::byte> truncated = good;
        truncated.pop_back();
        check(!ow::net::decodeEntityEvents(truncated).has_value(), "截断包拒绝");

        std::vector<std::byte> bad_magic = good;
        bad_magic[0] = std::byte{0x00};
        check(!ow::net::decodeEntityEvents(bad_magic).has_value(), "错魔数拒绝");

        std::vector<std::byte> bad_version = good;
        bad_version[4] = std::byte{0x09};
        check(!ow::net::decodeEntityEvents(bad_version).has_value(), "错版本拒绝");

        std::vector<std::byte> bad_count = good;
        bad_count[6] = std::byte{0xFF};
        bad_count[7] = std::byte{0xFF};
        check(!ow::net::decodeEntityEvents(bad_count).has_value(), "超上限 count 拒绝");

        std::vector<std::byte> bad_kind = good;
        bad_kind[12] = std::byte{0x07};
        check(!ow::net::decodeEntityEvents(bad_kind).has_value(), "未知 kind 拒绝");

        std::vector<std::byte> bad_owner = good;
        // 改成 Destroyed 并写入非零 owner
        bad_owner[12] = std::byte{0x01};
        bad_owner[17] = std::byte{0x05};
        check(!ow::net::decodeEntityEvents(bad_owner).has_value(), "销毁事件非零 owner 拒绝");

        // 重复 ID：把第二条事件 id 改成与第一条相同
        EntityEventBatch two;
        two.events_.push_back({EntityEventKind::Spawned, 1, kServerPeer});
        two.events_.push_back({EntityEventKind::Spawned, 2, kServerPeer});
        std::vector<std::byte> duplicated = ow::net::encodeEntityEvents(two);
        duplicated[22] = duplicated[13];
        duplicated[23] = duplicated[14];
        duplicated[24] = duplicated[15];
        duplicated[25] = duplicated[16];
        check(!ow::net::decodeEntityEvents(duplicated).has_value(), "重复 ID 拒绝");

        // 额外尾部字节
        std::vector<std::byte> extended = good;
        extended.push_back(std::byte{0x00});
        check(!ow::net::decodeEntityEvents(extended).has_value(), "多余尾部拒绝");
    }

    if (g_failures == 0) {
        std::printf("[OK] 实体所有权：归属/写权限/生命周期事件/编解码/畸形拒绝\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项失败\n", g_failures);
    return 1;
}
