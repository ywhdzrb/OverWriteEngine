// 可靠消息通道测试：编解码、按序投递、丢失重传、重复抑制、selective ack、超时丢弃。
// 纯 CPU。

#include <ow/net/reliable.hpp>

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

std::vector<std::byte> bytes(const char* text) {
    std::vector<std::byte> out;
    for (const char* p = text; *p != '\0'; ++p) {
        out.push_back(static_cast<std::byte>(*p));
    }
    return out;
}

std::vector<std::string> toStrings(const std::vector<std::vector<std::byte>>& messages) {
    std::vector<std::string> out;
    for (const auto& message : messages) {
        std::string text;
        for (const std::byte value : message) {
            text.push_back(static_cast<char>(std::to_integer<unsigned char>(value)));
        }
        out.push_back(std::move(text));
    }
    return out;
}

bool equalBytes(const std::vector<std::byte>& a, const std::vector<std::byte>& b) {
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size()) == 0;
}

} // namespace

int main() {
    using namespace ow::net;

    // 编解码
    {
        ReliablePacket packet;
        packet.sequence_ = 5;
        packet.ack_ = 2;
        packet.ack_bits_ = 3;
        packet.payload_ = bytes("hello");
        const auto encoded = encodeReliablePacket(packet);
        check(encoded.size() == 22U + 5U, "可靠包编码长度");
        const auto decoded = decodeReliablePacket(encoded);
        check(decoded.has_value() && decoded->sequence_ == 5 && decoded->ack_ == 2 &&
                  decoded->ack_bits_ == 3 &&
                  equalBytes(decoded->payload_, packet.payload_),
              "可靠包编解码");
        std::vector<std::byte> truncated(encoded.begin(), encoded.end() - 1);
        check(!decodeReliablePacket(truncated).has_value(), "截断可靠包拒绝");
        std::vector<std::byte> bad = encoded;
        bad[0] = std::byte{0};
        check(!decodeReliablePacket(bad).has_value(), "坏 magic 拒绝");
        ReliablePacket ack_only;
        ack_only.ack_ = 7;
        const auto ack_encoded = encodeReliablePacket(ack_only);
        check(decodeReliablePacket(ack_encoded).has_value(), "ack-only 包");
        ReliablePacket too_large;
        too_large.sequence_ = 1;
        too_large.payload_.resize(kMaxReliablePayload + 1U);
        check(encodeReliablePacket(too_large).empty(), "超长可靠包拒绝");
    }

    const ReliableConfig config{.timeout_seconds_ = 0.2,
                                .max_retries_ = 2,
                                .max_pending_ = 8,
                                .max_payload_ = kMaxReliablePayload,
                                .receive_buffer_ = 8};
    ReliableChannel client(config);
    ReliableChannel server(config);

    // 三条消息：服务端按序投递，ack-only 回包清空 pending
    {
        check(client.enqueue(bytes("a")), "入队 a");
        check(client.enqueue(bytes("b")), "入队 b");
        check(client.enqueue(bytes("c")), "入队 c");
        auto packets = client.poll(0.0);
        check(packets.size() == 3, "首次 poll 发送三条");
        std::vector<std::string> delivered;
        for (const auto& packet : packets) {
            for (const auto& message : toStrings(server.receive(packet))) {
                delivered.push_back(message);
            }
        }
        check(delivered == std::vector<std::string>{"a", "b", "c"}, "服务端按序投递");
        const auto server_packets = server.poll(0.0);
        check(server_packets.size() == 1 && server_packets[0].sequence_ == 0,
              "服务端回 ack-only");
        for (const auto& packet : server_packets) {
            check(client.receive(packet).empty(), "ack 无 payload");
        }
        check(client.pendingCount() == 0, "ack 后 pending 清空");
    }

    // 丢失 + 超时重传
    {
        check(client.enqueue(bytes("retry")), "重传入队");
        const auto first = client.poll(0.0);
        check(first.size() == 1, "首次发送");
        const auto no_retry = client.poll(0.1);
        check(no_retry.empty(), "未超时不重传");
        const auto retry = client.poll(0.21);
        check(retry.size() == 1 && retry[0].sequence_ == 4, "超时重传");
        for (const auto& message : server.receive(retry[0])) {
            check(toStrings({message}).front() == "retry", "重传内容");
        }
        const auto ack = server.poll(0.21);
        for (const auto& packet : ack) {
            (void)client.receive(packet);
        }
        check(client.pendingCount() == 0, "重传 ack 清空");
    }

    // 乱序：先收 3 再收 1/2，服务端仍按 1,2,3 投递
    {
        (void)client.enqueue(bytes("one"));
        (void)client.enqueue(bytes("two"));
        (void)client.enqueue(bytes("three"));
        const auto packets = client.poll(0.3);
        check(packets.size() == 3, "乱序三包");
        std::vector<std::string> delivered;
        for (const auto& message : toStrings(server.receive(packets[2]))) {
            delivered.push_back(message);
        }
        check(delivered.empty(), "先到 seq3 缓冲不投递");
        for (const auto& message : toStrings(server.receive(packets[0]))) {
            delivered.push_back(message);
        }
        for (const auto& message : toStrings(server.receive(packets[1]))) {
            delivered.push_back(message);
        }
        check(delivered == std::vector<std::string>{"one", "two", "three"},
              "乱序按序投递");

        const auto ack = server.poll(0.3);
        for (const auto& packet : ack) {
            (void)client.receive(packet);
        }
        check(client.pendingCount() == 0, "乱序 ack 清空");
    }

    // selective ack：收到 3 和 1 时，客户端只保留 2
    {
        (void)client.enqueue(bytes("a2"));
        (void)client.enqueue(bytes("b2"));
        (void)client.enqueue(bytes("c2"));
        const auto packets = client.poll(0.4);
        (void)server.receive(packets[2]);
        (void)server.receive(packets[0]);
        const auto ack = server.poll(0.4);
        for (const auto& packet : ack) {
            (void)client.receive(packet);
        }
        check(client.pendingCount() == 1, "selective ack 只保留缺失包");
        (void)server.receive(packets[1]);
        const auto final_ack = server.poll(0.4);
        for (const auto& packet : final_ack) {
            (void)client.receive(packet);
        }
        check(client.pendingCount() == 0, "补齐后清空");
    }

    // 重复包不重复投递
    {
        (void)client.enqueue(bytes("dup"));
        const auto packet = client.poll(0.5).front();
        (void)server.receive(packet);
        check(server.receive(packet).empty(), "重复包不重复投递");
        for (const auto& ack : server.poll(0.5)) {
            (void)client.receive(ack);
        }
        check(client.pendingCount() == 0, "重复包 ack 清空");
    }

    // 超出接收窗口的包不能被 ACK；补洞后发送端重传，最终仍能投递
    {
        ReliableConfig small = config;
        small.receive_buffer_ = 4;
        small.congestion_control_ = false;  // 本测试只验证接收窗口边界
        ReliableChannel tx(small);
        ReliableChannel rx(small);
        for (int i = 1; i <= 6; ++i) {
            (void)tx.enqueue(bytes(std::to_string(i).c_str()));
        }
        const auto packets = tx.poll(0.0);
        check(packets.size() == 6, "窗口测试发送 6 条");
        check(rx.receive(packets[5]).empty(), "超窗 seq6 不投递");
        check(rx.poll(0.0).empty(), "超窗 seq6 不 ACK");
        std::vector<std::string> delivered;
        for (int i = 0; i < 5; ++i) {
            for (const auto& message : toStrings(rx.receive(packets[static_cast<std::size_t>(i)]))) {
                delivered.push_back(message);
            }
        }
        check(delivered == std::vector<std::string>{"1", "2", "3", "4", "5"},
              "补洞前按序投递");
        for (const auto& ack : rx.poll(0.0)) {
            (void)tx.receive(ack);
        }
        check(tx.pendingCount() == 1, "超窗 seq6 仍待确认");
        const auto retry = tx.poll(0.3);
        check(retry.size() == 1 && retry[0].sequence_ == 6, "seq6 超时重传");
        bool got_six = false;
        for (const auto& message : rx.receive(retry[0])) {
            got_six = toStrings({message}).front() == "6";
        }
        check(got_six, "seq6 重传后投递");
    }

    // 32 位 ack 窗口边界：offset 32 不允许缓冲，必须等累计确认推进
    {
        ReliableConfig window = config;
        window.receive_buffer_ = 32;
        window.max_pending_ = 64;
        window.congestion_control_ = false;  // 本测试只验证 32 位 ack 边界
        ReliableChannel tx(window);
        ReliableChannel rx(window);
        for (int i = 1; i <= 33; ++i) {
            (void)tx.enqueue(bytes("w"));
        }
        const auto packets = tx.poll(0.0);
        check(packets.size() == 33, "窗口边界发送 33 条");
        check(rx.receive(packets[32]).empty(), "offset 32 不缓存");
        check(rx.poll(0.0).empty(), "offset 32 不 ACK");
        for (int i = 0; i < 32; ++i) {
            (void)rx.receive(packets[static_cast<std::size_t>(i)]);
        }
        for (const auto& ack : rx.poll(0.0)) {
            (void)tx.receive(ack);
        }
        check(tx.pendingCount() == 1, "offset 32 仍 pending");
        const auto retry = tx.poll(0.3);
        check(retry.size() == 1 && retry[0].sequence_ == 33, "窗口边界重传");
        check(!rx.receive(retry[0]).empty(), "窗口边界重传投递");
    }

    // 接收侧 max_payload 限制：超限包不投递也不 ACK
    {
        ReliableConfig small = config;
        small.max_payload_ = 8;
        ReliableChannel rx(small);
        ReliablePacket too_large;
        too_large.sequence_ = 1;
        too_large.payload_.resize(16);
        check(rx.receive(too_large).empty(), "接收超限 payload 拒绝");
        check(rx.poll(0.0).empty(), "接收超限 payload 不 ACK");
    }
    {
        ReliableConfig short_config = config;
        short_config.max_retries_ = 1;
        ReliableChannel drop_client(short_config);
        (void)drop_client.enqueue(bytes("lost"));
        check(drop_client.poll(0.0).size() == 1, "首次发送 lost");
        check(drop_client.poll(0.21).size() == 1, "第一次重传");
        check(drop_client.poll(0.42).empty() && drop_client.pendingCount() == 0 &&
                  drop_client.droppedCount() == 1,
              "超过重试次数丢弃");
    }

    // 拥塞控制：初始窗口限制在途包数，ack 后窗口增长
    {
        ReliableConfig cc = config;
        cc.max_pending_ = 64;
        cc.initial_window_ = 4;
        cc.max_window_ = 8;
        ReliableChannel tx(cc);
        ReliableChannel rx(cc);
        for (int i = 0; i < 6; ++i) {
            check(tx.enqueue(bytes("cc")), "拥塞控制入队");
        }
        const auto first = tx.poll(0.0);
        check(first.size() == 4, "初始窗口只发 4 条");
        check(tx.inFlight() == 4 && tx.congestionWindow() == 4.0, "在途数等于窗口");
        check(tx.poll(0.01).empty(), "窗口满不再发新包");
        std::vector<std::string> delivered;
        for (const auto& packet : first) {
            for (const auto& message : toStrings(rx.receive(packet))) {
                delivered.push_back(message);
            }
        }
        check(delivered.size() == 4, "服务端收到 4 条");
        for (const auto& ack : rx.poll(0.01)) {
            (void)tx.receive(ack, 0.01);
        }
        check(tx.congestionWindow() > 4.0, "ack 后慢启动窗口增长");
        check(tx.pendingCount() == 2, "剩余 2 条待发");
        const auto second = tx.poll(0.02);
        check(second.size() == 2, "窗口打开后发送剩余包");
        for (const auto& packet : second) {
            (void)rx.receive(packet);
        }
        for (const auto& ack : rx.poll(0.02)) {
            (void)tx.receive(ack, 0.02);
        }
        check(tx.pendingCount() == 0, "全部确认");
        check(tx.congestionWindow() <= 8.0, "窗口不超过上限");
    }

    // RTT 采样：第一次 ack 得到约等于单向延迟的 SRTT
    {
        ReliableConfig cc = config;
        ReliableChannel tx(cc);
        ReliableChannel rx(cc);
        check(tx.enqueue(bytes("rtt")), "RTT 入队");
        const auto packets = tx.poll(0.0);
        (void)rx.receive(packets[0]);
        const auto ack = rx.poll(0.1);
        check(!ack.empty(), "RTT ack 生成");
        for (const auto& packet : ack) {
            (void)tx.receive(packet, 0.1);
        }
        check(tx.smoothedRtt() > 0.09 && tx.smoothedRtt() < 0.11, "RTT 采样约 100ms");
        check(tx.pendingCount() == 0, "RTT 包确认");
    }

    // Karn：重传过的包被确认时不采样 RTT
    {
        ReliableConfig cc = config;
        ReliableChannel tx(cc);
        ReliableChannel rx(cc);
        (void)tx.enqueue(bytes("karn"));
        (void)tx.poll(0.0);
        const auto retry = tx.poll(0.21);
        check(retry.size() == 1, "Karn 重传");
        (void)rx.receive(retry[0]);
        for (const auto& ack : rx.poll(0.22)) {
            (void)tx.receive(ack, 0.22);
        }
        check(tx.pendingCount() == 0 && tx.smoothedRtt() == 0.0,
              "重传包不采样 RTT");
    }

    // 超时视为拥塞信号：窗口减半（多次超时降到 1）
    {
        ReliableConfig cc = config;
        cc.initial_window_ = 4;
        cc.max_window_ = 8;
        ReliableChannel tx(cc);
        for (int i = 0; i < 4; ++i) {
            (void)tx.enqueue(bytes("loss"));
        }
        check(tx.poll(0.0).size() == 4, "丢包前满窗发送");
        const auto retransmitted = tx.poll(0.21);
        check(retransmitted.size() == 4, "超时重传全部在途包");
        check(tx.congestionWindow() == 1.0, "连续超时窗口降到 1");
        check(tx.inFlight() == 4, "重传包仍在途");
    }

    // 关闭拥塞控制：恢复旧行为（一次发完）
    {
        ReliableConfig no_cc = config;
        no_cc.congestion_control_ = false;
        no_cc.max_pending_ = 32;
        ReliableChannel tx(no_cc);
        for (int i = 0; i < 16; ++i) {
            check(tx.enqueue(bytes("x")), "关闭拥塞入队");
        }
        check(tx.poll(0.0).size() == 16, "关闭拥塞控制一次发完");
        check(tx.congestionWindow() == 32.0, "关闭时窗口为上限");
    }

    if (g_failures == 0) {
        std::printf("[OK] 可靠通道：编解码/按序/重传/重复/selective ack/超时\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] %d 项\n", g_failures);
    return 1;
}
