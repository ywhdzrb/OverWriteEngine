// 服务器延迟补偿测试：快照历史上限/去重、精确与插值采样、越界夹取、
// RTT 回溯换算与上限、以及“当前位置打不中、回溯后命中”的端到端场景。
// 纯 CPU，不创建窗口/网络。

#include <ow/net/lag_compensation.hpp>

#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>

#include <glm/gtc/quaternion.hpp>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

bool near(float value, float expected, float tolerance = 1e-4f) {
    return std::abs(value - expected) <= tolerance;
}

ow::net::EntityState makeEntity(std::uint32_t id, const glm::vec3& position,
                                const glm::quat& rotation = glm::quat{1.0f, 0.0f, 0.0f, 0.0f}) {
    ow::net::EntityState entity;
    entity.id_ = id;
    entity.position_ = position;
    entity.rotation_ = rotation;
    return entity;
}

ow::net::WorldSnapshot makeSnapshot(std::uint32_t tick, std::uint32_t ack,
                                    std::vector<ow::net::EntityState> entities) {
    ow::net::WorldSnapshot snapshot;
    snapshot.tick_ = tick;
    snapshot.acknowledged_input_ = ack;
    snapshot.entities_ = std::move(entities);
    return snapshot;
}

const ow::net::EntityState* find(const ow::net::WorldSnapshot& snapshot, std::uint32_t id) {
    for (const ow::net::EntityState& entity : snapshot.entities_) {
        if (entity.id_ == id) {
            return &entity;
        }
    }
    return nullptr;
}

std::uint32_t entityCount(const ow::net::WorldSnapshot& snapshot) {
    return static_cast<std::uint32_t>(snapshot.entities_.size());
}

} // namespace

