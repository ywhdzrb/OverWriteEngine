// CPU 粒子模拟实现：发射锥、寿命回收、重力与大小/颜色端点。
#include "ow/gfx/particles.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace ow::gfx {
namespace {
constexpr float kPi = 3.14159265358979323846f;

glm::vec3 normalizedOr(const glm::vec3& value, const glm::vec3& fallback) noexcept {
    const float length_squared = glm::dot(value, value);
    return length_squared > 1e-10f ? value / std::sqrt(length_squared) : fallback;
}
} // namespace

std::uint32_t ParticleSystem::nextRandom() noexcept {
    // xorshift32：够快、无平台依赖；粒子不需要密码学随机
    std::uint32_t x = rng_state_;
    x ^= x << 13U;
    x ^= x >> 17U;
    x ^= x << 5U;
    rng_state_ = x;
    return x;
}

float ParticleSystem::random01() noexcept {
    return static_cast<float>(nextRandom() >> 8U) * (1.0f / 16777216.0f);
}

void ParticleSystem::clear() {
    particles_.clear();
    emission_accumulator_ = 0.0f;
    emitted_count_ = 0;
    seeded_ = false;
    rng_state_ = 0x9E3779B9u;
}

void ParticleSystem::setColliders(std::span<const ParticleCollider> colliders) {
    colliders_.assign(colliders.begin(), colliders.end());
}

void ParticleSystem::resolveCollisions(Particle& particle) const {
    if (colliders_.empty()) {
        return;
    }
    const float life = std::max(particle.lifetime_, 1e-6f);
    const float t = std::clamp(particle.age_ / life, 0.0f, 1.0f);
    float particle_radius = glm::mix(particle.size_start_, particle.size_end_, t) * 0.5f;
    if (!std::isfinite(particle_radius) || particle_radius < 0.0f) {
        particle_radius = 0.0f;
    }
    // 非有限参数按默认值/退化处理，避免 NaN/Inf 传播到粒子状态
    const auto sanitize_factor = [](float value, float fallback) {
        return std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : fallback;
    };
    for (const ParticleCollider& collider : colliders_) {
        const float restitution = sanitize_factor(collider.restitution_, 0.3f);
        const float friction = sanitize_factor(collider.friction_, 0.2f);
        if (collider.kind_ == ParticleCollider::Kind::Plane) {
            const glm::vec3 normal = normalizedOr(collider.normal_, glm::vec3(0.0f));
            const bool finite_normal = std::isfinite(normal.x) && std::isfinite(normal.y) &&
                                       std::isfinite(normal.z);
            if (!finite_normal || glm::dot(normal, normal) < 0.5f) {
                continue;  // 零/非有限法线：忽略该碰撞体
            }
            const float distance =
                glm::dot(particle.position_ - collider.position_, normal) - particle_radius;
            if (distance >= 0.0f) {
                continue;
            }
            // distance 为负：沿法线推出表面
            particle.position_ -= normal * distance;
            const float normal_speed = glm::dot(particle.velocity_, normal);
            if (normal_speed < 0.0f) {
                const glm::vec3 tangential = particle.velocity_ - normal * normal_speed;
                particle.velocity_ =
                    tangential * friction - normal * (normal_speed * restitution);
            }
        } else {
            const float sphere_radius =
                std::isfinite(collider.radius_) ? std::max(0.0f, collider.radius_) : 0.0f;
            const glm::vec3 offset = particle.position_ - collider.position_;
            const float min_distance = sphere_radius + particle_radius;
            const float distance = glm::length(offset);
            if (!std::isfinite(distance) || distance >= min_distance) {
                continue;
            }
            const glm::vec3 normal = distance > 1e-5f ? offset / distance
                                                       : glm::vec3(0.0f, 1.0f, 0.0f);
            particle.position_ = collider.position_ + normal * min_distance;
            const float normal_speed = glm::dot(particle.velocity_, normal);
            if (normal_speed < 0.0f) {
                const glm::vec3 tangential = particle.velocity_ - normal * normal_speed;
                particle.velocity_ =
                    tangential * friction - normal * (normal_speed * restitution);
            }
        }
    }
}

