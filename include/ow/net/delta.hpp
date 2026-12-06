// 快照增量：以某个基线快照为参照，只传输变化的实体字段与删除的实体。
// 出生 = 基线中不存在且带全部字段；销毁 = removed_ 列表。
// 编码为固定小端布局，解码严格校验长度/掩码/重复/有限值。
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "ow/net/types.hpp"

namespace ow::net {

inline constexpr std::uint32_t kMaxSnapshotDeltaEntities = 1488;
inline constexpr std::uint8_t kEntityFieldPosition = 1U << 0U;
inline constexpr std::uint8_t kEntityFieldRotation = 1U << 1U;
inline constexpr std::uint8_t kEntityFieldScale = 1U << 2U;
inline constexpr std::uint8_t kEntityFieldAll =
    kEntityFieldPosition | kEntityFieldRotation | kEntityFieldScale;

// changed_ 中未置位的字段在 apply 时保持基线值；新增实体必须带 kEntityFieldAll。
struct EntityDelta {
    std::uint32_t id_ = 0;
    std::uint8_t changed_ = 0;
    glm::vec3 position_{0.0f};
    glm::quat rotation_{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 scale_{1.0f};
};

struct SnapshotDelta {
    std::uint32_t base_tick_ = 0;
    std::uint32_t tick_ = 0;
    std::uint32_t acknowledged_input_ = 0;
    std::vector<EntityDelta> changed_;
    std::vector<std::uint32_t> removed_;
};

// 比较 base/next 生成增量：next 中新增实体为全字段，缺少的实体进 removed_。
// base/next 中实体 ID 重复时抛 std::invalid_argument。
[[nodiscard]] SnapshotDelta makeSnapshotDelta(const WorldSnapshot& base,
                                              const WorldSnapshot& next);

// 把增量应用到基线快照。基线 tick 必须等于 delta.base_tick_；delta 自身不一致
// （新增实体缺字段、删除不存在实体、重复 ID）返回 nullopt。
[[nodiscard]] std::optional<WorldSnapshot> applySnapshotDelta(const WorldSnapshot& base,
                                                              const SnapshotDelta& delta);

// 固定小端编码；非法 delta（重复/重叠 ID、空掩码、非有限浮点、超上限）抛
// std::invalid_argument。
[[nodiscard]] std::vector<std::byte> encodeSnapshotDelta(const SnapshotDelta& delta);
[[nodiscard]] std::optional<SnapshotDelta> decodeSnapshotDelta(
    std::span<const std::byte> data);

} // namespace ow::net
