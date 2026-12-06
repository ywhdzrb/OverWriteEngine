// 非阻塞发送 + poll 超时接收的 UDP socket（Linux/POSIX）。
// 不提供可靠传输、加密或 NAT 穿透；单线程收发包。
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace ow::net {

struct NetAddress {
    std::string address_ = "127.0.0.1";
    std::uint16_t port_ = 0;
};

class UdpSocket {
public:
    UdpSocket();
    ~UdpSocket();
    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;
    UdpSocket(UdpSocket&&) = delete;
    UdpSocket& operator=(UdpSocket&&) = delete;

    // bind_port=0 表示临时端口；bind_address 用于监听网卡（测试用 127.0.0.1）。
    [[nodiscard]] bool open(std::uint16_t bind_port = 0,
                            const std::string& bind_address = "0.0.0.0");
    void close() noexcept;
    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] std::uint16_t localPort() const noexcept;

    [[nodiscard]] bool sendTo(const NetAddress& destination,
                              std::span<const std::byte> data) const;

    // timeout_ms < 0 阻塞；0 非阻塞。超时/无数据返回 nullopt。
    [[nodiscard]] std::optional<std::size_t> receiveFrom(std::span<std::byte> out,
                                                         NetAddress& from,
                                                         int timeout_ms) const;

private:
    int fd_ = -1;
};

} // namespace ow::net
