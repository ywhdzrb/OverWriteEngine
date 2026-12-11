// 数据报加密接缝实现。

#include "ow/net/cipher.hpp"

#include <algorithm>
#include <stdexcept>

namespace ow::net {

EncryptedTransport::EncryptedTransport(UdpSocket& socket, DatagramCipher& cipher)
    : socket_(socket), cipher_(cipher) {
    ciphertext_buffer_.resize(kMaxDatagramSize);
}

bool EncryptedTransport::sendTo(const NetAddress& destination,
                                std::span<const std::byte> data) {
    if (data.size() + cipher_.overhead() > kMaxDatagramSize) {
        return false;
    }
    const std::size_t sealed = cipher_.seal(data, ciphertext_buffer_);
    if (sealed == 0) {
        return false;
    }
    return socket_.sendTo(destination, std::span<const std::byte>(ciphertext_buffer_.data(),
                                                                 sealed));
}

std::optional<std::size_t> EncryptedTransport::receiveFrom(std::span<std::byte> out,
                                                           NetAddress& from,
                                                           int timeout_ms) {
    const std::optional<std::size_t> received =
        socket_.receiveFrom(ciphertext_buffer_, from, timeout_ms);
    if (!received.has_value()) {
        return std::nullopt;
    }
    if (out.empty()) {
        ++rejected_datagrams_;
        return std::nullopt;
    }
    const std::size_t opened =
        cipher_.open(std::span<const std::byte>(ciphertext_buffer_.data(), *received), out);
    if (opened == 0) {
        ++rejected_datagrams_;
        return std::nullopt;
    }
    return opened;
}

} // namespace ow::net
