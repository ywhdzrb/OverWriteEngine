// 客户端预测/回滚缓冲：本地立即应用输入，收到权威快照后从 acked sequence
// 之后重放未确认输入。只保存输入和当前预测状态，模拟函数由调用方提供。
// 线程安全：无（客户端网络/主线程调用）。
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "ow/net/types.hpp"

namespace ow::net {

template <typename State>
class PredictionBuffer {
public:
    struct PendingInput {
        InputCommand command_{};
        float delta_seconds_ = 0.0f;
    };

    // max_pending 是未确认输入上限；满时 apply 返回当前预测状态并丢弃新输入，
    // 调用方应检查 pendingCount()/full() 做背压。
    explicit PredictionBuffer(std::size_t max_pending = 256)
        : max_pending_(std::max<std::size_t>(max_pending, 1U)) {}

    void reset(State authoritative, std::uint32_t acked_sequence = 0) {
        predicted_ = std::move(authoritative);
        pending_.clear();
        acknowledged_ = acked_sequence;
        has_tick_ = false;
        last_tick_ = 0;
    }

    // 本地立即预测一条输入。sequence 从 1 开始（0 视为未确认/不参与预测）；
    // 必须大于已确认/最后 pending，重复或回退 sequence 直接忽略。
    // pending 满时也返回当前预测状态。
    template <typename Simulate>
    State apply(const InputCommand& command, float delta_seconds, Simulate&& simulate) {
        if (command.sequence_ <= acknowledged_) {
            return predicted_;
        }
        if (!pending_.empty() &&
            command.sequence_ <= pending_.back().command_.sequence_) {
            return predicted_;
        }
        if (pending_.size() >= max_pending_) {
            return predicted_;
        }
        predicted_ = simulate(predicted_, command, delta_seconds);
        pending_.push_back({command, delta_seconds});
        return predicted_;
    }

    // 收到权威快照：丢弃其已确认的输入，从权威状态重放剩余输入。
    // 比当前 ack 更低或 tick 更旧/相同的快照直接忽略（UDP 乱序）。
    template <typename Simulate>
    State reconcile(State authoritative, std::uint32_t acknowledged_sequence,
                    std::uint32_t snapshot_tick, Simulate&& simulate) {
        if (acknowledged_sequence < acknowledged_) {
            return predicted_;
        }
        if (has_tick_ && snapshot_tick <= last_tick_) {
            return predicted_;
        }
        acknowledged_ = acknowledged_sequence;
        last_tick_ = snapshot_tick;
        has_tick_ = true;
        const auto first_unacked = std::find_if(
            pending_.begin(), pending_.end(),
            [acknowledged_sequence](const PendingInput& pending) {
                return pending.command_.sequence_ > acknowledged_sequence;
            });
        pending_.erase(pending_.begin(), first_unacked);
        predicted_ = std::move(authoritative);
        for (const PendingInput& pending : pending_) {
            predicted_ = simulate(predicted_, pending.command_, pending.delta_seconds_);
        }
        return predicted_;
    }

    [[nodiscard]] const State& predicted() const noexcept {
        return predicted_;
    }
    [[nodiscard]] std::uint32_t acknowledgedSequence() const noexcept {
        return acknowledged_;
    }
    [[nodiscard]] std::size_t pendingCount() const noexcept {
        return pending_.size();
    }
    [[nodiscard]] std::size_t maxPending() const noexcept {
        return max_pending_;
    }
    [[nodiscard]] bool full() const noexcept {
        return pending_.size() >= max_pending_;
    }
    [[nodiscard]] bool empty() const noexcept {
        return pending_.empty();
    }

private:
    State predicted_{};
    std::vector<PendingInput> pending_;
    std::size_t max_pending_ = 256;
    std::uint32_t acknowledged_ = 0;
    std::uint32_t last_tick_ = 0;
    bool has_tick_ = false;
};

} // namespace ow::net
