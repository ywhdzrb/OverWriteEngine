// 网络分片/重组测试：多片乱序、空消息、丢片、重复、冲突、畸形与淘汰。

#include <ow/net/fragment.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <stdexcept>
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

std::vector<std::byte> makeMessage(std::size_t size) {
    std::vector<std::byte> message(size);
    for (std::size_t i = 0; i < size; ++i) {
        message[i] = static_cast<std::byte>((i * 37U + 11U) & 0xFFU);
    }
    return message;
}

} // namespace

int main() {
    using namespace ow::net;

    const std::vector<std::byte> message = makeMessage(2500);
    const auto fragments = fragmentMessage(message, 7, 1200);
    check(fragments.size() == 3, "2500B 消息切成 3 片");
    check(fragments[0].size() <= 1200 && fragments[1].size() <= 1200 &&
              fragments[2].size() <= 1200,
          "每片不超过 1200B");

    FragmentReassembler reassembler;
    std::vector<std::byte> assembled;
    check(!reassembler.push(fragments[1], assembled), "乱序第二片未完成");
    check(!reassembler.push(fragments[0], assembled), "乱序第一片未完成");
    check(reassembler.push(fragments[2], assembled), "最后一片完成重组");
    check(assembled == message, "重组内容与原文一致");
    check(reassembler.stats().completed_ == 1, "完成计数");
    check(reassembler.pendingCount() == 0, "完成后无挂起消息");

    // 空消息
    const auto empty = fragmentMessage({}, 8, 1200);
    check(empty.size() == 1 && empty[0].size() == kFragmentHeaderBytes,
          "空消息生成一个空负载分片");
    check(reassembler.push(empty[0], assembled) && assembled.empty(),
          "空消息重组为空");

    // 丢片：缺最后一片不完成
    const std::vector<std::byte> lossy = makeMessage(1500);
    const auto lossy_fragments = fragmentMessage(lossy, 9, 700);
    check(lossy_fragments.size() == 3, "1500B 切成 3 片（700B 上限）");
    check(!reassembler.push(lossy_fragments[0], assembled) &&
              !reassembler.push(lossy_fragments[1], assembled),
          "缺片不完成");
    check(reassembler.pendingCount() == 1, "缺片保留挂起状态");
    reassembler.clear();

    // 重复分片：内容一致忽略，其余继续
    check(!reassembler.push(lossy_fragments[0], assembled), "首片");
    check(!reassembler.push(lossy_fragments[0], assembled), "重复首片被忽略");
    check(!reassembler.push(lossy_fragments[1], assembled), "第二片");
    check(reassembler.push(lossy_fragments[2], assembled), "重复后仍能完成");
    check(assembled == lossy, "重复分片不破坏内容");

    // 冲突：同一 message_id 的总片数变化，整条丢弃
    const auto other = fragmentMessage(makeMessage(2500), 9, 700);
    FragmentReassembler conflict;
    std::vector<std::byte> ignored;
    check(!conflict.push(lossy_fragments[0], ignored), "冲突前首片");
    check(!conflict.push(other[0], ignored), "总片数冲突被拒绝");
    check(conflict.pendingCount() == 0, "冲突消息被丢弃");

    // 畸形数据
    FragmentReassembler malformed;
    const std::vector<std::byte> short_datagram(5);
    check(!malformed.push(short_datagram, ignored), "短于分片头被拒绝");
    std::vector<std::byte> broken = fragments[0];
    broken[8] = std::byte{0};  // payload_bytes 与实际长度不符
    check(!malformed.push(broken, ignored), "负载长度不符被拒绝");
    check(malformed.stats().dropped_ == 2, "畸形数据丢弃计数");

    // 挂起消息淘汰：上限 2，第三条到达时丢最早一条
    FragmentReassembler bounded(2);
    const auto a = fragmentMessage(makeMessage(400), 1, 200);
    const auto b = fragmentMessage(makeMessage(400), 2, 200);
    const auto c = fragmentMessage(makeMessage(400), 3, 200);
    check(!bounded.push(a[0], ignored), "A 首片");
    check(!bounded.push(b[0], ignored), "B 首片");
    check(!bounded.push(c[0], ignored), "C 首片触发淘汰");
    check(bounded.pendingCount() == 2, "挂起消息不超过上限");
    bool b_completed = false;
    for (std::size_t i = 1; i < b.size(); ++i) {
        b_completed = bounded.push(b[i], ignored);
    }
    check(b_completed, "未被淘汰的 B 可完成");

    // 参数检查
    bool threw = false;
    try {
        (void)fragmentMessage(makeMessage(4), 1, kFragmentHeaderBytes);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "过小的数据报上限被拒绝");
    threw = false;
    try {
        (void)fragmentMessage(makeMessage(kMaxFragmentMessageBytes + 1), 1, 1200);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    check(threw, "超过 1MiB 的消息被拒绝");

    if (g_failures == 0) {
        std::printf("[OK] 网络分片/重组全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
