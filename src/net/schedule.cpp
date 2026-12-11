// 复制发送调度实现。

#include "ow/net/schedule.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace ow::net {
namespace {

ReplicationScheduleConfig validated(ReplicationScheduleConfig config) {
    if (!std::isfinite(config.bytes_per_second_) || config.bytes_per_second_ < 0.0) {
        throw std::invalid_argument("复制调度：bytes_per_second 必须是非负有限值");
    }
    if (!std::isfinite(config.burst_seconds_) || config.burst_seconds_ <= 0.0) {
        throw std::invalid_argument("复制调度：burst_seconds 必须大于 0");
    }
    if (!std::isfinite(config.min_interval_seconds_) ||
        config.min_interval_seconds_ < 0.0) {
        throw std::invalid_argument("复制调度：min_interval_seconds 必须是非负有限值");
    }
    return config;
}

} // namespace

ReplicationScheduler::ReplicationScheduler(ReplicationScheduleConfig config)
    : config_(validated(config)) {}

void ReplicationScheduler::setConfig(const ReplicationScheduleConfig& config) {
    config_ = validated(config);
    const double cap = capacity();
    for (Peer& peer : peers_) {
        peer.tokens_ = std::min(peer.tokens_, cap);
    }
}

double ReplicationScheduler::capacity() const noexcept {
    return config_.bytes_per_second_ * config_.burst_seconds_;
}

ReplicationScheduler::Peer* ReplicationScheduler::findPeer(std::uint32_t peer_id) noexcept {
    for (Peer& peer : peers_) {
        if (peer.peer_id_ == peer_id) {
            return &peer;
        }
    }
    return nullptr;
}

const ReplicationScheduler::Peer* ReplicationScheduler::findPeer(
    std::uint32_t peer_id) const noexcept {
    for (const Peer& peer : peers_) {
        if (peer.peer_id_ == peer_id) {
            return &peer;
        }
    }
    return nullptr;
}

void ReplicationScheduler::refill(Peer& peer, double now_seconds) const {
    if (!peer.initialized_) {
        peer.tokens_ = capacity();
        peer.last_refill_ = now_seconds;
        peer.last_send_ = now_seconds;
        peer.initialized_ = true;
        return;
    }
    if (now_seconds <= peer.last_refill_) {
        return;
    }
    const double elapsed = now_seconds - peer.last_refill_;
    peer.tokens_ = std::min(peer.tokens_ + elapsed * config_.bytes_per_second_,
                            capacity());
    peer.last_refill_ = now_seconds;
}

double ReplicationScheduler::availableBytes(std::uint32_t peer_id,
                                            double now_seconds) const {
    if (const Peer* peer = findPeer(peer_id); peer != nullptr) {
        if (!peer->initialized_) {
            return capacity();
        }
        const double elapsed =
            now_seconds > peer->last_refill_ ? now_seconds - peer->last_refill_ : 0.0;
        return std::min(peer->tokens_ + elapsed * config_.bytes_per_second_,
                        capacity());
    }
    return capacity();
}

bool ReplicationScheduler::canSend(std::uint32_t peer_id, std::size_t bytes,
                                   double now_seconds) const {
    if (bytes == 0 || static_cast<double>(bytes) > capacity()) {
        return false;
    }
    if (const Peer* peer = findPeer(peer_id);
        peer != nullptr && peer->initialized_ && config_.min_interval_seconds_ > 0.0 &&
        now_seconds - peer->last_send_ < config_.min_interval_seconds_) {
        return false;
    }
    return availableBytes(peer_id, now_seconds) >= static_cast<double>(bytes);
}

bool ReplicationScheduler::trySend(std::uint32_t peer_id, std::size_t bytes,
                                   double now_seconds) {
    if (!canSend(peer_id, bytes, now_seconds)) {
        return false;
    }
    Peer* peer = findPeer(peer_id);
    if (peer == nullptr) {
        peers_.push_back(Peer{.peer_id_ = peer_id});
        peer = &peers_.back();
    }
    refill(*peer, now_seconds);
    peer->tokens_ -= static_cast<double>(bytes);
    peer->last_send_ = now_seconds;
    return true;
}

void ReplicationScheduler::resetPeer(std::uint32_t peer_id) {
    if (Peer* peer = findPeer(peer_id); peer != nullptr) {
        peer->initialized_ = false;
    }
}

void ReplicationScheduler::clear() noexcept {
    peers_.clear();
}

} // namespace ow::net
