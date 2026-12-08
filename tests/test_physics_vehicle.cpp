// 射线悬挂车辆插件测试：底盘落地、油门前进、车轮矩阵与生命周期。

#include <cmath>
#include <cstdio>

#include <glm/glm.hpp>

#include <ow/physics/world.hpp>
#include <ow/scene/scene.hpp>

#include "vehicle_component.hpp"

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

bool finite(const glm::mat4& matrix) {
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            if (!std::isfinite(matrix[column][row])) {
                return false;
            }
        }
    }
    return true;
}

} // namespace

int main() {
    using namespace ow;

    physics::WorldDesc world_desc{};
    world_desc.create_ground_plane_ = true;
    world_desc.job_threads_ = 0;
    physics::World world(world_desc);
    scene::Scene scene;
    physics_vehicle::VehicleSystem system;

    const auto entity = scene.createEntity();
    scene::Entity* root = scene.getEntity(entity);
    root->transform().position_ = {0.0f, 1.2f, 0.0f};

    physics_vehicle::VehicleComponent vehicle;
    vehicle.half_extent_ = {1.0f, 0.35f, 0.6f};
    vehicle.engine_force_ = 24000.0f;
    vehicle.max_speed_ = 25.0f;
    for (int side = -1; side <= 1; side += 2) {
        for (int front = -1; front <= 1; front += 2) {
            physics_vehicle::WheelDesc wheel;
            wheel.offset_ = {0.8f * static_cast<float>(side), -0.37f,
                             0.55f * static_cast<float>(front)};
            wheel.radius_ = 0.3f;
            wheel.suspension_rest_ = 0.25f;
            wheel.stiffness_ = 90000.0f;
            wheel.damping_ = 6000.0f;
            wheel.steer_ = front < 0;
            wheel.drive_ = true;
            vehicle.wheels_.push_back(wheel);
        }
    }
    root->add<physics_vehicle::VehicleComponent>(std::move(vehicle));

    const std::size_t initial_bodies = world.bodyCount();
    for (int frame = 0; frame < 60; ++frame) {
        system.update(world, scene, 1.0f / 60.0f);
        world.step(1.0f / 60.0f);
    }
    auto* component = root->get<physics_vehicle::VehicleComponent>();
    check(system.vehicleCount() == 1, "车辆刚体已创建");
    check(world.bodyCount() == initial_bodies + 1, "World 刚体数量增加 1");
    check(component != nullptr && component->wheel_matrices_.size() == 4,
          "输出 4 个车轮矩阵");
    bool wheels_finite = true;
    for (const glm::mat4& wheel : component->wheel_matrices_) {
        wheels_finite = wheels_finite && finite(wheel);
    }
    check(wheels_finite, "车轮矩阵有限");
    const float rest_y = root->transform().position_.y;
    check(rest_y > 0.5f && rest_y < 1.2f, "悬挂支撑底盘（未落地穿模）");

    component->throttle_ = 1.0f;
    const glm::vec3 start = root->transform().position_;
    for (int frame = 0; frame < 120; ++frame) {
        system.update(world, scene, 1.0f / 60.0f);
        world.step(1.0f / 60.0f);
    }
    const glm::vec3 moved = root->transform().position_;
    std::printf("[INFO] 车辆位移 %.3f, %.3f, %.3f（起始 %.3f, %.3f, %.3f）\n",
                moved.x, moved.y, moved.z, start.x, start.y, start.z);
    check(glm::length(glm::vec2(moved.x - start.x, moved.z - start.z)) > 1.0f,
          "油门使车辆前进");
    check(moved.y > 0.4f && std::isfinite(moved.y), "行驶中保持在地面以上");

    component->throttle_ = 0.0f;
    component->brake_ = 1.0f;
    const glm::vec3 brake_start = root->transform().position_;
    for (int frame = 0; frame < 120; ++frame) {
        system.update(world, scene, 1.0f / 60.0f);
        world.step(1.0f / 60.0f);
    }
    const float brake_distance =
        glm::length(glm::vec2(root->transform().position_.x - brake_start.x,
                              root->transform().position_.z - brake_start.z));
    std::printf("[INFO] 刹车 2 秒位移 %.3f m\n", brake_distance);
    check(brake_distance < 4.0f, "刹车后位移收敛");

    scene.destroyEntity(entity);
    system.update(world, scene, 1.0f / 60.0f);
    check(system.vehicleCount() == 0, "实体销毁后车辆刚体回收");
    check(world.bodyCount() == initial_bodies, "World 刚体数量恢复");

    if (g_failures == 0) {
        std::printf("[OK] 射线悬挂车辆：悬挂/驱动/清理\n");
        return 0;
    }
    return 1;
}
