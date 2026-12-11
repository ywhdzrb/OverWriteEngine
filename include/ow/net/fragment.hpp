// 网络消息分片/重组：超过 MTU 的快照或消息切成带 message_id/index/count 的
// 数据报，接收端乱序聚合。传输层负责重传/可靠性；本层只处理分片边界。
// 线程安全：无，调用方在单线程使用。

#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <span>
#include <unordered_map>
#include <vector>

namespace ow::net {

inline constexpr std::size_t kFragmentHeaderBytes = 12;
inline constexpr std::size_t kDefaultDatagramBytes = 1200;
inline constexpr std::uint32_t kMaxFragmentCount = 4096;
inline constexpr std::size_t kMaxFragmentMessageBytes = 1U << 20U;  // 1 MiB
inline constexpr std::size_t kMaxPendingMessages = 16;

// 把一个消息切成不超过 datagram_bytes（含 12B 头）的数据报。
// 空消息生成 1 个空负载分片；datagram_bytes 至少 13，消息不超过 1MiB。
[[nodiscard]] std::vector<std::vector<std::byte>> fragmentMessage(
    std::span<const std::byte> message, std::uint32_t message_id,
    std::size_t datagram_bytes = kDefaultDatagramBytes);

struct FragmentStats {
    std::uint64_t completed_ = 0;
    std::uint64_t dropped_ = 0;
};

// 乱序重组：按 message_id 保存未完成消息；完成时返回完整负载。
// 重复分片（内容一致）被忽略；索引/总片数冲突或畸形数据整条丢弃。
class FragmentReassembler {
public:
    explicit FragmentReassembler(std::size_t max_pending = kMaxPendingMessages);

    // 输入一个数据报；重组完成时写入 out 并返回 true。
    [[nodiscard]] bool push(std::span<const std::byte> datagram,
                            std::vector<std::byte>& out);

    void clear();
    [[nodiscard]] std::size_t pendingCount() const noexcept { return pending_.size(); }
    [[nodiscard]] const FragmentStats& stats() const noexcept { return stats_; }

private:
    struct Pending {
        std::uint16_t fragment_count_ = 0;
        std::vector<std::vector<std::byte>> payloads_;
        std::vector<bool> received_;
        std::uint16_t received_count_ = 0;
        std::size_t total_bytes_ = 0;
    };

    void drop(std::uint32_t message_id);

    std::size_t max_pending_ = kMaxPendingMessages;
    std::unordered_map<std::uint32_t, Pending> pending_;
    std::deque<std::uint32_t> order_;
    FragmentStats stats_{};
};

} // namespace ow::net
