// 数据报加密接缝：应用层挂经过审计的 AEAD 实现（libsodium/mbedTLS 等）。
// 职责：让 UDP 收发走可替换的字节变换，引擎本身不提供密码学算法。
// 设计：
//   - DatagramCipher 由应用实现：seal 加密并认证，open 验签后解密；
//     nonce/序号与重放防护属于实现职责
//   - EncryptedTransport 组合 UdpSocket + DatagramCipher：发送时 seal，
//     接收时 open；认证失败计数并丢弃，不向调用方暴露半明文
//   - 引擎不内置任何加密算法，避免未审计的密码学实现进入发行版
// 线程安全：与 UdpSocket 一致，单线程收发包。

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "ow/net/socket.hpp"

namespace ow::net {

// 单个数据报的明文上限（IPv4 UDP 最大载荷 65507）
inline constexpr std::size_t kMaxDatagramSize = 65507;

class DatagramCipher {
public:
    virtual ~DatagramCipher() = default;

    // 密文相对明文的固定扩张（nonce/tag/头部）；用于容量检查
    [[nodiscard]] virtual std::size_t overhead() const noexcept = 0;

    // 加密：plaintext 写入 ciphertext，返回密文字节数；0 = 失败（容量不足等）
    [[nodiscard]] virtual std::size_t seal(std::span<const std::byte> plaintext,
                                           std::span<std::byte> ciphertext) = 0;

    // 解密并认证：成功返回明文字节数；认证失败返回 0（不得输出半明文）
    [[nodiscard]] virtual std::size_t open(std::span<const std::byte> ciphertext,
                                           std::span<std::byte> plaintext) = 0;
};

class EncryptedTransport {
public:
    // socket 与 cipher 生命周期由调用方持有，必须长于本对象
    EncryptedTransport(UdpSocket& socket, DatagramCipher& cipher);
    EncryptedTransport(const EncryptedTransport&) = delete;
    EncryptedTransport& operator=(const EncryptedTransport&) = delete;

    // 明文长度不得超过 kMaxDatagramSize - overhead()；seal 失败返回 false
    [[nodiscard]] bool sendTo(const NetAddress& destination,
                              std::span<const std::byte> data);

    // 收包并解密；超时/无数据返回 nullopt。认证失败同样返回 nullopt，
    // 可通过 rejectedDatagrams() 区分（计数递增）。
    [[nodiscard]] std::optional<std::size_t> receiveFrom(std::span<std::byte> out,
                                                         NetAddress& from,
                                                         int timeout_ms);

    [[nodiscard]] std::uint64_t rejectedDatagrams() const noexcept {
        return rejected_datagrams_;
    }

private:
    UdpSocket& socket_;
    DatagramCipher& cipher_;
    std::vector<std::byte> ciphertext_buffer_;
    std::uint64_t rejected_datagrams_ = 0;
};

} // namespace ow::net
