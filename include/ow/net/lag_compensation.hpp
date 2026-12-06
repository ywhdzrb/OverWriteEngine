// 服务器延迟补偿：保存最近的世界快照，按客户端视角回溯并插值实体变换。
// 只做状态回溯，命中判定由调用方用自己的碰撞形状/射线在采样结果上执行。
// 线程安全：无（服务器逻辑线程记录/采样）。
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

#include "ow/net/snapshot_buffer.hpp"
#include "ow/net/types.hpp"

namespace ow::net {

struct LagCompensationConfig {
    // 保存的快照数（越小内存越省，但最大回溯时间越短）；小于 2 按 2 处理
    std::size_t capacity_ = 128;
    // 最大回溯 tick 数，超出后夹到该值（防止客户端伪造超大 RTT 回溯过远）
    std::uint32_t max_rewind_ticks_ = 60;
};

// 服务器侧延迟补偿。
// 典型流程：每个服务器 tick record(权威快照)；收到客户端射击/交互时，
// 用 sampleForClient(current_tick, rtt, tick_rate) 取得客户端当时看到的变换，
// 再对这些位置的碰撞体做命中判定。
class LagCompensation {
public:
    explicit LagCompensation(LagCompensationConfig config = {});

    // 记录服务器快照；tick 必须严格大于已存最新 tick（重复/倒退返回 false）。
    [[nodiscard]] bool record(WorldSnapshot snapshot);

    // 按 tick 采样：位置/缩放线性插值、旋转 slerp，实体集合取相邻两帧并集；
    // 超出历史范围夹到最早/最新快照，不外推。没有历史返回 nullopt。
    [[nodiscard]] std::optional<WorldSnapshot> sample(std::uint32_t tick) const;

    // 客户端链路回溯量（tick）：单程延迟 rtt/2 + interpolation_ticks，
    // 向上取整后夹到 max_rewind_ticks_。
    [[nodiscard]] std::uint32_t rewindTicks(float rtt_seconds, std::uint32_t tick_rate,
                                            std::uint32_t interpolation_ticks = 2) const;

    // 从服务器当前 tick 减去回溯量（夹到 max_rewind_ticks_，结果不小于 0）。
    [[nodiscard]] std::uint32_t rewindTick(std::uint32_t server_tick,
                                           std::uint32_t rewind_ticks) const;

    // rewindTicks + rewindTick + sample 的便捷组合。
    [[nodiscard]] std::optional<WorldSnapshot> sampleForClient(
        std::uint32_t server_tick, float rtt_seconds, std::uint32_t tick_rate,
        std::uint32_t interpolation_ticks = 2) const;

    [[nodiscard]] std::uint32_t oldestTick() const noexcept;
    [[nodiscard]] std::uint32_t newestTick() const noexcept;
    [[nodiscard]] std::size_t size() const noexcept;
    [[nodiscard]] const LagCompensationConfig& config() const noexcept {
        return config_;
    }
    void clear() noexcept;

private:
    LagCompensationConfig config_;
    SnapshotBuffer snapshots_;
};

} // namespace ow::net
