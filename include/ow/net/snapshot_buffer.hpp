// 快照缓冲与客户端插值：按 tick 排序、去重，采样时在相邻快照间插值。
// 只处理状态，不负责收包/发包；线程安全：无（网络线程收包后主线程采样）。
#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "ow/net/types.hpp"

namespace ow::net {

class SnapshotBuffer {
public:
    explicit SnapshotBuffer(std::size_t capacity = 16);

    // 插入快照；重复或早于最新 tick 的包会被丢弃。
    // capacity 小于 2 时按 2 处理。
    void push(WorldSnapshot snapshot);

    // 在指定 tick 采样单个实体：位置/缩放线性插值、旋转 slerp。
    // tick 超出当前范围时夹到最早/最新快照，不做外推。
    [[nodiscard]] std::optional<EntityState> sampleEntity(std::uint32_t id,
                                                          std::uint32_t tick) const;

    // 采样整个快照（实体集合取相邻两帧的并集）。
    [[nodiscard]] std::optional<WorldSnapshot> sample(std::uint32_t tick) const;

    [[nodiscard]] std::uint32_t latestTick() const noexcept;
    // 最早保存的 tick；空缓冲返回 0
    [[nodiscard]] std::uint32_t oldestTick() const noexcept;
    [[nodiscard]] std::uint32_t latestAcknowledgedInput() const noexcept;
    [[nodiscard]] std::size_t size() const noexcept;
    void clear() noexcept;

private:
    std::vector<WorldSnapshot> snapshots_;
    std::size_t capacity_ = 16;
};

} // namespace ow::net
