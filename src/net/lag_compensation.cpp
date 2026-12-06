// 服务器延迟补偿实现：快照保存在 SnapshotBuffer 中，回溯只做 tick 运算，
// 采样复用其线性/ slerp 插值与实体并集逻辑。
#include "ow/net/lag_compensation.hpp"

#include <algorithm>
#include <cmath>

namespace ow::net {

LagCompensation::LagCompensation(LagCompensationConfig config)
    : config_(config), snapshots_(std::max<std::size_t>(config.capacity_, 2U)) {
    config_.capacity_ = std::max<std::size_t>(config.capacity_, 2U);
}

bool LagCompensation::record(WorldSnapshot snapshot) {
    if (snapshots_.size() > 0U && snapshot.tick_ <= snapshots_.latestTick()) {
        return false;
    }
    snapshots_.push(std::move(snapshot));
    return true;
}

std::optional<WorldSnapshot> LagCompensation::sample(std::uint32_t tick) const {
    return snapshots_.sample(tick);
}

std::uint32_t LagCompensation::rewindTicks(float rtt_seconds,
                                           std::uint32_t tick_rate,
                                           std::uint32_t interpolation_ticks) const {
    const double rate = static_cast<double>(std::max(tick_rate, 1U));
    const double budget = static_cast<double>(config_.max_rewind_ticks_);
    double one_way = 0.0;
    if (rtt_seconds > 0.0f) {
        if (std::isinf(rtt_seconds)) {
            one_way = budget;  // 恶意/异常超大 RTT 直接夹到上限
        } else if (std::isfinite(rtt_seconds)) {
            // 减去极小量避免 0.1f*0.5*60 这类浮点噪声把整 tick 抬成下一个
            one_way = std::max(
                std::ceil(static_cast<double>(rtt_seconds) * 0.5 * rate - 1e-4), 0.0);
        }
    }
    // 先叠加插值延迟再夹到上限：上限最大为 UINT32_MAX，double 能精确表示
    const double total = std::min(one_way + interpolation_ticks, budget);
    return static_cast<std::uint32_t>(total);
}

std::uint32_t LagCompensation::rewindTick(std::uint32_t server_tick,
                                          std::uint32_t rewind_ticks) const {
    const std::uint32_t clamped = std::min(rewind_ticks, config_.max_rewind_ticks_);
    return server_tick > clamped ? server_tick - clamped : 0U;
}

std::optional<WorldSnapshot> LagCompensation::sampleForClient(
    std::uint32_t server_tick, float rtt_seconds, std::uint32_t tick_rate,
    std::uint32_t interpolation_ticks) const {
    return sample(rewindTick(server_tick,
                             rewindTicks(rtt_seconds, tick_rate, interpolation_ticks)));
}

std::uint32_t LagCompensation::oldestTick() const noexcept {
    return snapshots_.oldestTick();
}

std::uint32_t LagCompensation::newestTick() const noexcept {
    return snapshots_.latestTick();
}

std::size_t LagCompensation::size() const noexcept {
    return snapshots_.size();
}

void LagCompensation::clear() noexcept {
    snapshots_.clear();
}

} // namespace ow::net
