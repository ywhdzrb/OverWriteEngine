# 网络同步基础

头文件：`ow/net.hpp`

网络层只做状态和传输：快照（实体变换）、输入命令、编解码、客户端插值缓冲、预测回滚和 UDP socket。实体生命周期、移动逻辑、比赛规则由应用实现。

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

## 快照增量

头文件：`ow/net/delta.hpp`

以某个基线快照做差分，只传变化字段和删除的实体：

```cpp
auto delta = ow::net::makeSnapshotDelta(baseline, current);
auto bytes = ow::net::encodeSnapshotDelta(delta);
auto decoded = ow::net::decodeSnapshotDelta(bytes);
if (decoded) {
    auto full = ow::net::applySnapshotDelta(baseline, *decoded);
}
```

`changed_` 用位置/旋转/缩放字段掩码；基线中不存在且带全部字段的实体是出生，
基线有而当前没有的进 `removed_`（销毁）。应用结果的顺序是基线顺序 + 出生追加，
未置位字段保持基线值（`makeSnapshotDelta` 输出的 `EntityDelta` 只保证掩码字段有效）。
`applySnapshotDelta` 要求 `base.tick_ == delta.base_tick_`；重复/重叠 ID、缺字段的出生、
删除不存在的实体、非有限浮点都返回 `nullopt`。字段比较是 IEEE 数值相等：`+0.0/-0.0`
视为未变化，`q` 与 `-q` 视为旋转变化；未变化的 `+Inf` 会保留在基线里。delta 层不归一化
四元数（与全量 codec 不同），编码/解码保留子正规数与符号。编码为 28B 头 + 变长实体，
`changed_`/`removed_` 各自上限 1488，组合后超过 65507B 抛异常；没有实体所有权或
显式出生/销毁事件。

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
渲染，回滚应使用原始快照的 ack/tick/实体状态。服务器延迟补偿见下一节。

## 服务器延迟补偿

头文件：`ow/net/lag_compensation.hpp`

服务器每 tick 记录权威快照；收到客户端射击/交互时按客户端链路回溯：

```cpp
ow::net::LagCompensation lag({.capacity_ = 128, .max_rewind_ticks_ = 60});
lag.record(snapshot);  // tick 必须严格递增；重复/倒退返回 false

// 100ms RTT、60Hz、2 tick 插值延迟 → 回溯 5 tick；无历史返回 nullopt
auto rewound = lag.sampleForClient(server_tick, /*rtt=*/0.1f, /*tick_rate=*/60);
if (rewound) {
    // 用 rewound->entities_ 的变换放置碰撞体，再做射线/形状命中
}
```

`rewindTicks = ceil(rtt/2 * tick_rate) + interpolation_ticks`，夹到 `max_rewind_ticks_`；
正无穷 RTT 直接夹到上限，负 RTT/NaN 只保留插值延迟。采样按 tick 插值（位置/缩放 lerp、
旋转 slerp），早于/晚于历史夹到最早/最新，不外推；相邻快照的实体取并集。返回结果的
`tick_` 是请求 tick（越界时也是请求值），ack 取上界快照，调用方不要把 `tick_` 当作
实际数据时刻。只回溯变换，不内置命中盒/骨骼命中，碰撞形状与命中判定由应用提供。
容量决定最大可回溯时间，超出后丢弃最旧快照。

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

## 分片与重组

超过 MTU 的快照或消息用 `ow/net/fragment.hpp` 切分与重组：

```cpp
auto datagrams = ow::net::fragmentMessage(payload, message_id, 1200);
// 每个数据报 <= 1200B（含 12B 分片头），经 UDP 或可靠通道发送

ow::net::FragmentReassembler reassembler;
std::vector<std::byte> message;
for (const auto& datagram : received) {
    if (reassembler.push(datagram, message)) {
        // 收到完整消息
    }
}
```

分片头 12 字节：`message_id(u32) | index(u16) | count(u16) | payload_bytes(u16)`。
重组支持乱序；重复且内容一致的分片忽略；索引越界、总片数冲突、负载长度不符整条丢弃。
单消息上限 1MiB / 4096 片，最多保留 16 条未完成消息（超出淘汰最早一条）。
本层不做重传与超时，分片可靠性由 `ReliableChannel` 或应用层负责。

## 可靠消息通道

头文件：`ow/net/reliable.hpp`

UDP 上的应用层可靠消息（输入/事件等小包；快照仍走非可靠 UDP）：

