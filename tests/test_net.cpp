// 网络基础测试：快照/输入编解码、快照缓冲插值、UDP 回环收发。
// 纯 CPU/本地 socket，不创建窗口。

#include <ow/net/codec.hpp>
#include <ow/net/snapshot_buffer.hpp>
#include <ow/net/socket.hpp>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

bool approx(float value, float expected, float tolerance) {
    return std::abs(value - expected) <= tolerance;
}

ow::net::EntityState makeEntity(std::uint32_t id, float x, float y = 0.0f,
                                float z = 0.0f) {
    ow::net::EntityState entity;
    entity.id_ = id;
    entity.position_ = {x, y, z};
    return entity;
}

} // namespace

int main() {
    using namespace ow::net;

    // 快照编解码
    {
        WorldSnapshot snapshot;
        snapshot.tick_ = 42;
        snapshot.acknowledged_input_ = 33;
        snapshot.entities_ = {makeEntity(7, 1.5f, 2.0f, -3.0f),
                              makeEntity(9, -1.0f, 0.25f, 8.0f)};
        snapshot.entities_[0].rotation_ =
            glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        snapshot.entities_[1].scale_ = {2.0f, 3.0f, 4.0f};
        const std::vector<std::byte> encoded = encodeSnapshot(snapshot);
        check(encoded.size() == 20U + 2U * 44U, "快照编码长度");
        const auto decoded = decodeSnapshot(encoded);
        check(decoded.has_value(), "快照解码");
        if (decoded) {
            check(decoded->tick_ == 42, "快照 tick");
            check(decoded->acknowledged_input_ == 33, "快照输入 ack");
            check(decoded->entities_.size() == 2, "快照实体数");
            if (decoded->entities_.size() == 2) {
                check(approx(decoded->entities_[0].position_.x, 1.5f, 1e-5f) &&
                          approx(decoded->entities_[1].position_.z, 8.0f, 1e-5f),
                      "快照位置往返");
                check(approx(decoded->entities_[1].scale_.y, 3.0f, 1e-5f),
                      "快照缩放往返");
                check(approx(glm::length(decoded->entities_[0].rotation_), 1.0f, 1e-5f),
                      "快照旋转归一化");
            }
        }
        // 截断/坏 magic/超量实体都拒绝
        std::vector<std::byte> truncated(encoded.begin(), encoded.end() - 1);
        check(!decodeSnapshot(truncated).has_value(), "截断快照拒绝");
        std::vector<std::byte> bad = encoded;
        bad[0] = std::byte{0};
        check(!decodeSnapshot(bad).has_value(), "坏 magic 拒绝");
        std::vector<std::byte> too_many = encoded;
        // count 字段在 offset 16，写 kMaxSnapshotEntities+1
        const std::uint32_t overflow = kMaxSnapshotEntities + 1U;
        too_many[16] = static_cast<std::byte>(overflow & 0xFFU);
        too_many[17] = static_cast<std::byte>((overflow >> 8U) & 0xFFU);
        too_many[18] = static_cast<std::byte>((overflow >> 16U) & 0xFFU);
        too_many[19] = static_cast<std::byte>((overflow >> 24U) & 0xFFU);
        check(!decodeSnapshot(too_many).has_value(), "超量快照拒绝");

        WorldSnapshot oversize;
        oversize.entities_.resize(kMaxSnapshotEntities + 1U);
        bool encode_threw = false;
        try {
            (void)encodeSnapshot(oversize);
        } catch (const std::invalid_argument&) {
            encode_threw = true;
        }
        check(encode_threw, "超量快照编码抛异常");

        WorldSnapshot duplicate;
        duplicate.tick_ = 2;
        duplicate.entities_ = {makeEntity(1, 0.0f), makeEntity(1, 1.0f)};
        bool duplicate_threw = false;
        try {
            (void)encodeSnapshot(duplicate);
        } catch (const std::invalid_argument&) {
            duplicate_threw = true;
        }
        check(duplicate_threw, "重复实体 ID 编码拒绝");

        // 极大但仍有限的四元数：double 归一化后必须保持单位长度
        WorldSnapshot huge;
        huge.tick_ = 1;
        EntityState huge_entity;
        huge_entity.id_ = 1;
        huge_entity.rotation_ = glm::quat(3.0e38f, 3.0e38f, 3.0e38f, 3.0e38f);
        huge.entities_.push_back(huge_entity);
        const auto huge_decoded = decodeSnapshot(encodeSnapshot(huge));
        check(huge_decoded.has_value(), "极大四元数解码");
        if (huge_decoded) {
            check(approx(glm::length(huge_decoded->entities_[0].rotation_), 1.0f, 1e-4f),
                  "极大四元数归一化");
        }
    }

    // 输入编解码
    {
        InputCommand input;
        input.sequence_ = 123;
        input.move_ = {0.5f, -0.25f};
        input.yaw_delta_ = 0.1f;
        input.pitch_delta_ = -0.05f;
        input.buttons_ = 0xA5U;
        const auto encoded = encodeInput(input);
        const auto decoded = decodeInput(encoded);
        check(decoded.has_value(), "输入解码");
        if (decoded) {
            check(decoded->sequence_ == 123 && decoded->buttons_ == 0xA5U,
                  "输入序列/按钮");
            check(approx(decoded->move_.x, 0.5f, 1e-6f) &&
                      approx(decoded->pitch_delta_, -0.05f, 1e-6f),
                  "输入浮点往返");
        }
        std::vector<std::byte> truncated(encoded.begin(), encoded.end() - 2);
        check(!decodeInput(truncated).has_value(), "截断输入拒绝");

        InputSequenceGate gate;
        check(gate.accept(1) && !gate.accept(1) && !gate.accept(0) && gate.accept(2),
              "输入 sequence 单调去重");
        check(gate.latest() == 2, "输入最新 sequence");
        gate.reset();
        check(gate.accept(1), "输入 sequence reset");
    }

    // 快照缓冲插值
    {
        SnapshotBuffer buffer(4);
        WorldSnapshot first;
        first.tick_ = 0;
        first.acknowledged_input_ = 3;
        first.entities_ = {makeEntity(1, 0.0f)};
        WorldSnapshot second;
        second.tick_ = 10;
        second.acknowledged_input_ = 7;
        second.entities_ = {makeEntity(1, 10.0f)};
        second.entities_[0].rotation_ =
            glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        buffer.push(first);
        buffer.push(second);
        buffer.push(second);  // 重复
        buffer.push(first);   // 旧包
        check(buffer.size() == 2 && buffer.latestTick() == 10, "缓冲去重/旧包");
        check(buffer.latestAcknowledgedInput() == 7, "缓冲最新输入 ack");

        const auto middle = buffer.sampleEntity(1, 5);
        check(middle.has_value(), "中点存在");
        if (middle) {
            check(approx(middle->position_.x, 5.0f, 2e-4f), "位置线性插值");
            const float expected_yaw = glm::radians(45.0f);
            const glm::vec3 forward =
                middle->rotation_ * glm::vec3(0.0f, 0.0f, 1.0f);
            check(approx(forward.x, std::sin(expected_yaw), 2e-3f) &&
                      approx(forward.z, std::cos(expected_yaw), 2e-3f),
                  "旋转 slerp");
        }
        const auto clamped = buffer.sampleEntity(1, 20);
        check(clamped.has_value() && approx(clamped->position_.x, 10.0f, 1e-4f),
              "超出最新 tick 夹到最新");
        const auto before = buffer.sampleEntity(1, 0);
        check(before.has_value() && approx(before->position_.x, 0.0f, 1e-4f),
              "早于最早 tick 夹到最早");
        check(!buffer.sampleEntity(99, 5).has_value(), "不存在的实体");

        const auto sampled = buffer.sample(5);
        check(sampled.has_value() && sampled->entities_.size() == 1,
              "整帧采样");
        if (sampled) {
            check(approx(sampled->entities_[0].position_.x, 5.0f, 2e-4f),
                  "整帧插值");
            check(sampled->acknowledged_input_ == 7, "整帧采样保留输入 ack");
        }

        // 容量淘汰
        SnapshotBuffer small(2);
        for (std::uint32_t tick = 0; tick < 5; ++tick) {
            WorldSnapshot snapshot;
            snapshot.tick_ = tick;
            snapshot.entities_ = {makeEntity(1, static_cast<float>(tick))};
            small.push(snapshot);
        }
        check(small.size() == 2 && small.latestTick() == 4, "容量淘汰");
        const auto old = small.sampleEntity(1, 0);
        check(old.has_value() && approx(old->position_.x, 3.0f, 1e-4f),
              "淘汰后夹到最早快照");
    }

    // UDP 回环
    {
        UdpSocket receiver;
        UdpSocket sender;
        check(receiver.open(0, "127.0.0.1"), "接收端 bind");
        check(sender.open(0, "127.0.0.1"), "发送端 bind");
        const std::uint16_t receiver_port = receiver.localPort();
        check(receiver_port != 0, "临时端口");
        const std::vector<std::byte> payload = encodeInput(InputCommand{});
        check(sender.sendTo(NetAddress{"127.0.0.1", receiver_port}, payload),
              "UDP 发送");
        std::vector<std::byte> received(payload.size());
        NetAddress from;
        const auto received_size = receiver.receiveFrom(received, from, 500);
        check(received_size.has_value() && *received_size == payload.size(),
              "UDP 接收长度");
        check(std::memcmp(received.data(), payload.data(), payload.size()) == 0,
              "UDP 内容一致");
        check(from.port_ == sender.localPort(), "UDP 来源端口");
        const auto none = receiver.receiveFrom(received, from, 0);
        check(!none.has_value(), "无数据超时");

        UdpSocket invalid;
        check(!invalid.open(0, "not-an-ip"), "非法 bind 地址拒绝");
        check(!sender.sendTo(NetAddress{"not-an-ip", receiver_port}, payload),
              "非法目标地址拒绝");
        UdpSocket duplicate;
        check(!duplicate.open(receiver_port, "127.0.0.1"), "UDP 端口独占");

        // 端到端：服务器快照 → UDP → 客户端解码/缓冲 → tick 5 插值
        WorldSnapshot snap0;
        snap0.tick_ = 0;
        snap0.entities_ = {makeEntity(5, 0.0f)};
        WorldSnapshot snap10;
        snap10.tick_ = 10;
        snap10.entities_ = {makeEntity(5, 10.0f)};
        SnapshotBuffer client_buffer(8);
        for (const WorldSnapshot& snapshot : {snap0, snap10}) {
            const auto packet = encodeSnapshot(snapshot);
            check(sender.sendTo(NetAddress{"127.0.0.1", receiver_port}, packet),
                  "发送快照");
            std::vector<std::byte> rx(packet.size());
            const auto rx_size = receiver.receiveFrom(rx, from, 500);
            check(rx_size.has_value(), "接收快照");
            if (rx_size) {
                const auto decoded_snapshot = decodeSnapshot(rx);
                check(decoded_snapshot.has_value(), "解码快照");
                if (decoded_snapshot) {
                    client_buffer.push(*decoded_snapshot);
                }
            }
        }
        const auto client_state = client_buffer.sampleEntity(5, 5);
        check(client_state.has_value() &&
                  approx(client_state->position_.x, 5.0f, 2e-4f),
              "UDP 快照端到端插值");
    }

    if (g_failures == 0) {
        std::printf("[OK] 网络基础：编解码/插值/UDP 回环\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] %d 项\n", g_failures);
    return 1;
}
