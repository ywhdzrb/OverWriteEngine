// 数据报加密接缝测试：DatagramCipher 接口、EncryptedTransport 收发与坏包拒绝。
// 测试 cipher 只做异或 + 校验和，仅用于验证接缝，不是密码学实现。

#include <ow/net/cipher.hpp>
#include <ow/net/socket.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (condition) {
        std::printf("[OK] %s\n", what);
    } else {
        std::printf("[FAIL] %s\n", what);
        ++g_failures;
    }
}

// 测试 cipher：1 字节密钥 + 异或负载 + 4 字节校验和。
// 不能满足机密性/完整性要求，仅验证 EncryptedTransport 的调用约定。
class XorTestCipher final : public ow::net::DatagramCipher {
public:
    explicit XorTestCipher(std::uint8_t key) : key_(key) {}

    [[nodiscard]] std::size_t overhead() const noexcept override { return 5; }

    [[nodiscard]] std::size_t seal(std::span<const std::byte> plaintext,
                                   std::span<std::byte> ciphertext) override {
        if (ciphertext.size() < plaintext.size() + overhead()) {
            return 0;
        }
        ciphertext[0] = static_cast<std::byte>(key_);
        for (std::size_t i = 0; i < plaintext.size(); ++i) {
            ciphertext[1 + i] = plaintext[i] ^ static_cast<std::byte>(key_);
        }
        const std::uint32_t checksum = checksumOf(plaintext);
        std::memcpy(ciphertext.data() + 1 + plaintext.size(), &checksum,
                    sizeof(checksum));
        return plaintext.size() + overhead();
    }

    [[nodiscard]] std::size_t open(std::span<const std::byte> ciphertext,
                                   std::span<std::byte> plaintext) override {
        if (ciphertext.size() < overhead()) {
            return 0;
        }
        const std::size_t size = ciphertext.size() - overhead();
        if (plaintext.size() < size) {
            return 0;
        }
        const auto key = ciphertext[0];
        for (std::size_t i = 0; i < size; ++i) {
            plaintext[i] = ciphertext[1 + i] ^ key;
        }
        std::uint32_t stored = 0;
        std::memcpy(&stored, ciphertext.data() + 1 + size, sizeof(stored));
        if (stored != checksumOf(plaintext.first(size))) {
            return 0;
        }
        return size;
    }

private:
    static std::uint32_t checksumOf(std::span<const std::byte> data) {
        std::uint32_t sum = 2166136261U;
        for (const std::byte value : data) {
            sum = (sum ^ static_cast<std::uint32_t>(value)) * 16777619U;
        }
        return sum;
    }

    std::uint8_t key_ = 0;
};

std::span<const std::byte> asBytes(const std::string& text) {
    return std::span<const std::byte>(reinterpret_cast<const std::byte*>(text.data()),
                                      text.size());
}

} // namespace

int main() {
    using namespace ow::net;

    XorTestCipher cipher(0xA5U);
    {
        const std::string message = "hello encrypted datagram";
        std::vector<std::byte> sealed(message.size() + cipher.overhead());
        const std::size_t sealed_size = cipher.seal(asBytes(message), sealed);
        check(sealed_size == message.size() + 5, "seal 返回密文长度");
        std::vector<std::byte> opened(message.size());
        const std::size_t opened_size = cipher.open(sealed, opened);
        check(opened_size == message.size(), "open 返回明文长度");
        check(std::memcmp(opened.data(), message.data(), message.size()) == 0,
              "加解密 round-trip");

        // 篡改一个字节：校验和必须拒绝
        sealed[2] ^= std::byte{0x01};
        check(cipher.open(sealed, opened) == 0, "篡改密文被拒绝");

        // 错误密钥：解出的明文校验和不匹配
        sealed = std::vector<std::byte>(message.size() + cipher.overhead());
        cipher.seal(asBytes(message), sealed);
        sealed[0] = std::byte{0x00};
        check(cipher.open(sealed, opened) == 0, "错误密钥被拒绝");

        // 容量不足
        std::vector<std::byte> too_small(message.size());
        check(cipher.seal(asBytes(message), too_small) == 0, "seal 容量不足返回 0");
        check(cipher.open(sealed, std::span<std::byte>{}) == 0, "open 空输出返回 0");
    }

    // EncryptedTransport：两个本地 socket 互发
    {
        UdpSocket sender;
        UdpSocket receiver;
        check(sender.open(0, "127.0.0.1") && receiver.open(0, "127.0.0.1"),
              "本地 UDP socket 打开");
        XorTestCipher sender_cipher(0x5AU);
        XorTestCipher receiver_cipher(0x5AU);
        EncryptedTransport sender_transport(sender, sender_cipher);
        EncryptedTransport receiver_transport(receiver, receiver_cipher);

        const NetAddress target{"127.0.0.1", receiver.localPort()};
        const std::string message = "encrypted hello";
        check(sender_transport.sendTo(target, asBytes(message)), "加密发送成功");

        std::vector<std::byte> out(128);
        NetAddress from;
        const std::optional<std::size_t> received =
            receiver_transport.receiveFrom(out, from, 1000);
        check(received.has_value() && *received == message.size(), "加密接收长度");
        check(received.has_value() &&
                  std::memcmp(out.data(), message.data(), message.size()) == 0,
              "加密接收内容");
        check(from.port_ == sender.localPort(), "来源端口正确");

        // 超长明文拒绝（kMaxDatagramSize - overhead）
        std::vector<std::byte> oversized(kMaxDatagramSize, std::byte{0});
        check(!sender_transport.sendTo(target, oversized), "超长明文拒绝");

        // 直接发坏包：接收端计拒绝并返回 nullopt
        const std::byte garbage[] = {std::byte{0x11}, std::byte{0x22}};
        check(sender.sendTo(target, garbage), "裸 socket 发送坏包");
        const std::optional<std::size_t> rejected =
            receiver_transport.receiveFrom(out, from, 1000);
        check(!rejected.has_value(), "坏包不返回明文");
        check(receiver_transport.rejectedDatagrams() == 1, "坏包计数");

        // 密文长度合法但内容被篡改：拒绝
        std::vector<std::byte> sealed(message.size() + sender_cipher.overhead());
        const std::size_t sealed_size = sender_cipher.seal(asBytes(message), sealed);
        sealed[3] ^= std::byte{0xFF};
        check(sender.sendTo(target,
                            std::span<const std::byte>(sealed.data(), sealed_size)),
              "发送篡改密文");
        check(!receiver_transport.receiveFrom(out, from, 1000).has_value(),
              "篡改密文拒绝");
        check(receiver_transport.rejectedDatagrams() == 2, "篡改密文计数");
    }

    if (g_failures == 0) {
        std::printf("[OK] 数据报加密接缝全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
