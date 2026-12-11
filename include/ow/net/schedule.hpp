// 复制发送调度：每 peer 令牌桶预算 + 最小发送间隔。
// 职责：在应用按优先级排好快照后，决定此刻能否发送，避免超带宽。
// 设计：
//   - 每个 peer 独立令牌桶；容量 = bytes_per_second * burst_seconds，
//     初始满令牌，按时间补充，发送扣减
//   - min_interval_seconds 限制同一 peer 的发送频率（0 = 不限制）
//   - 不做 ack 跟踪/基线管理：那属于传输层与应用（见 ReplicationRouter 注释）
// 线程安全：无（服务器主线程）。

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace ow::net {

struct ReplicationScheduleConfig {
    double bytes_per_second_ = 30000.0;
    double burst_seconds_ = 0.1;
    double min_interval_seconds_ = 0.0;
};

class ReplicationScheduler {
public:
    explicit ReplicationScheduler(ReplicationScheduleConfig config = {});

    // 修改配置：保留已有令牌，按新容量夹取
    void setConfig(const ReplicationScheduleConfig& config);
    [[nodiscard]] const ReplicationScheduleConfig& config() const noexcept {
        return config_;
    }

    // 是否允许发送（只检查，不扣减；会按时间补充令牌）
    [[nodiscard]] bool canSend(std::uint32_t peer_id, std::size_t bytes,
                               double now_seconds) const;
    // 尝试发送：允许时扣减令牌并记录发送时间，返回 true
    bool trySend(std::uint32_t peer_id, std::size_t bytes, double now_seconds);
    // 当前可用令牌（按 now 补充后的值）
    [[nodiscard]] double availableBytes(std::uint32_t peer_id, double now_seconds) const;

    void resetPeer(std::uint32_t peer_id);
    void clear() noexcept;
    [[nodiscard]] std::size_t peerCount() const noexcept { return peers_.size(); }

private:
    struct Peer {
        std::uint32_t peer_id_ = 0;
        double tokens_ = 0.0;
        double last_refill_ = 0.0;
        double last_send_ = 0.0;
        bool initialized_ = false;
    };

    [[nodiscard]] Peer* findPeer(std::uint32_t peer_id) noexcept;
    [[nodiscard]] const Peer* findPeer(std::uint32_t peer_id) const noexcept;
    [[nodiscard]] double capacity() const noexcept;
    // 补充令牌到 now（修改 peer）
    void refill(Peer& peer, double now_seconds) const;

    ReplicationScheduleConfig config_{};
    std::vector<Peer> peers_;
};

} // namespace ow::net
