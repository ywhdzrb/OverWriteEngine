// 浮力插件测试：沉入水中的木箱上浮、稳定在水面附近，质量/速度 API 正常。

#include <cmath>
#include <cstdio>

#include <glm/glm.hpp>

#include <ow/physics/world.hpp>
#include <ow/scene/scene.hpp>

#include "buoyancy_component.hpp"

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

} // namespace

int main() {
    using namespace ow;

    physics::WorldDesc world_desc{};
    world_desc.create_ground_plane_ = false;
    world_desc.job_threads_ = 0;
    physics::World world(world_desc);
    scene::Scene scene;

    const auto entity = scene.createEntity();
    scene::Entity* root = scene.getEntity(entity);
    root->transform().position_ = {0.0f, -1.0f, 0.0f};

    physics::BodyDesc body_desc{};
    body_desc.shape_.type_ = physics::ShapeType::Box;
    body_desc.shape_.half_extent_ = {0.5f, 0.5f, 0.5f};
    body_desc.position_ = {0.0f, -1.0f, 0.0f};
    const auto body = world.createBody(body_desc, (static_cast<std::uint64_t>(entity.generation) << 32U) | entity.index);
    check(body.valid(), "创建木箱刚体");
    check(world.bodyMass(body) > 1.0f, "bodyMass 返回动态刚体质量");
    check(glm::length(world.bodyLinearVelocity(body)) < 1e-5f, "初始线速度为零");
    check(glm::length(world.bodyAngularVelocity(body)) < 1e-5f, "初始角速度为零");

    physics_buoyancy::BuoyancyComponent buoyancy;
    buoyancy.fluid_density_ = 1500.0f;  // 木箱密度约 1000，净浮力向上
    buoyancy.linear_drag_ = 6.0f;
    buoyancy.angular_drag_ = 2.0f;
    root->add<physics_buoyancy::BuoyancyComponent>(buoyancy);

    for (int frame = 0; frame < 360; ++frame) {
        physics_buoyancy::update(world, scene);
        world.step(1.0f / 60.0f);
    }
    const glm::vec3 position = world.bodyPosition(body);
    const float velocity = std::abs(world.bodyLinearVelocity(body).y);
    std::printf("[INFO] 浮力平衡位置 y=%.3f 垂直速度=%.4f\n", position.y, velocity);
    check(position.y > -0.2f, "木箱从水下上浮");
    check(position.y < 0.6f, "木箱停在水面附近");
    check(velocity < 0.5f, "阻尼使垂向速度收敛");
    check(std::isfinite(position.y), "位置数值有限");

    if (g_failures == 0) {
        std::printf("[OK] 浮力：上浮/阻尼/水面平衡\n");
        return 0;
    }
    return 1;
}
