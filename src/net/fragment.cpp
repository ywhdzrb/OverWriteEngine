// 网络消息分片/重组实现。分片头按小端编码，12 字节：
// message_id(u32) | index(u16) | count(u16) | payload_bytes(u16) | reserved(u16)

#include "ow/net/fragment.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace ow::net {
namespace {

void writeU16(std::byte* out, std::uint16_t value) {
    out[0] = static_cast<std::byte>(value & 0xFFU);
    out[1] = static_cast<std::byte>((value >> 8U) & 0xFFU);
}

void writeU32(std::byte* out, std::uint32_t value) {
    out[0] = static_cast<std::byte>(value & 0xFFU);
    out[1] = static_cast<std::byte>((value >> 8U) & 0xFFU);
    out[2] = static_cast<std::byte>((value >> 16U) & 0xFFU);
    out[3] = static_cast<std::byte>((value >> 24U) & 0xFFU);
}

std::uint16_t readU16(const std::byte* in) {
    return static_cast<std::uint16_t>(std::to_integer<std::uint16_t>(in[0]) |
                                      (std::to_integer<std::uint16_t>(in[1]) << 8U));
}

std::uint32_t readU32(const std::byte* in) {
    return std::to_integer<std::uint32_t>(in[0]) |
           (std::to_integer<std::uint32_t>(in[1]) << 8U) |
           (std::to_integer<std::uint32_t>(in[2]) << 16U) |
           (std::to_integer<std::uint32_t>(in[3]) << 24U);
}

} // namespace

std::vector<std::vector<std::byte>> fragmentMessage(std::span<const std::byte> message,
                                                    std::uint32_t message_id,
                                                    std::size_t datagram_bytes) {
    if (datagram_bytes <= kFragmentHeaderBytes) {
        throw std::invalid_argument("分片数据报必须大于分片头");
    }
    if (message.size() > kMaxFragmentMessageBytes) {
        throw std::invalid_argument("消息超过 1MiB 分片上限");
    }
    const std::size_t payload_bytes = datagram_bytes - kFragmentHeaderBytes;
    const std::size_t count =
        message.empty() ? 1U : (message.size() + payload_bytes - 1U) / payload_bytes;
    if (count > kMaxFragmentCount) {
        throw std::invalid_argument("分片数量超过上限");
    }
    std::vector<std::vector<std::byte>> datagrams;
    datagrams.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        const std::size_t offset = index * payload_bytes;
        const std::size_t length =
            std::min(payload_bytes, message.size() - offset);
        std::vector<std::byte> datagram(kFragmentHeaderBytes + length);
        writeU32(datagram.data(), message_id);
        writeU16(datagram.data() + 4, static_cast<std::uint16_t>(index));
        writeU16(datagram.data() + 6, static_cast<std::uint16_t>(count));
        writeU16(datagram.data() + 8, static_cast<std::uint16_t>(length));
        writeU16(datagram.data() + 10, 0);
        if (length > 0) {
            std::memcpy(datagram.data() + kFragmentHeaderBytes,
                        message.data() + offset, length);
        }
        datagrams.push_back(std::move(datagram));
    }
    return datagrams;
}

FragmentReassembler::FragmentReassembler(std::size_t max_pending)
    : max_pending_(std::max<std::size_t>(max_pending, 1)) {}

void FragmentReassembler::drop(std::uint32_t message_id) {
    pending_.erase(message_id);
    order_.erase(std::remove(order_.begin(), order_.end(), message_id), order_.end());
    ++stats_.dropped_;
}

void FragmentReassembler::clear() {
    pending_.clear();
    order_.clear();
}

bool FragmentReassembler::push(std::span<const std::byte> datagram,
                               std::vector<std::byte>& out) {
    if (datagram.size() < kFragmentHeaderBytes) {
        ++stats_.dropped_;
        return false;
    }
    const std::uint32_t message_id = readU32(datagram.data());
    const std::uint16_t index = readU16(datagram.data() + 4);
    const std::uint16_t count = readU16(datagram.data() + 6);
    const std::uint16_t payload_bytes = readU16(datagram.data() + 8);
    if (count == 0 || count > kMaxFragmentCount || index >= count ||
        payload_bytes != datagram.size() - kFragmentHeaderBytes) {
        ++stats_.dropped_;
        return false;
    }

    auto found = pending_.find(message_id);
    if (found == pending_.end()) {
        if (pending_.size() >= max_pending_) {
            // 淘汰最早插入的未完成消息
            drop(order_.front());
        }
        Pending pending;
        pending.fragment_count_ = count;
        pending.payloads_.resize(count);
        pending.received_.assign(count, false);
        found = pending_.emplace(message_id, std::move(pending)).first;
        order_.push_back(message_id);
    }
    Pending& pending = found->second;
    if (pending.fragment_count_ != count) {
        drop(message_id);
        return false;
    }
    if (pending.received_[index]) {
        // 重复分片：内容一致则忽略，否则整条丢弃
        const std::span<const std::byte> payload(
            datagram.data() + kFragmentHeaderBytes, payload_bytes);
        if (payload.size() == pending.payloads_[index].size() &&
            std::equal(payload.begin(), payload.end(),
                       pending.payloads_[index].begin())) {
            return false;
        }
        drop(message_id);
        return false;
    }
    if (pending.total_bytes_ + payload_bytes > kMaxFragmentMessageBytes) {
        drop(message_id);
        return false;
    }
    pending.payloads_[index].assign(datagram.begin() + kFragmentHeaderBytes,
                                    datagram.end());
    pending.received_[index] = true;
    pending.total_bytes_ += payload_bytes;
    ++pending.received_count_;
    if (pending.received_count_ != pending.fragment_count_) {
        return false;
    }

    out.clear();
    out.reserve(pending.total_bytes_);
    for (const std::vector<std::byte>& payload : pending.payloads_) {
        out.insert(out.end(), payload.begin(), payload.end());
    }
    pending_.erase(found);
    order_.erase(std::remove(order_.begin(), order_.end(), message_id), order_.end());
    ++stats_.completed_;
    return true;
}

} // namespace ow::net
