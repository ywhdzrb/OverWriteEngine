// 物理扩展插件自检：距离约束 / 触发区域 / 角色控制器（同一物理世界协作）。
// 运行方式：ctest --test-dir build --output-on-failure

#include "character_body.hpp"
#include "joint_components.hpp"
#include "physics_body.hpp"
#include "trigger_box.hpp"

#include <ow/physics/world.hpp>
#include <ow/plugin/plugin.hpp>
#include <ow/scene/scene.hpp>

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

void runFrames(ow::plugin::PluginHost& plugins, int frames) {
    for (int i = 0; i < frames; ++i) {
        plugins.update(STEP);
    }
}

} // namespace

int main() {
    ow::scene::Scene scene;
    ow::physics::World world;

    // 1. 距离约束：静态锚点 + 球
    const auto anchor = scene.createEntity();
    {
        auto* entity = scene.getEntity(anchor);
        entity->transform().position_ = {4.0f, 4.0f, 0.0f};
        auto& body = entity->add<physics_plugin::RigidBody>();
        body.shape_ = physics_plugin::RigidBody::Shape::Box;
        body.half_extent_ = glm::vec3(0.1f);
        body.dynamic_ = false;
    }
    const auto pendulum = scene.createEntity();
    {
        auto* entity = scene.getEntity(pendulum);
        entity->transform().position_ = {5.0f, 4.0f, 0.0f};
        auto& body = entity->add<physics_plugin::RigidBody>();
        body.shape_ = physics_plugin::RigidBody::Shape::Sphere;
        body.radius_ = 0.3f;
        auto& joint = entity->add<physics_plugin::DistanceJoint>();
        joint.other_ = anchor;
        joint.max_distance_ = 1.0f;
    }

    // 2. 触发区：盒子覆盖住一个落地球
    const auto trigger = scene.createEntity();
    {
        auto* entity = scene.getEntity(trigger);
        entity->transform().position_ = {0.0f, 1.0f, 0.0f};
        auto& box = entity->add<physics_plugin::TriggerBox>();
        box.half_extent_ = {2.0f, 1.0f, 2.0f};
    }
    const auto sensor_ball = scene.createEntity();
    {
        auto* entity = scene.getEntity(sensor_ball);
        entity->transform().position_ = {0.0f, 0.5f, 0.0f};
        auto& body = entity->add<physics_plugin::RigidBody>();
        body.shape_ = physics_plugin::RigidBody::Shape::Sphere;
        body.radius_ = 0.4f;
    }

    // 3. 角色：从 1m 高落地后向右移动
    const auto player = scene.createEntity();
    {
        auto* entity = scene.getEntity(player);
        entity->transform().position_ = {10.0f, 1.0f, 0.0f};
        auto& character = entity->add<physics_plugin::CharacterBody>();
        character.radius_ = 0.3f;
        character.height_ = 1.6f;
        character.velocity_ = {2.0f, 0.0f, 0.0f};
    }

    ow::plugin::Context context{};
    context.scene = &scene;
    context.physics = &world;
    ow::plugin::PluginHost plugins(context);
    plugins.start();

    runFrames(plugins, 180);

    // 约束生效：球被拉住，没有掉到地面
    {
        const auto* entity = scene.getEntity(pendulum);
        const glm::vec3 position = entity->transform().position_;
        const float distance = glm::length(position - glm::vec3{4.0f, 4.0f, 0.0f});
        check(distance <= 1.2f, "距离约束拉住球");
        check(position.y > 2.0f, "球未被重力拉到地面");
    }

    // 触发区被球占据
    {
        const auto* entity = scene.getEntity(trigger);
        const auto* box = entity->get<physics_plugin::TriggerBox>();
        check(box != nullptr && box->occupied_, "触发区检测到球");
        check(box != nullptr && box->overlap_count_ >= 1, "触发区统计重叠数量");
    }

    // 角色：落地 + 移动
    {
        const auto* entity = scene.getEntity(player);
        const auto* character = entity->get<physics_plugin::CharacterBody>();
        check(character != nullptr && character->on_ground_, "角色落地");
        check(character != nullptr && entity->transform().position_.x > 11.0f,
              "角色水平移动");
        check(character != nullptr && std::abs(character->velocity_y_) < 0.5f,
              "角色垂直速度归零");
    }

    // 销毁球：触发区应恢复为空，约束不应导致崩溃
    scene.destroyEntity(sensor_ball);
    scene.destroyEntity(pendulum);
    runFrames(plugins, 10);
    {
        const auto* entity = scene.getEntity(trigger);
        const auto* box = entity->get<physics_plugin::TriggerBox>();
        check(box != nullptr && !box->occupied_, "移除球后触发区清空");
    }

    // 角色实体销毁后插件回收角色
    scene.destroyEntity(player);
    runFrames(plugins, 5);
    check(scene.getEntity(player) == nullptr, "角色实体已销毁");

    plugins.stop();
    if (g_failures == 0) {
        std::printf("[OK] 物理扩展插件全部通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项失败\n", g_failures);
    return 1;
}