```cpp
ow::net::ReliableChannel channel;
channel.enqueue(payload);
for (const auto& packet : channel.poll(now_seconds)) {
    sendDatagram(ow::net::encodeReliablePacket(packet));
}
// 收到数据报：
auto packet = ow::net::decodeReliablePacket(bytes);
auto messages = channel.receive(*packet);  // 本次按序可交付的消息
```

序号递增、ack 是累计确认点（`next_expected-1`），ack_bits 覆盖其后最多 32 个已收到的
乱序包；超时重传（默认 0.2s/8 次）、重复抑制、乱序缓冲后按序投递。接收窗口限制为 32，
超出窗口/缓冲满的包不缓存也不 ACK，由发送端重传；`poll` 同时产生新消息、重传和纯 ack 包。
包是 22B 头 + payload；单包 payload 上限 1024 字节（发送和接收都检查）；pending 默认 64，
超限后 `enqueue` 返回 false。没有加密，也不适合大快照。

拥塞控制（默认开启）：发送窗口按 AIMD 限制在途包数——初始 `initial_window_`（默认 4），
每收到 ack 慢启动 +1 包，达到 `max_window_`（默认/上限 32）封顶；超时重传或重试耗尽时
窗口减半（下限 1），连续超时降到 1。窗口满时 `poll` 只发送重传/纯 ack，新包等待 ack。
ack 带时间戳（`receive(packet, now)`）时更新平滑 RTT（RFC 6298；`smoothedRtt()`），
重传过的包按 Karn 算法不采样。`congestion_control_ = false` 恢复旧行为（一次发完，
只受 `max_pending_` 限制，RTT 估计同时停止），适合本地回环或自管带宽的场景。

失败语义：发送端某个缺口重试达到 `max_retries_` 后会丢弃并增加 `droppedCount()`，
但接收端已经通过 ack_bits 确认/缓冲的高序号消息可能永远等不到该缺口；出现
`droppedCount() > 0` 或确认存在不可恢复缺口时，应重建 `ReliableChannel` 并重新同步。
接收窗口丢弃的包不单独计数。

## 实体所有权与生命周期事件

头文件：`ow/net/ownership.hpp`

服务器权威的实体归属表，以及相邻快照之间实体出现/消失的显式事件：

```cpp
ow::net::OwnershipTable ownership;
ownership.setOwner(entity_id, peer_id);      // peer 0 = 服务器
ownership.canWrite(entity_id, peer_id);      // 服务器永远 true；客户端仅限自己拥有的实体
auto events = ow::net::makeEntityEvents(previous, current, ownership);
auto bytes = ow::net::encodeEntityEvents({tick, events});
```

`ownerOf` 对未登记实体返回 `nullopt`；`isOwnedBy` 是严格登记查询（未登记实体即使
peer 为 0 也返回 false），而 `canWrite(entity, 0)` 对服务器永远为 true。
`makeEntityEvents` 只比较实体 ID 集合：
新出现为 `Spawned`（owner 取归属表，未登记视为服务器），消失为 `Destroyed`；
顺序是 Spawned（按当前快照顺序）在前、Destroyed（按前一快照顺序）在后。
事件包为固定小端布局（12B 头 + 每事件 9B：kind/entity_id/owner），
单包上限 100 条（912B，适配可靠通道 1024B payload）；重复实体、未知 kind、
`Destroyed` 携带非零 owner 在编码时抛 `std::invalid_argument`，解码遇到同样情形
返回 `nullopt`。事件如何驱动音效/UI/销毁逻辑由应用决定，服务器通过可靠通道发送
事件包可保证到达。归属变更（换手）本身不产生事件，由应用在 `setOwner` 返回 true 时处理。

## 复制相关性

头文件：`ow/net/replication.hpp`

服务器按客户端位置与所有权裁剪快照：

```cpp
ow::net::ReplicationRule rule;
rule.max_distance_ = 120.0f;        // <= 0 或非有限 = 不限距离
rule.always_replicate_owned_ = true;
ow::net::ReplicationFilterStats stats;
auto filtered = ow::net::filterSnapshotForPeer(snapshot, ownership, peer_position,
                                               peer_id, rule, &stats);
```

只保留 tick/ack 与相关实体：自己拥有的实体不受距离限制，其余按欧氏距离剔除
（`max_distance_` <= 0 或非有限时不限）。每个客户端应维护自己的过滤后基线快照再做
`SnapshotDelta`；过滤导致的实体消失对客户端是正常的“离开视野”，不要当作全局销毁事件。

