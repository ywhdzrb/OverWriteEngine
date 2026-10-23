// 水-刚体交互自检：浮力把落水球托到水面、阻尼限制速度、入水不产生 NaN。
// 纯 CPU（Jolt + SPH），不依赖窗口/GPU。
// 运行方式：ctest --test-dir build --output-on-failure

#include "water_component.hpp"

#include <ow/physics/world.hpp>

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

constexpr float STEP = 1.0f / 60.0f;

} // namespace

int main() {
    ow::physics::World world;

    water_plugin::Water water;
    water.spawn_center_ = {0.0f, 1.2f, 0.0f};
    water.particles_per_axis_ = 10;
    water.particle_spacing_ = 0.1f;
    water.boundary_extent_ = 0.7f;
    water.kernel_radius_ = 0.22f;
    water.solver_iterations_ = 2;
    water.viscosity_ = 0.12f;
    water_plugin::resetParticles(water);

    // 先让水柱落定（无渲染网格，只跑模拟）
    for (int i = 0; i < 180; ++i) {
        water_plugin::stepWater(water, STEP);
    }

    // 球从水面上方落下（半径 0.2，默认密度）
    ow::physics::BodyDesc ball_desc{};
    ball_desc.shape_.type_ = ow::physics::ShapeType::Sphere;
    ball_desc.shape_.radius_ = 0.2f;
    ball_desc.position_ = {0.0f, 1.4f, 0.0f};
    ball_desc.restitution_ = 0.1f;
    const ow::physics::BodyId ball = world.createBody(ball_desc, 7001);

    float previous_y = ball_desc.position_.y;
    float max_speed = 0.0f;
    for (int i = 0; i < 300; ++i) {
        world.step(STEP);
        water_plugin::stepWater(water, STEP);
        water_plugin::updateBuoyancy(water, world, STEP);
        const glm::vec3 position = world.bodyPosition(ball);
        const float speed = std::abs(position.y - previous_y) / STEP;
        max_speed = std::max(max_speed, speed);
        previous_y = position.y;
    }

    const glm::vec3 final_position = world.bodyPosition(ball);
    check(water.surface_height_ > 0.1f, "水面高度估计有效");
    check(final_position.y > 0.25f, "球被浮力托起（未沉底）");
    check(final_position.y < water.surface_height_ + 0.35f, "球停在接近水面的位置");
    check(std::isfinite(final_position.y), "位置数值有限");
    check(max_speed < 20.0f, "阻尼限制了下落/震荡速度");

    // 对照：水池外的球落到地面（半径 0.2 → y≈0.2）
    ow::physics::BodyDesc dry_desc{};
    dry_desc.shape_.type_ = ow::physics::ShapeType::Sphere;
    dry_desc.shape_.radius_ = 0.2f;
    dry_desc.position_ = {6.0f, 1.4f, 0.0f};
    const ow::physics::BodyId dry = world.createBody(dry_desc, 7002);
    for (int i = 0; i < 180; ++i) {
        world.step(STEP);
    }
    check(std::abs(world.bodyPosition(dry).y - 0.2f) < 0.08f, "水池外球正常落地");

    if (g_failures == 0) {
        std::printf("[OK] 水-刚体交互全部通过（水面 %.2f，球心 %.2f）\n", water.surface_height_,
                    final_position.y);
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项失败\n", g_failures);
    return 1;
}