int main() {
    using namespace ow::net;

    // 1. 空历史与基本记录/重复拒绝
    {
        LagCompensation lag;
        check(lag.size() == 0 && lag.oldestTick() == 0 && lag.newestTick() == 0,
              "空历史");
        check(!lag.sample(1).has_value(), "空历史采样返回 nullopt");
        check(lag.record(makeSnapshot(100, 10, {makeEntity(1, {0.0f, 0.0f, 0.0f})})),
              "记录首个快照");
        check(!lag.record(makeSnapshot(100, 10, {makeEntity(1, {1.0f, 0.0f, 0.0f})})),
              "重复 tick 拒绝");
        check(!lag.record(makeSnapshot(99, 10, {})), "倒退 tick 拒绝");
        check(lag.size() == 1 && lag.oldestTick() == 100 && lag.newestTick() == 100,
              "拒绝后历史不变");
    }

    // 2. 精确采样、插值、越界夹取、实体并集
    {
        const glm::quat turn_90 =
            glm::angleAxis(glm::radians(90.0f), glm::vec3{0.0f, 1.0f, 0.0f});
        LagCompensation lag({.capacity_ = 8, .max_rewind_ticks_ = 60});
        check(lag.record(makeSnapshot(100, 10, {makeEntity(1, {0.0f, 0.0f, 0.0f})})),
              "记录 tick 100");
        check(lag.record(makeSnapshot(110, 20,
                                      {makeEntity(1, {10.0f, 0.0f, 0.0f}, turn_90),
                                       makeEntity(2, {20.0f, 0.0f, 0.0f})})),
              "记录 tick 110");
        // 120 只保留实体 1 与新增实体 3，用于验证相邻快照实体并集
        check(lag.record(makeSnapshot(120, 30,
                                      {makeEntity(1, {20.0f, 0.0f, 0.0f}),
                                       makeEntity(3, {30.0f, 0.0f, 0.0f})})),
              "记录 tick 120");

        const auto exact = lag.sample(100);
        check(exact.has_value() && near(exact->entities_[0].position_.x, 0.0f),
              "精确 tick 采样");

        const auto middle = lag.sample(105);
        check(middle.has_value() && middle->tick_ == 105, "插值结果 tick");
        const EntityState* entity = find(*middle, 1);
        check(entity != nullptr && near(entity->position_.x, 5.0f), "位置线性插值");
        check(entity != nullptr &&
                  near(glm::angle(glm::normalize(entity->rotation_)), glm::radians(45.0f),
                       0.01f),
              "旋转 slerp");
        check(middle->acknowledged_input_ == 20, "ack 取上界快照");

        const auto before = lag.sample(50);
        check(before.has_value() && near(find(*before, 1)->position_.x, 0.0f),
              "早于历史夹到最早");
        const auto after = lag.sample(999);
        check(after.has_value() && near(find(*after, 1)->position_.x, 20.0f),
              "晚于历史夹到最新");

        // 110→120：实体 2 只在 110 存在，实体 3 只在 120 存在；并集保留两者
        const auto union_sample = lag.sample(115);
        check(union_sample.has_value() && entityCount(*union_sample) == 3,
              "实体并集");
        check(find(*union_sample, 2) != nullptr &&
                  near(find(*union_sample, 2)->position_.x, 20.0f),
              "仅下界存在的实体保留");
        check(find(*union_sample, 3) != nullptr &&
                  near(find(*union_sample, 3)->position_.x, 30.0f),
              "仅上界存在的实体取上界值");
    }

    // 3. 容量裁剪
    {
        LagCompensation lag({.capacity_ = 3, .max_rewind_ticks_ = 60});
        for (std::uint32_t tick = 1; tick <= 5; ++tick) {
            check(lag.record(makeSnapshot(tick, tick,
                                          {makeEntity(1, {static_cast<float>(tick), 0.0f,
                                                          0.0f})})),
                  "容量测试记录");
        }
        check(lag.size() == 3 && lag.oldestTick() == 3 && lag.newestTick() == 5,
              "容量裁剪保留最新");
        const auto clamped = lag.sample(0);
        check(clamped.has_value() && near(find(*clamped, 1)->position_.x, 3.0f),
              "裁剪后夹到新的最早快照");
    }

    // 4. RTT 回溯换算与上限
    {
        LagCompensation lag({.capacity_ = 128, .max_rewind_ticks_ = 60});
        // 100ms RTT、60Hz、插值 2 tick：ceil(0.05*60)+2 = 5
        check(lag.rewindTicks(0.1f, 60, 2) == 5, "RTT 回溯换算");
        check(lag.rewindTicks(0.02f, 60, 2) == 3, "短 RTT 向上取整");
        check(lag.rewindTicks(0.0f, 60, 0) == 0, "零 RTT 不回溯");
        check(lag.rewindTicks(-1.0f, 60, 2) == 2, "负 RTT 只保留插值延迟");
        check(lag.rewindTicks(1.0e9f, 60, 2) == 60, "超大 RTT 夹到上限");
        check(lag.rewindTicks(std::numeric_limits<float>::infinity(), 60, 2) == 60,
              "Inf RTT 夹到上限");
        check(lag.rewindTicks(std::numeric_limits<float>::quiet_NaN(), 60, 2) == 2,
              "NaN RTT 只保留插值延迟");
        check(lag.rewindTicks(0.1f, 0, 2) == 3, "tick_rate=0 按 1Hz 夹取");
        check(lag.rewindTick(100, 5) == 95, "回溯 tick");
        check(lag.rewindTick(100, 999) == 40, "回溯量夹到上限");
        check(lag.rewindTick(3, 60) == 0, "回溯不早于 0");
    }

    // 4b. 容量 2、tick 边界、max_rewind 0/1、巨大插值延迟
    {
        LagCompensation tiny({.capacity_ = 2, .max_rewind_ticks_ = 0});
        check(tiny.record(makeSnapshot(0, 0, {makeEntity(1, {0.0f, 0.0f, 0.0f})})),
              "tick 0 可作为起点");
        check(tiny.record(makeSnapshot(1, 1, {makeEntity(1, {1.0f, 0.0f, 0.0f})})),
              "tick 1");
        check(tiny.record(makeSnapshot(2, 2, {makeEntity(1, {2.0f, 0.0f, 0.0f})})),
              "tick 2");
        check(tiny.size() == 2 && tiny.oldestTick() == 1 && tiny.newestTick() == 2,
              "容量 2 裁剪");
        const auto clamped = tiny.sample(0);
        check(clamped.has_value() && near(find(*clamped, 1)->position_.x, 1.0f),
              "tick 0 夹到最早");
        check(tiny.rewindTicks(1.0f, 60, 2) == 0, "max_rewind=0 禁止回溯");
        check(tiny.rewindTick(100, 999) == 100, "max_rewind=0 不改 tick");
        const auto current = tiny.sampleForClient(2, 1.0f, 60, 2);
        check(current.has_value() && near(find(*current, 1)->position_.x, 2.0f),
              "max_rewind=0 采样当前 tick");
    }
    {
        LagCompensation lag({.capacity_ = 128, .max_rewind_ticks_ = 1});
        for (std::uint32_t tick = 0; tick < 10000; ++tick) {
            check(lag.record(makeSnapshot(tick, 0, {})), "长历史记录");
        }
        check(lag.size() == 128 && lag.oldestTick() == 9872 && lag.newestTick() == 9999,
              "长历史容量恒 128");
        check(lag.rewindTicks(1.0f, 60, 2) == 1, "max_rewind=1 夹取");
        check(lag.rewindTick(10, 5) == 9, "max_rewind=1 回溯");
        check(lag.rewindTicks(0.0f, 60, std::numeric_limits<std::uint32_t>::max()) == 1,
              "巨大插值延迟夹上限");
        constexpr std::uint32_t kMaxTick = std::numeric_limits<std::uint32_t>::max();
        check(lag.record(makeSnapshot(kMaxTick, 0, {})), "tick UINT32_MAX 记录");
        check(lag.newestTick() == kMaxTick && lag.sample(kMaxTick).has_value(),
              "tick UINT32_MAX 采样");
        check(!lag.record(makeSnapshot(kMaxTick, 0, {})), "tick UINT32_MAX 重复拒绝");
    }

    // 5. 端到端：当前位置打不中，按 RTT 回溯后可命中
    {
        LagCompensation lag({.capacity_ = 32, .max_rewind_ticks_ = 60});
        // 目标每 tick 移动 1m：tick 190 x=0，tick 200 x=10
        for (std::uint32_t tick = 190; tick <= 200; ++tick) {
            const float x = static_cast<float>(tick - 190U);
            check(lag.record(makeSnapshot(tick, 0, {makeEntity(7, {x, 0.0f, 0.0f})})),
                  "端到端历史记录");
        }
        constexpr float kAimX = 5.0f;
        constexpr float kRadius = 0.6f;

        const auto current = lag.sample(200);
        const EntityState* now = current.has_value() ? find(*current, 7) : nullptr;
        const bool current_hit =
            now != nullptr && std::abs(now->position_.x - kAimX) <= kRadius;
        check(now != nullptr && !current_hit, "当前位置不在瞄准点");

        const auto rewound = lag.sampleForClient(200, 0.1f, 60, 2);
        const EntityState* past = rewound.has_value() ? find(*rewound, 7) : nullptr;
        const bool rewound_hit =
            past != nullptr && std::abs(past->position_.x - kAimX) <= kRadius;
        check(rewound.has_value() && rewound->tick_ == 195 && past != nullptr &&
                  near(past->position_.x, 5.0f) && rewound_hit,
              "按 RTT 回溯后命中");

        // 清理后重新记录
        lag.clear();
        check(lag.size() == 0 && !lag.sample(0).has_value(), "clear 清空历史");
    }

    if (g_failures == 0) {
        std::printf("[OK] 延迟补偿：历史/插值/夹取/回溯命中\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项失败\n", g_failures);
    return 1;
}
