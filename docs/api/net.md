# 网络同步基础

头文件：`ow/net.hpp`

覆盖 `ow::net` 的公开行为：快照（实体变换）、输入命令、编解码、客户端插值缓冲、客户端预测/回滚和 UDP socket。只提供状态/传输层；实体生命周期、移动逻辑、比赛规则由应用实现。

## 快照

```cpp
#include <ow/net.hpp>

ow::net::WorldSnapshot snapshot;
snapshot.tick_ = 120;
snapshot.acknowledged_input_ = 42;  // 服务器已处理的最新输入 sequence
snapshot.entities_.push_back({.id_ = 7,
                              .position_ = {1.0f, 0.0f, 3.0f},
                              .rotation_ = glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                              .scale_ = {1.0f, 1.0f, 1.0f}});

std::vector<std::byte> packet = ow::net::encodeSnapshot(snapshot);
auto decoded = ow::net::decodeSnapshot(packet);
if (decoded) {
    // 使用 *decoded
}
```

编码是固定小端布局，带 magic/version/实体数上限（1488，保证一包不超过
IPv4 UDP 的 65507 字节）。解码截断、坏 magic、超量实体、非有限浮点返回
`std::nullopt`；编码超过实体上限抛 `std::invalid_argument`。

```cpp
ow::net::InputCommand input;
input.sequence_ = 42;
input.move_ = {0.0f, 1.0f};
input.yaw_delta_ = 0.02f;
auto bytes = ow::net::encodeInput(input);

ow::net::InputSequenceGate gate;
gate.accept(input.sequence_);  // 只接受更大的 sequence，重复/乱序返回 false
```

## 客户端插值

```cpp
ow::net::SnapshotBuffer buffer(16);
if (decoded) {
    buffer.push(*decoded);  // 按 tick 排序，旧包/重复包丢弃
}

// 渲染 tick = 最新 tick - 插值延迟（例如 2 个 tick）
const auto state = buffer.sampleEntity(entity_id, buffer.latestTick() - 2);
```

位置/缩放线性插值，旋转 `slerp`；超出缓冲范围时夹到最早/最新快照，不做外推。`sample(tick)` 返回实体并集。

## 客户端预测/回滚

```cpp
ow::net::PredictionBuffer<PlayerState> prediction;
prediction.reset(authoritative_state, snapshot.acknowledged_input_);

// 输入帧：立即本地模拟
prediction.apply(command, delta_seconds, [](const PlayerState& s, const auto& cmd, float dt) {
    return simulate(s, cmd, dt);
});

// 收到权威快照：丢弃 acked 之前的输入，从权威状态重放剩余输入
prediction.reconcile(authoritative_state, snapshot.acknowledged_input_, snapshot.tick_,
                     [](const PlayerState& s, const auto& cmd, float dt) {
                         return simulate(s, cmd, dt);
                     });
```

`WorldSnapshot::acknowledged_input_` 是服务器已处理的最新输入 sequence。预测缓冲只保存
未确认输入和当前状态；模拟函数、玩家状态由应用提供。ack 更低或 tick 更旧/相同的快照
会被忽略（UDP 乱序），重复/回退 sequence 的输入不会重复模拟；输入 sequence 从 1 开始
（0 视为未确认）。未确认输入默认上限 256（构造参数，0 会夹到 1），满时 `apply` 丢弃
新输入，调用方应检查 `full()/pendingCount()` 做背压。`SnapshotBuffer` 的
`latestAcknowledgedInput()` 和 `sample().acknowledged_input_` 提供 ack；插值采样用于
渲染，回滚应使用原始快照的 ack/tick/实体状态。没有服务器延迟补偿或回退命中判定。

## UDP

```cpp
ow::net::UdpSocket socket;
socket.open(7777);  // port=0 取临时端口

ow::net::NetAddress peer{"127.0.0.1", 7778};
socket.sendTo(peer, bytes);

std::byte storage[2048];
ow::net::NetAddress from;
if (auto size = socket.receiveFrom(std::span(storage), from, /*timeout_ms=*/16)) {
    // 处理数据
}
```

`receiveFrom` 用 `poll` 超时；`timeout_ms=0` 非阻塞，负数阻塞。缓冲区不足时
数据报被截断（返回缓冲区长度），调用方应使用 ≥65507 字节的缓冲。空数据报
返回 `nullopt`。Linux/POSIX 实现，单线程收发包。

## 限制

- 没有可靠传输、重传、拥塞控制、加密或鉴权。
- 有基础客户端预测/权威回滚重放（`PredictionBuffer`，pending 默认上限 256），
  但没有服务器延迟补偿或回退命中判定。
- 没有实体出生/销毁、所有权、增量/差分压缩；快照是全量。
- 实体数上限 1488（一包不超过 IPv4 UDP 65507 字节）；更大的世界需要分片/可靠传输。
- sequence 与 tick 都是 32 位不回绕；长时间会话需要上层复位/清空快照缓冲。
- `SnapshotBuffer` 容量小于 2 时按 2 处理；`sample()` 是全量采样路径。
- 单 World/单线程；网络收包线程与主线程的切换由调用方负责。
