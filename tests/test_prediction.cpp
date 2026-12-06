// 客户端预测/回滚测试：本地输入立即应用，权威快照 ack 后从确认点重放未确认输入。
// 纯 CPU。

#include <ow/net/prediction.hpp>

#include <cmath>
#include <cstdio>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

bool approx(float value, float expected, float tolerance = 1e-5f) {
    return std::abs(value - expected) <= tolerance;
}

struct TestState {
    float x = 0.0f;
    float y = 0.0f;
};

TestState simulate(const TestState& state, const ow::net::InputCommand& command,
                   float delta_seconds) {
    TestState next = state;
    next.x += command.move_.x * delta_seconds;
    next.y += command.move_.y * delta_seconds;
    return next;
}

ow::net::InputCommand input(std::uint32_t sequence, float x, float y) {
    ow::net::InputCommand command;
    command.sequence_ = sequence;
    command.move_ = {x, y};
    return command;
}

} // namespace

int main() {
    using namespace ow::net;

    PredictionBuffer<TestState> buffer;
    buffer.reset({0.0f, 0.0f}, 0);
    check(buffer.pendingCount() == 0, "reset 清空 pending");

    buffer.apply(input(1, 1.0f, 0.0f), 0.1f, simulate);
    buffer.apply(input(2, 1.0f, 0.0f), 0.1f, simulate);
    buffer.apply(input(3, 0.0f, 1.0f), 0.1f, simulate);
    check(approx(buffer.predicted().x, 0.2f) && approx(buffer.predicted().y, 0.1f),
          "本地预测累计");
    check(buffer.pendingCount() == 3, "pending 数量");

    // 权威只确认 seq1，且它模拟出的 x 与客户端不同（例如服务器碰撞/阻力）：
    // 回滚到权威 x=0.15，重放 seq2/seq3 → x=0.25, y=0.1
    TestState corrected = buffer.reconcile({0.15f, 0.0f}, 1, 10, simulate);
    check(approx(corrected.x, 0.25f) && approx(corrected.y, 0.1f),
          "回滚后重放未确认输入");
    check(buffer.pendingCount() == 2 && buffer.acknowledgedSequence() == 1,
          "确认后 pending 裁剪");

    // 全部确认：直接采用权威状态
    corrected = buffer.reconcile({0.2f, 0.2f}, 3, 20, simulate);
    check(approx(corrected.x, 0.2f) && approx(corrected.y, 0.2f),
          "全部确认采用权威状态");
    check(buffer.empty(), "全部确认后 pending 为空");

    // ack 超过 pending：清空并采用权威
    buffer.apply(input(4, 1.0f, 0.0f), 0.1f, simulate);
    corrected = buffer.reconcile({0.3f, 0.0f}, 10, 30, simulate);
    check(approx(corrected.x, 0.3f) && buffer.empty(), "ack 超前采用权威并清空");

    // 陈旧 ack（UDP 乱序旧快照）必须忽略，不能把权威状态倒退
    {
        PredictionBuffer<TestState> stale;
        stale.reset({0.5f, 0.0f}, 5);
        stale.apply(input(6, 1.0f, 0.0f), 0.1f, simulate);
        const TestState after_stale =
            stale.reconcile({0.2f, 0.0f}, 2, 5, simulate);
        check(approx(after_stale.x, 0.6f) && stale.acknowledgedSequence() == 5 &&
                  stale.pendingCount() == 1,
              "陈旧 ack 被忽略");

        // 同 ack 但更旧 tick 的快照也不能回退
        const TestState accepted = stale.reconcile({0.5f, 0.0f}, 5, 10, simulate);
        check(approx(accepted.x, 0.6f), "同 ack 新 tick 接受");
        const TestState old_tick = stale.reconcile({0.1f, 0.0f}, 5, 8, simulate);
        check(approx(old_tick.x, 0.6f) && stale.pendingCount() == 1,
              "同 ack 旧 tick 被忽略");
    }

    // sequence 必须单调递增：重复/回退输入不重复模拟
    {
        PredictionBuffer<TestState> duplicate;
        duplicate.reset({0.0f, 0.0f}, 0);
        duplicate.apply(input(1, 1.0f, 0.0f), 0.1f, simulate);
        duplicate.apply(input(1, 1.0f, 0.0f), 0.1f, simulate);
        check(approx(duplicate.predicted().x, 0.1f) &&
                  duplicate.pendingCount() == 1,
              "重复 sequence 被忽略");
    }

    // pending 上限：满时拒绝新输入，由调用方背压
    {
        PredictionBuffer<TestState> capped(2);
        capped.reset({0.0f, 0.0f}, 0);
        capped.apply(input(1, 1.0f, 0.0f), 0.1f, simulate);
        capped.apply(input(2, 1.0f, 0.0f), 0.1f, simulate);
        capped.apply(input(3, 1.0f, 0.0f), 0.1f, simulate);
        check(capped.pendingCount() == 2 && capped.full() &&
                  approx(capped.predicted().x, 0.2f),
              "pending 满时拒绝新输入");
    }

    // reset 清空并设置权威
    buffer.apply(input(11, 1.0f, 0.0f), 0.1f, simulate);
    buffer.reset({5.0f, 6.0f}, 11);
    check(approx(buffer.predicted().x, 5.0f) && buffer.empty(), "reset 权威状态");

    if (g_failures == 0) {
        std::printf("[OK] 客户端预测/回滚重放\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] %d 项\n", g_failures);
    return 1;
}
