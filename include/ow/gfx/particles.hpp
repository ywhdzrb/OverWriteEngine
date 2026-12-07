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

// 粒子碰撞体：世界空间无限平面或球体。粒子半径取当前尺寸的一半。
// 碰撞在 update() 的积分后执行：推出表面 + 法向反弹 + 切向摩擦。
struct ParticleCollider {
    enum class Kind : std::uint8_t { Plane, Sphere };
    Kind kind_ = Kind::Plane;
    glm::vec3 position_{0.0f};              // 平面：面上一点；球体：球心
    glm::vec3 normal_{0.0f, 1.0f, 0.0f};    // 仅平面；零向量时忽略该碰撞体
    float radius_ = 1.0f;                   // 仅球体（负数按 0）
    float restitution_ = 0.3f;              // 法向反弹系数，夹到 0..1
    float friction_ = 0.2f;                 // 切向速度保留比例，夹到 0..1（1 = 无摩擦）
};

class ParticleSystem {
public:
    // 推进模拟：更新已有粒子、回收过期粒子，再按 emission_rate 发射新粒子。
    // dt 内部限制在 0.1s，避免卡顿后粒子瞬移。
    void update(float dt, const ParticleEmitter& emitter);

    // 覆盖碰撞体集合（拷贝保存）；传空 span 关闭碰撞。
    void setColliders(std::span<const ParticleCollider> colliders);
    [[nodiscard]] std::span<const ParticleCollider> colliders() const noexcept {
        return colliders_;
    }

    void clear();

    [[nodiscard]] std::span<const Particle> particles() const noexcept {
        return particles_;
    }
    [[nodiscard]] std::uint32_t emittedCount() const noexcept {
        return emitted_count_;
    }

private:
    void emit(const ParticleEmitter& emitter);
    // 对单个粒子执行碰撞响应（推出表面、速度反弹/摩擦）
    void resolveCollisions(Particle& particle) const;
    [[nodiscard]] std::uint32_t nextRandom() noexcept;
    [[nodiscard]] float random01() noexcept;

    std::vector<Particle> particles_;
    std::vector<ParticleCollider> colliders_;
    float emission_accumulator_ = 0.0f;
    std::uint32_t rng_state_ = 0x9E3779B9u;
    std::uint32_t emitted_count_ = 0;
    bool seeded_ = false;
};

} // namespace ow::gfx
