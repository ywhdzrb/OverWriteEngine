// UDP socket 实现（Linux/POSIX）。
#include "ow/net/socket.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>

namespace ow::net {
namespace {

bool fillAddress(const NetAddress& address, sockaddr_in& result) {
    result = sockaddr_in{};
    result.sin_family = AF_INET;
    result.sin_port = htons(address.port_);
    return inet_pton(AF_INET, address.address_.c_str(), &result.sin_addr) == 1;
}

} // namespace

UdpSocket::UdpSocket() = default;

UdpSocket::~UdpSocket() {
    close();
}

bool UdpSocket::open(std::uint16_t bind_port, const std::string& bind_address) {
    close();
    fd_ = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd_ < 0) {
        return false;
    }
    sockaddr_in local{};
    if (!fillAddress(NetAddress{bind_address, bind_port}, local)) {
        close();
        return false;
    }
    if (::bind(fd_, reinterpret_cast<const sockaddr*>(&local), sizeof(local)) < 0) {
        close();
        return false;
    }
    return true;
}

void UdpSocket::close() noexcept {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

bool UdpSocket::valid() const noexcept {
    return fd_ >= 0;
}

std::uint16_t UdpSocket::localPort() const noexcept {
    if (fd_ < 0) {
        return 0;
    }
    sockaddr_in address{};
    socklen_t length = sizeof(address);
    if (getsockname(fd_, reinterpret_cast<sockaddr*>(&address), &length) < 0) {
        return 0;
    }
    return ntohs(address.sin_port);
}

bool UdpSocket::sendTo(const NetAddress& destination,
                       std::span<const std::byte> data) const {
    if (fd_ < 0 || data.empty()) {
        return false;
    }
    sockaddr_in target{};
    if (!fillAddress(destination, target)) {
        return false;
    }
    const ssize_t sent =
        ::sendto(fd_, data.data(), data.size(), 0,
                 reinterpret_cast<const sockaddr*>(&target), sizeof(target));
    return sent == static_cast<ssize_t>(data.size());
}

std::optional<std::size_t> UdpSocket::receiveFrom(std::span<std::byte> out,
                                                  NetAddress& from,
                                                  int timeout_ms) const {
    if (fd_ < 0 || out.empty()) {
        return std::nullopt;
    }
    pollfd descriptor{};
    descriptor.fd = fd_;
    descriptor.events = POLLIN;
    const int ready = ::poll(&descriptor, 1, timeout_ms);
    if (ready <= 0 || (descriptor.revents & POLLIN) == 0) {
        return std::nullopt;
    }
    sockaddr_in source{};
    socklen_t source_length = sizeof(source);
    const ssize_t received =
        ::recvfrom(fd_, out.data(), out.size(), 0,
                   reinterpret_cast<sockaddr*>(&source), &source_length);
    if (received <= 0) {
        return std::nullopt;
    }
    char address_text[INET_ADDRSTRLEN] = {};
    if (inet_ntop(AF_INET, &source.sin_addr, address_text, sizeof(address_text)) != nullptr) {
        from.address_ = address_text;
    }
    from.port_ = ntohs(source.sin_port);
    return static_cast<std::size_t>(received);
}

} // namespace ow::net
