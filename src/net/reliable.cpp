// 可靠消息通道实现：22B 头 + payload；ack 是累计确认点（next_expected-1），
// ack_bits 第 i 位表示累计点之后第 i+1 个包已收到（乱序缓冲）。
#include "ow/net/reliable.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace ow::net {
namespace {

constexpr std::uint32_t kReliableMagic = 0x4F575250U;  // "OWRP"
constexpr std::uint16_t kReliableVersion = 1;
constexpr std::size_t kReliableHeaderBytes = 22;

void writeU16(std::vector<std::byte>& out, std::uint16_t value) {
    out.push_back(static_cast<std::byte>(value & 0xFFU));
    out.push_back(static_cast<std::byte>((value >> 8U) & 0xFFU));
}

void writeU32(std::vector<std::byte>& out, std::uint32_t value) {
    out.push_back(static_cast<std::byte>(value & 0xFFU));
    out.push_back(static_cast<std::byte>((value >> 8U) & 0xFFU));
    out.push_back(static_cast<std::byte>((value >> 16U) & 0xFFU));
    out.push_back(static_cast<std::byte>((value >> 24U) & 0xFFU));
}

std::uint16_t readU16(std::span<const std::byte> data, std::size_t offset) {
    return static_cast<std::uint16_t>(
        std::to_integer<std::uint16_t>(data[offset]) |
        (std::to_integer<std::uint16_t>(data[offset + 1U]) << 8U));
}

std::uint32_t readU32(std::span<const std::byte> data, std::size_t offset) {
    return std::to_integer<std::uint32_t>(data[offset]) |
           (std::to_integer<std::uint32_t>(data[offset + 1U]) << 8U) |
           (std::to_integer<std::uint32_t>(data[offset + 2U]) << 16U) |
           (std::to_integer<std::uint32_t>(data[offset + 3U]) << 24U);
}

bool isAcked(const std::uint32_t sequence, const std::uint32_t ack,
             const std::uint32_t ack_bits) {
    if (sequence <= ack) {
        return true;
    }
    const std::uint32_t offset = sequence - ack - 1U;
    return offset < kMaxReliableWindow && (ack_bits & (1U << offset)) != 0U;
}

} // namespace

std::vector<std::byte> encodeReliablePacket(const ReliablePacket& packet) {
    if (packet.payload_.size() > kMaxReliablePayload ||
        (packet.sequence_ == 0U && !packet.payload_.empty())) {
        return {};
    }
    std::vector<std::byte> out;
    out.reserve(kReliableHeaderBytes + packet.payload_.size());
    writeU32(out, kReliableMagic);
    writeU16(out, kReliableVersion);
    writeU16(out, 0);
    writeU32(out, packet.sequence_);
    writeU32(out, packet.ack_);
    writeU32(out, packet.ack_bits_);
    writeU16(out, static_cast<std::uint16_t>(packet.payload_.size()));
    out.insert(out.end(), packet.payload_.begin(), packet.payload_.end());
    return out;
}

std::optional<ReliablePacket> decodeReliablePacket(std::span<const std::byte> data) {
    if (data.size() < kReliableHeaderBytes || readU32(data, 0) != kReliableMagic ||
        readU16(data, 4) != kReliableVersion) {
        return std::nullopt;
    }
    const std::size_t payload_size = data.size() - kReliableHeaderBytes;
    if (payload_size > kMaxReliablePayload ||
        payload_size != readU16(data, 20)) {
        return std::nullopt;
    }
    ReliablePacket packet;
    packet.sequence_ = readU32(data, 8);
    packet.ack_ = readU32(data, 12);
    packet.ack_bits_ = readU32(data, 16);
    if (packet.sequence_ == 0U && payload_size != 0U) {
        return std::nullopt;
    }
    packet.payload_.assign(data.begin() + static_cast<std::ptrdiff_t>(kReliableHeaderBytes),
                           data.end());
    return packet;
}

