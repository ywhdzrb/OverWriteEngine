// 实体所有权与生命周期事件：服务器权威分配实体归属、校验客户端写权限，
// 并把前后快照之间的实体出现/消失转成显式事件（对标 UE 的 actor ownership
// 与 replication 生命周期通知）。
// 只提供数据层；事件如何驱动音效/UI/销毁逻辑由应用决定。
// 线程安全：无（服务器/客户端各自在主线程使用）。

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

#include "ow/net/types.hpp"

namespace ow::net {

// peer 0 保留给服务器，客户端从 1 开始。
inline constexpr std::uint32_t kServerPeer = 0U;
// 可靠通道 payload 上限 1024B（22B 头 + 数据），事件包按整包控制在其内。
inline constexpr std::size_t kMaxEntityEvents = 100U;

// 实体归属表：entity id -> peer id。
// 未登记的实体不归属任何客户端；服务器对一切实体有写权限。
class OwnershipTable {
public:
    // 分配/换手 owner；返回 true = 发生了新分配或换手，同 owner 重复设置返回 false。
    bool setOwner(std::uint32_t entity_id, std::uint32_t peer_id);
    // 查询 owner；实体未登记返回 nullopt。
    [[nodiscard]] std::optional<std::uint32_t> ownerOf(std::uint32_t entity_id) const;
    [[nodiscard]] bool isOwnedBy(std::uint32_t entity_id, std::uint32_t peer_id) const;
    // 客户端写权限：服务器永远允许；客户端只能写自己拥有的实体。
    [[nodiscard]] bool canWrite(std::uint32_t entity_id, std::uint32_t peer_id) const;
    // 移除登记；返回 true = 此前存在。
    bool removeEntity(std::uint32_t entity_id);
    [[nodiscard]] std::size_t size() const noexcept;
    [[nodiscard]] bool empty() const noexcept;
    void clear() noexcept;

private:
    std::unordered_map<std::uint32_t, std::uint32_t> owners_;
};

enum class EntityEventKind : std::uint8_t {
    Spawned = 0U,
    Destroyed = 1U,
};

struct EntityEvent {
    EntityEventKind kind_ = EntityEventKind::Spawned;
    std::uint32_t entity_id_ = 0U;
    std::uint32_t owner_ = kServerPeer;  // 仅 Spawned 有效，Destroyed 必须为 kServerPeer
};

struct EntityEventBatch {
    std::uint32_t tick_ = 0U;
    std::vector<EntityEvent> events_;
};

// 比较前后两个快照的实体集合：新出现的实体产生 Spawned（owner 取自 ownership，
// 未登记视为服务器），消失的实体产生 Destroyed。顺序为 Spawned（按 current 顺序）
// 在前、Destroyed（按 previous 顺序）在后。
// 任一快照内实体 ID 重复时抛 std::invalid_argument。
[[nodiscard]] std::vector<EntityEvent> makeEntityEvents(const WorldSnapshot& previous,
                                                        const WorldSnapshot& current,
                                                        const OwnershipTable& ownership);

// 固定小端布局：magic(4) + version(2) + count(2) + tick(4) + count * 9B
// （kind 1B + entity_id 4B + owner 4B）。
// 超过 kMaxEntityEvents、重复实体、未知 kind、Destroyed 携带非零 owner 时抛
// std::invalid_argument；空事件列表允许编码。
[[nodiscard]] std::vector<std::byte> encodeEntityEvents(const EntityEventBatch& batch);
// 畸形包（长度/魔数/版本/上限/未知 kind/重复 ID/非法 owner）返回 nullopt。
[[nodiscard]] std::optional<EntityEventBatch> decodeEntityEvents(
    std::span<const std::byte> data);

} // namespace ow::net
