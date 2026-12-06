// UDP 可靠消息通道（应用层，消息级）：递增序号、ack + 32 位选择确认、
// 超时重传、重复抑制和按序投递。适合输入/事件等小消息；快照仍走非可靠 UDP。
// 不提供拥塞控制/加密；单线程使用。
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace ow::net {

inline constexpr std::size_t kMaxReliablePayload = 1024;
// ack_bits 覆盖累计确认点之后的 32 个序号；接收窗口也夹到 32。
inline constexpr std::size_t kMaxReliableWindow = 32;

struct ReliableConfig {
    double timeout_seconds_ = 0.2;
    std::uint32_t max_retries_ = 8;
    std::size_t max_pending_ = 64;
    std::size_t max_payload_ = kMaxReliablePayload;
    std::size_t receive_buffer_ = kMaxReliableWindow;
};

// 一个数据报：sequence=0 是纯 ack 包；ack/ack_bits 由接收方填写。
struct ReliablePacket {
    std::uint32_t sequence_ = 0;
    std::uint32_t ack_ = 0;
    std::uint32_t ack_bits_ = 0;
    std::vector<std::byte> payload_;
};

[[nodiscard]] std::vector<std::byte> encodeReliablePacket(const ReliablePacket& packet);
[[nodiscard]] std::optional<ReliablePacket> decodeReliablePacket(
    std::span<const std::byte> data);

class ReliableChannel {
public:
    explicit ReliableChannel(ReliableConfig config = {});

    // 入队一条可靠消息；返回 false = 超过 pending/单包上限。
    [[nodiscard]] bool enqueue(std::span<const std::byte> payload);

    // 返回本时刻应发送的数据报（新消息、超时重传、或纯 ack）。
    [[nodiscard]] std::vector<ReliablePacket> poll(double now_seconds);

    // 处理收到的数据报；返回本次按序可交付的消息（可能一次多条）。
    [[nodiscard]] std::vector<std::vector<std::byte>> receive(const ReliablePacket& packet);

    [[nodiscard]] std::size_t pendingCount() const noexcept;
    [[nodiscard]] std::size_t droppedCount() const noexcept;
    [[nodiscard]] std::uint32_t nextSequence() const noexcept;

private:
    struct Pending {
        std::uint32_t sequence_ = 0;
        std::vector<std::byte> payload_;
        bool sent_ = false;
        double last_send_ = 0.0;
        std::uint32_t retries_ = 0;
    };

    void acknowledgeFrom(std::uint32_t ack, std::uint32_t ack_bits);

    ReliableConfig config_;
    std::vector<Pending> pending_;
    std::uint32_t next_sequence_ = 1;
    std::size_t dropped_ = 0;

    std::uint32_t next_expected_ = 1;
    bool ack_dirty_ = false;
    std::vector<std::pair<std::uint32_t, std::vector<std::byte>>> buffered_;
};

} // namespace ow::net