ReliableChannel::ReliableChannel(ReliableConfig config) : config_(config) {
    config_.max_payload_ = std::min(config_.max_payload_, kMaxReliablePayload);
    config_.max_pending_ = std::max<std::size_t>(config_.max_pending_, 1U);
    config_.receive_buffer_ =
        std::clamp<std::size_t>(config_.receive_buffer_, 1U, kMaxReliableWindow);
    config_.timeout_seconds_ = std::max(config_.timeout_seconds_, 0.01);
    config_.max_window_ =
        std::clamp<std::size_t>(config_.max_window_, 1U, kMaxReliableWindow);
    config_.initial_window_ =
        std::clamp<std::size_t>(config_.initial_window_, 1U, config_.max_window_);
    cwnd_ = static_cast<double>(config_.initial_window_);
    ssthresh_ = static_cast<double>(config_.max_window_);
}

void ReliableChannel::onAcked(const Pending& pending, double now_seconds) {
    if (!config_.congestion_control_) {
        return;
    }
    // Karn：重传过的包无法判断 ack 对应哪次发送，不采样 RTT
    if (pending.sent_ && !pending.retransmitted_) {
        const double sample = now_seconds - pending.first_send_;
        if (sample > 0.0) {
            if (!rtt_sampled_) {
                srtt_ = sample;
                rttvar_ = sample * 0.5;
                rtt_sampled_ = true;
            } else {
                // RFC 6298：RTTVAR 先更新（用旧 SRTT），再更新 SRTT
                rttvar_ = 0.75 * rttvar_ + 0.25 * std::abs(srtt_ - sample);
                srtt_ = 0.875 * srtt_ + 0.125 * sample;
            }
        }
    }
    if (cwnd_ < ssthresh_) {
        cwnd_ += 1.0;  // 慢启动：每个 ack 窗口 +1
    } else {
        cwnd_ += 1.0 / cwnd_;  // 拥塞避免：每个 RTT 窗口 +1
    }
    cwnd_ = std::min(cwnd_, static_cast<double>(config_.max_window_));
}

void ReliableChannel::onLoss() {
    if (!config_.congestion_control_) {
        return;
    }
    // 超时/重传耗尽视为拥塞信号：阈值减半，窗口减半（下限 1）
    ssthresh_ = std::max(cwnd_ * 0.5, 2.0);
    cwnd_ = std::max(cwnd_ * 0.5, 1.0);
}

bool ReliableChannel::enqueue(std::span<const std::byte> payload) {
    if (payload.empty() || payload.size() > config_.max_payload_ ||
        pending_.size() >= config_.max_pending_) {
        return false;
    }
    Pending pending;
    pending.sequence_ = next_sequence_++;
    pending.payload_.assign(payload.begin(), payload.end());
    pending_.push_back(std::move(pending));
    return true;
}

std::vector<ReliablePacket> ReliableChannel::poll(double now_seconds) {
    last_poll_time_ = now_seconds;
    polled_ = true;
    std::vector<ReliablePacket> out;
    out.reserve(pending_.size() + 1U);
    std::size_t in_flight = 0;
    for (const Pending& pending : pending_) {
        if (pending.sent_) {
            ++in_flight;
        }
    }
    for (std::size_t i = 0; i < pending_.size();) {
        Pending& pending = pending_[i];
        if (!pending.sent_) {
            // 窗口满：保留未发送，等待 ack 打开窗口
            if (config_.congestion_control_ &&
                static_cast<double>(in_flight) >= cwnd_) {
                ++i;
                continue;
            }
            pending.sent_ = true;
            pending.first_send_ = now_seconds;
            pending.last_send_ = now_seconds;
            ReliablePacket packet;
            packet.sequence_ = pending.sequence_;
            packet.payload_ = pending.payload_;
            out.push_back(std::move(packet));
            ++in_flight;
            ++i;
            continue;
        }
        if (now_seconds - pending.last_send_ < config_.timeout_seconds_) {
            ++i;
            continue;
        }
        if (pending.retries_ >= config_.max_retries_) {
            pending_.erase(pending_.begin() + static_cast<std::ptrdiff_t>(i));
            if (in_flight > 0) {
                --in_flight;
            }
            ++dropped_;
            onLoss();
            continue;
        }
        // 重传不受窗口限制（窗口只约束新数据），每次超时视为一次丢包信号
        ++pending.retries_;
        pending.retransmitted_ = true;
        pending.last_send_ = now_seconds;
        onLoss();
        ReliablePacket packet;
        packet.sequence_ = pending.sequence_;
        packet.payload_ = pending.payload_;
        out.push_back(std::move(packet));
        ++i;
    }

    const std::uint32_t ack = next_expected_ > 0U ? next_expected_ - 1U : 0U;
    std::uint32_t bits = 0;
    for (const auto& entry : buffered_) {
        const std::uint32_t offset = entry.first - next_expected_;
        if (offset < kMaxReliableWindow) {
            bits |= 1U << offset;
        }
    }
    if (!out.empty()) {
        for (ReliablePacket& packet : out) {
            packet.ack_ = ack;
            packet.ack_bits_ = bits;
        }
        ack_dirty_ = false;
    } else if (ack_dirty_) {
        ReliablePacket ack_only;
        ack_only.ack_ = ack;
        ack_only.ack_bits_ = bits;
        out.push_back(std::move(ack_only));
        ack_dirty_ = false;
    }
    return out;
}

