// CPU 粒子系统（Niagara 简化版）：发射锥、寿命、重力、大小/颜色插值。
// 只负责模拟与状态；渲染由 Renderer::setParticles 用实例化 billboard 完成。
// 线程安全：无（由主线程每帧 update）。

#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include <glm/glm.hpp>

namespace ow::gfx {

// 发射器参数：世界空间位置/方向，锥形发射，重力与生命周期。
struct ParticleEmitter {
    glm::vec3 position_{0.0f};
    glm::vec3 direction_{0.0f, 1.0f, 0.0f};
    float emission_rate_ = 120.0f;  // 每秒发射数
    float lifetime_ = 1.5f;
    float speed_min_ = 0.8f;
    float speed_max_ = 1.6f;
    float cone_degrees_ = 25.0f;  // 半角
    glm::vec3 gravity_{0.0f, -4.0f, 0.0f};
    float radius_ = 0.0f;  // 发射位置随机球半径
    float size_start_ = 0.12f;
    float size_end_ = 0.03f;
    glm::vec4 color_start_{1.0f, 0.8f, 0.25f, 1.0f};
    glm::vec4 color_end_{1.0f, 0.1f, 0.0f, 0.0f};
    std::uint32_t max_particles_ = 2048;
    std::uint32_t seed_ = 0x9E3779B9u;
};

// 单个粒子：渲染时按 age/lifetime 对 size/color 插值。
struct Particle {
    glm::vec3 position_{0.0f};
    glm::vec3 velocity_{0.0f};
    float age_ = 0.0f;
    float lifetime_ = 1.0f;
    float size_start_ = 0.1f;
    float size_end_ = 0.1f;
    glm::vec4 color_start_{1.0f};
    glm::vec4 color_end_{1.0f};
};

class ParticleSystem {
public:
    // 推进模拟：更新已有粒子、回收过期粒子，再按 emission_rate 发射新粒子。
    // dt 内部限制在 0.1s，避免卡顿后粒子瞬移。
    void update(float dt, const ParticleEmitter& emitter);

    void clear();

    [[nodiscard]] std::span<const Particle> particles() const noexcept {
        return particles_;
    }
    [[nodiscard]] std::uint32_t emittedCount() const noexcept {
        return emitted_count_;
    }

private:
    void emit(const ParticleEmitter& emitter);
    [[nodiscard]] std::uint32_t nextRandom() noexcept;
    [[nodiscard]] float random01() noexcept;

    std::vector<Particle> particles_;
    float emission_accumulator_ = 0.0f;
    std::uint32_t rng_state_ = 0x9E3779B9u;
    std::uint32_t emitted_count_ = 0;
    bool seeded_ = false;
};

} // namespace ow::gfx
