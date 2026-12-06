// CPU 粒子测试：发射率、寿命回收、重力积分、上限与随机种子确定性。
// 纯 CPU，不创建窗口。

#include <ow/gfx/particles.hpp>

#include <cmath>
#include <cstdio>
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

ow::gfx::ParticleEmitter stillEmitter() {
    ow::gfx::ParticleEmitter emitter;
    emitter.emission_rate_ = 100.0f;
    emitter.lifetime_ = 10.0f;
    emitter.speed_min_ = 0.0f;
    emitter.speed_max_ = 0.0f;
    emitter.cone_degrees_ = 0.0f;
    emitter.gravity_ = glm::vec3(0.0f);
    emitter.size_start_ = 0.2f;
    emitter.size_end_ = 0.1f;
    return emitter;
}

} // namespace

int main() {
    using ow::gfx::ParticleEmitter;
    using ow::gfx::ParticleSystem;

    // 发射率：100/s × 0.1s = 10 个
    {
        ParticleSystem system;
        ParticleEmitter emitter = stillEmitter();
        system.update(0.1f, emitter);
        check(system.particles().size() == 10, "发射率按 rate*dt 生成粒子");
        check(system.emittedCount() == 10, "发射计数");
    }

    // dt 钳制：5s 的卡顿按 0.1s 推进
    {
        ParticleSystem system;
        ParticleEmitter emitter = stillEmitter();
        emitter.emission_rate_ = 1000.0f;
        system.update(5.0f, emitter);
        check(system.particles().size() == 100, "dt 钳制到 0.1s");
    }

    // max_particles=0 不发射
    {
        ParticleSystem system;
        ParticleEmitter emitter = stillEmitter();
        emitter.max_particles_ = 0;
        system.update(0.1f, emitter);
        check(system.particles().empty(), "max_particles=0 不发射");
    }

    // 重力：第二轮 update 后速度与位置按重力积分
    {
        ParticleSystem system;
        ParticleEmitter emitter = stillEmitter();
        emitter.gravity_ = glm::vec3(0.0f, -10.0f, 0.0f);
        system.update(0.1f, emitter);
        emitter.emission_rate_ = 0.0f;
        system.update(0.1f, emitter);
        bool all_ok = true;
        for (const auto& particle : system.particles()) {
            all_ok = all_ok && approx(particle.velocity_.y, -1.0f, 0.01f);
            all_ok = all_ok && approx(particle.position_.y, -0.1f, 0.01f);
        }
        check(all_ok, "重力积分速度/位置正确");
    }

    // 寿命：age 超过 lifetime 后被回收
    {
        ParticleSystem system;
        ParticleEmitter emitter = stillEmitter();
        emitter.lifetime_ = 0.15f;
        system.update(0.1f, emitter);
        check(system.particles().size() == 10, "短寿命粒子先发射");
        emitter.emission_rate_ = 0.0f;
        system.update(0.1f, emitter);  // age=0.1 < 0.15（随机 0.85~1.15 倍）
        system.update(0.1f, emitter);  // age=0.2 > 上限
        check(system.particles().empty(), "过期粒子被回收");
    }

    // 上限：发射率再高也不超过 max_particles
    {
        ParticleSystem system;
        ParticleEmitter emitter = stillEmitter();
        emitter.emission_rate_ = 10000.0f;
        emitter.max_particles_ = 5;
        system.update(0.1f, emitter);
        check(system.particles().size() == 5, "粒子数受 max_particles 限制");
    }

    // 种子确定性：相同种子生成相同初始速度
    {
        ParticleEmitter emitter = stillEmitter();
        emitter.emission_rate_ = 10.0f;
        emitter.speed_min_ = 1.0f;
        emitter.speed_max_ = 1.0f;
        ParticleSystem a;
        ParticleSystem b;
        a.update(0.1f, emitter);
        b.update(0.1f, emitter);
        check(!a.particles().empty() && !b.particles().empty(), "种子测试产生粒子");
        if (!a.particles().empty() && !b.particles().empty()) {
            check(glm::length(a.particles().front().velocity_ -
                              b.particles().front().velocity_) < 1e-5f,
                  "相同种子结果一致");
        }
    }

    // 颜色/大小端点保留
    {
        ParticleEmitter emitter = stillEmitter();
        ParticleSystem system;
        system.update(0.1f, emitter);
        check(!system.particles().empty(), "端点测试产生粒子");
        if (!system.particles().empty()) {
            const auto& particle = system.particles().front();
            check(approx(particle.size_start_, emitter.size_start_, 1e-5f) &&
                      approx(particle.size_end_, emitter.size_end_, 1e-5f),
                  "大小端点");
            check(glm::length(particle.color_start_ - emitter.color_start_) < 1e-5f,
                  "颜色端点");
        }
    }

    if (g_failures == 0) {
        std::printf("[OK] 粒子系统：发射/重力/寿命/上限/种子/端点\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] %d 项\n", g_failures);
    return 1;
}
