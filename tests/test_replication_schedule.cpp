// 复制发送调度测试：令牌桶预算、最小间隔、多 peer 隔离与配置校验。

#include <ow/net/schedule.hpp>

#include <cmath>
#include <cstdio>
#include <stdexcept>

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

bool close(double left, double right) {
    return std::abs(left - right) < 1e-6;
}

} // namespace

int main() {
    using namespace ow::net;

    // 令牌桶：容量 100（1000 B/s * 0.1s），初始满
    {
        ReplicationScheduler scheduler(
            {.bytes_per_second_ = 1000.0, .burst_seconds_ = 0.1});
        check(close(scheduler.availableBytes(1, 0.0), 100.0), "初始满令牌");
        check(scheduler.trySend(1, 60, 0.0), "发送 60 字节消耗令牌");
        check(!scheduler.canSend(1, 60, 0.0), "令牌不足拒绝发送");
        check(scheduler.trySend(1, 30, 0.0), "剩余 40 再发 30");
        check(!scheduler.trySend(1, 20, 0.0), "剩余 10 发 20 失败");
        check(scheduler.trySend(1, 20, 0.1), "1 秒后补充令牌再发送");
        check(close(scheduler.availableBytes(1, 0.1), 80.0), "补充后余额");
    }

    // 多 peer 独立
    {
        ReplicationScheduler scheduler(
            {.bytes_per_second_ = 1000.0, .burst_seconds_ = 0.1});
        check(scheduler.trySend(1, 100, 0.0), "peer 1 用尽令牌");
        check(close(scheduler.availableBytes(1, 0.0), 0.0), "peer 1 无令牌");
        check(scheduler.trySend(2, 100, 0.0), "peer 2 不受 peer 1 影响");
        check(scheduler.peerCount() == 2, "记录两个 peer");
    }

    // canSend 只检查不扣减
    {
        ReplicationScheduler scheduler(
            {.bytes_per_second_ = 1000.0, .burst_seconds_ = 0.1});
        check(scheduler.canSend(3, 100, 0.0), "canSend 首次允许");
        check(scheduler.canSend(3, 100, 0.0), "canSend 不扣减令牌");
        check(scheduler.trySend(3, 100, 0.0), "随后真正发送成功");
        check(!scheduler.canSend(3, 100, 0.0), "发送后 canSend 拒绝");
    }

    // 超过桶容量直接拒绝；零字节拒绝
    {
        ReplicationScheduler scheduler(
            {.bytes_per_second_ = 1000.0, .burst_seconds_ = 0.1});
        check(!scheduler.trySend(1, 101, 10.0), "超过桶容量拒绝");
        check(!scheduler.trySend(1, 0, 0.0), "零字节拒绝");
    }

    // 最小发送间隔
    {
        ReplicationScheduler scheduler({.bytes_per_second_ = 1000.0,
                                        .burst_seconds_ = 0.1,
                                        .min_interval_seconds_ = 0.2});
        check(scheduler.trySend(5, 10, 0.0), "间隔限制下首次发送");
        check(!scheduler.canSend(5, 10, 0.1), "间隔内拒绝发送");
        check(scheduler.canSend(5, 10, 0.2), "间隔后允许发送");
        check(scheduler.trySend(5, 10, 0.2), "间隔后发送成功");
    }

    // 预算为 0：容量为 0，全部拒绝
    {
        ReplicationScheduler scheduler(
            {.bytes_per_second_ = 0.0, .burst_seconds_ = 0.1});
        check(!scheduler.canSend(1, 1, 0.0), "零预算拒绝发送");
    }

    // 配置修改保留令牌；resetPeer 恢复满令牌
    {
        ReplicationScheduler scheduler(
            {.bytes_per_second_ = 1000.0, .burst_seconds_ = 0.1});
        scheduler.trySend(1, 50, 0.0);
        check(close(scheduler.availableBytes(1, 0.0), 50.0), "发送后余额 50");
        scheduler.setConfig({.bytes_per_second_ = 2000.0, .burst_seconds_ = 0.1});
        check(close(scheduler.availableBytes(1, 0.0), 50.0), "改配置保留令牌");
        scheduler.resetPeer(1);
        check(close(scheduler.availableBytes(1, 0.0), 200.0), "reset 恢复新容量满令牌");
        scheduler.clear();
        check(scheduler.peerCount() == 0, "clear 清空 peer");
    }

    // 非法配置
    {
        bool threw = false;
        try {
            ReplicationScheduler invalid({.bytes_per_second_ = -1.0});
            (void)invalid;
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "负预算抛异常");
        threw = false;
        try {
            ReplicationScheduler invalid({.burst_seconds_ = 0.0});
            (void)invalid;
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "零 burst 抛异常");
    }

    if (g_failures == 0) {
        std::printf("[OK] 复制发送调度全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
