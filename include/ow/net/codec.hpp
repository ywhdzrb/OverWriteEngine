// 网络包编解码：小端固定布局、版本校验、长度/实体数上限。
// 解码失败返回 nullopt，调用方不得把不可信数据直接分配成大对象。
#pragma once

#include <cstddef>
#include <optional>
#include <span>
#include <vector>

#include "ow/net/types.hpp"

namespace ow::net {

inline constexpr std::uint32_t kMaxSnapshotEntities = 1488;  // 20 + 1488*44 <= 65507

[[nodiscard]] std::vector<std::byte> encodeSnapshot(const WorldSnapshot& snapshot);
[[nodiscard]] std::optional<WorldSnapshot> decodeSnapshot(std::span<const std::byte> data);

[[nodiscard]] std::vector<std::byte> encodeInput(const InputCommand& command);
[[nodiscard]] std::optional<InputCommand> decodeInput(std::span<const std::byte> data);

} // namespace ow::net