std::vector<std::vector<std::byte>> ReliableChannel::receive(const ReliablePacket& packet) {
    return receive(packet, polled_ ? last_poll_time_ : 0.0);
}

std::vector<std::vector<std::byte>> ReliableChannel::receive(const ReliablePacket& packet,
                                                             double now_seconds) {
    acknowledgeFrom(packet.ack_, packet.ack_bits_, now_seconds);
    std::vector<std::vector<std::byte>> delivered;
    if (packet.sequence_ == 0U || packet.payload_.size() > config_.max_payload_) {
        return delivered;
    }
    const std::uint32_t sequence = packet.sequence_;
    if (sequence < next_expected_) {
        ack_dirty_ = true;  // 重复包：重发 ack 帮发送端收敛
        return delivered;
    }
    if (sequence == next_expected_) {
        ack_dirty_ = true;
        delivered.push_back(packet.payload_);
        ++next_expected_;
        while (true) {
            const auto found = std::find_if(
                buffered_.begin(), buffered_.end(),
                [this](const auto& entry) { return entry.first == next_expected_; });
            if (found == buffered_.end()) {
                break;
            }
            delivered.push_back(std::move(found->second));
            buffered_.erase(found);
            ++next_expected_;
        }
        return delivered;
    }
    // 超出接收窗口/缓冲已满：不缓冲也不 ACK，发送端会重传
    if (sequence - next_expected_ >= config_.receive_buffer_ ||
        buffered_.size() >= config_.receive_buffer_) {
        return delivered;
    }
    const bool duplicate = std::any_of(
        buffered_.begin(), buffered_.end(),
        [sequence](const auto& entry) { return entry.first == sequence; });
    if (!duplicate) {
        buffered_.emplace_back(sequence, packet.payload_);
    }
    ack_dirty_ = true;
    return delivered;
}

void ReliableChannel::acknowledgeFrom(std::uint32_t ack, std::uint32_t ack_bits,
                                      double now_seconds) {
    // 只确认已发送的包：伪造/过期 ack 不能删除尚未发送的数据
    for (const Pending& pending : pending_) {
        if (pending.sent_ && isAcked(pending.sequence_, ack, ack_bits)) {
            onAcked(pending, now_seconds);
        }
    }
    pending_.erase(
        std::remove_if(pending_.begin(), pending_.end(),
                       [ack, ack_bits](const Pending& pending) {
                           return pending.sent_ && isAcked(pending.sequence_, ack, ack_bits);
                       }),
        pending_.end());
}

std::size_t ReliableChannel::pendingCount() const noexcept {
    return pending_.size();
}

std::size_t ReliableChannel::droppedCount() const noexcept {
    return dropped_;
}

std::uint32_t ReliableChannel::nextSequence() const noexcept {
    return next_sequence_;
}

double ReliableChannel::congestionWindow() const noexcept {
    return config_.congestion_control_ ? cwnd_
                                       : static_cast<double>(config_.max_window_);
}

double ReliableChannel::smoothedRtt() const noexcept {
    return rtt_sampled_ ? srtt_ : 0.0;
}

std::size_t ReliableChannel::inFlight() const noexcept {
    std::size_t count = 0;
    for (const Pending& pending : pending_) {
        if (pending.sent_) {
            ++count;
        }
    }
    return count;
}

} // namespace ow::net