带宽预算：`selectReplicationSnapshot(...)` 在相关性过滤后按 `replicationPriority`
（己方实体 2+1/(1+d)，其余 1/(1+d)）从高到低保留，直到 `ReplicationBudget` 的
`max_entities_` 或 `max_bytes_`（按每实体 `bytes_per_entity_` 估算）用尽；输出仍按
原快照顺序，方便增量编码。两者都设 0 时不限。没有复制优先级插值/动态预算调整，
发送频率由应用调度。

多客户端：`ReplicationRouter` 维护每个 peer 的位置与预算，`buildSnapshots(snapshot,
ownership, rule)` 一次生成所有 peer 的裁剪后快照（按注册顺序）。路由只做快照生成，
不跟踪 ack/基线、不做发送调度；每个 peer 的基线快照与发送节奏由应用维护。

## 发送调度

头文件：`ow/net/schedule.hpp`。`ReplicationScheduler` 用每 peer 令牌桶限制复制带宽：

```cpp
ow::net::ReplicationScheduler scheduler({
    .bytes_per_second_ = 30000.0,
    .burst_seconds_ = 0.1,        // 桶容量 = 预算 * burst
    .min_interval_seconds_ = 0.05,
});
// 每 tick：按优先级依次尝试，高优先级先占用预算
if (scheduler.trySend(peer_id, snapshot_bytes, now_seconds)) {
    socket.sendTo(peer, encoded);
}
```

`canSend`/`availableBytes` 只查询，`trySend` 扣减令牌并记录发送时间；`min_interval_seconds`
限制同一 peer 的发送频率，`resetPeer`/`clear` 重置状态。调度器不做 ack 跟踪与基线
管理，那些仍由应用或 `ReliableChannel` 负责。

## 数据报加密

头文件：`ow/net/cipher.hpp`

```cpp
class MyAead final : public ow::net::DatagramCipher {
    // seal/open 内部可调用 libsodium、mbedTLS 等经过审计的实现；
    // nonce 递增与重放窗口由实现负责
};

ow::net::UdpSocket socket;
socket.open(0);
MyAead cipher(/* key */);
ow::net::EncryptedTransport transport(socket, cipher);

transport.sendTo(peer, plaintext);
std::vector<std::byte> out(1400);
ow::net::NetAddress from;
if (auto size = transport.receiveFrom(out, from, 0)) {
    // *size 字节明文
}
```

引擎不内置密码学算法。`DatagramCipher` 只约定 `overhead/seal/open`：`seal` 返回密文
长度（0 = 失败），`open` 认证失败必须返回 0 且不输出明文。`EncryptedTransport`
负责容量检查、收发与坏包计数，认证失败的包不会交给调用方。

## 限制

- 可靠消息通道只覆盖小消息，有 AIMD 拥塞控制（窗口/慢启动/RTT 估计）；
  加密与鉴权走 `DatagramCipher`/`EncryptedTransport` 接缝，引擎本身不提供算法，
  密钥协商与应用层协议由项目自行决定；快照走不可靠 UDP，可用 `SnapshotDelta`
  增量压缩减小体积。
- 有基础客户端预测/权威回滚重放（`PredictionBuffer`，pending 默认上限 256）和
  服务器端延迟补偿回溯（`LagCompensation`，按 RTT+插值延迟采样历史快照）；只回溯
  变换，没有内置命中盒/骨骼命中，命中判定由应用完成。可靠消息通道 `ReliableChannel`
  提供 ack/重传/选择确认/按序投递（累计 ack + 32 位窗口，payload ≤1024B），
  有 AIMD 拥塞控制与 RTT 估计，但无加密。
- 实体所有权是服务器权威的纯数据表（`OwnershipTable`），没有内置的输入/属性复制路由；
  出生/销毁可由 `makeEntityEvents` 生成显式事件，但事件包单包上限 100 条；
  增量编码单包仍受 65507B 限制（1488 个全字段出生需要回退全量/分片）。
- 实体数上限 1488（一包不超过 IPv4 UDP 65507 字节）；更大的快照可用
  `fragmentMessage`/`FragmentReassembler` 分片，可靠性由 `ReliableChannel` 负责；
  分片层不自动接入 `ReplicationRouter`。
- sequence 与 tick 都是 32 位不回绕；长时间会话需要上层复位/清空快照缓冲。
- `SnapshotBuffer` 容量小于 2 时按 2 处理；`sample()` 是全量采样路径。
- 单 World/单线程；网络收包线程与主线程的切换由调用方负责。