void ParticleSystem::update(float dt, const ParticleEmitter& emitter) {
    if (!seeded_) {
        rng_state_ = emitter.seed_ != 0U ? emitter.seed_ : 0x9E3779B9u;
        seeded_ = true;
    }
    dt = std::clamp(dt, 0.0f, 0.1f);

    // 先推进已有粒子：半隐式欧拉，寿命到期用 swap-pop 回收
    for (std::size_t i = 0; i < particles_.size();) {
        Particle& particle = particles_[i];
        particle.age_ += dt;
        if (particle.age_ >= particle.lifetime_) {
            particle = particles_.back();
            particles_.pop_back();
            continue;
        }
        particle.velocity_ += emitter.gravity_ * dt;
        particle.position_ += particle.velocity_ * dt;
        resolveCollisions(particle);
        ++i;
    }

    // 再发射：按 rate*dt 累积；达到上限时不再积压发射量
    emission_accumulator_ += std::max(emitter.emission_rate_, 0.0f) * dt;
    const std::size_t max_particles = std::max<std::size_t>(emitter.max_particles_, 0U);
    while (emission_accumulator_ >= 1.0f && particles_.size() < max_particles) {
        emit(emitter);
        emission_accumulator_ -= 1.0f;
    }
    if (particles_.size() >= max_particles) {
        // 保留一点累积余量但不到 1.0：否则关掉发射后下一帧还会漏发 1 个
        emission_accumulator_ = std::min(emission_accumulator_, 0.999f);
    }
}

void ParticleSystem::emit(const ParticleEmitter& emitter) {
    const glm::vec3 forward = normalizedOr(emitter.direction_, glm::vec3(0.0f, 1.0f, 0.0f));
    const glm::vec3 reference =
        std::abs(forward.y) < 0.99f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
    const glm::vec3 basis1 = normalizedOr(glm::cross(forward, reference), glm::vec3(1.0f, 0.0f, 0.0f));
    const glm::vec3 basis2 = glm::cross(forward, basis1);

    // 锥体内均匀立体角采样
    const float cone = std::clamp(emitter.cone_degrees_, 0.0f, 180.0f);
    const float cos_max = std::cos(cone * kPi / 180.0f);
    const float cos_theta = 1.0f - random01() * (1.0f - cos_max);
    const float sin_theta = std::sqrt(std::max(0.0f, 1.0f - cos_theta * cos_theta));
    const float phi = random01() * 2.0f * kPi;
    const glm::vec3 direction = forward * cos_theta +
                                basis1 * (sin_theta * std::cos(phi)) +
                                basis2 * (sin_theta * std::sin(phi));

    glm::vec3 position = emitter.position_;
    if (emitter.radius_ > 0.0f) {
        // 球体内部均匀采样：z 均匀、半径按立方根
        const float z = random01() * 2.0f - 1.0f;
        const float radial = std::sqrt(std::max(0.0f, 1.0f - z * z));
        const float angle = random01() * 2.0f * kPi;
        const float radius = emitter.radius_ * std::cbrt(random01());
        position += glm::vec3(radial * std::cos(angle), z, radial * std::sin(angle)) * radius;
    }

    Particle particle;
    particle.position_ = position;
    particle.velocity_ =
        direction * (emitter.speed_min_ + (emitter.speed_max_ - emitter.speed_min_) * random01());
    particle.lifetime_ = emitter.lifetime_ * (0.85f + 0.3f * random01());
    particle.size_start_ = emitter.size_start_;
    particle.size_end_ = emitter.size_end_;
    particle.color_start_ = emitter.color_start_;
    particle.color_end_ = emitter.color_end_;
    particles_.push_back(particle);
    ++emitted_count_;
}

} // namespace ow::gfx
