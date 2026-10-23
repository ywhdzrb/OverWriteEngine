// 物理插件自检（Jolt）：自由落体、落地静止、无刚体实体不受影响。
// 运行方式：ctest --test-dir build --output-on-failure

#include "physics_body.hpp"
#include "physics_query.hpp"

#include <ow/plugin/plugin.hpp>
#include <ow/physics/world.hpp>
#include <ow/scene/scene.hpp>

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
    ow::scene::Scene scene;

    // 1. 自由落体：从 10m 落下（1 秒内不会触地）
    const auto falling = scene.createEntity();
    auto* falling_entity = scene.getEntity(falling);
    falling_entity->transform().position_ = {0.0f, 10.0f, 0.0f};
    (void)falling_entity->add<physics_plugin::RigidBody>();

    // 2. 落地后静止（从 5m 落下）
    const auto bouncing = scene.createEntity();
    auto* bouncing_entity = scene.getEntity(bouncing);
    bouncing_entity->transform().position_ = {5.0f, 5.0f, 0.0f};
    auto& bouncing_body = bouncing_entity->add<physics_plugin::RigidBody>();
    bouncing_body.restitution_ = 0.3f;

    // 3. 无刚体实体：位置不应变化
    const auto static_handle = scene.createEntity();
    auto* static_entity = scene.getEntity(static_handle);
    static_entity->transform().position_ = {0.0f, 3.0f, 5.0f};

    // 4. 碰撞查询靶体：无重力悬空（远离落体）
    const auto blocker = scene.createEntity();
    auto* blocker_entity = scene.getEntity(blocker);
    blocker_entity->transform().position_ = {0.0f, 3.0f, 8.0f};
    auto& blocker_body = blocker_entity->add<physics_plugin::RigidBody>();
    blocker_body.gravity_ = false;

    ow::physics::World physics_world;
    ow::plugin::Context context{};
    context.scene = &scene;
    context.physics = &physics_world;
    ow::plugin::PluginHost plugins(context);
    plugins.start();

    // 自由落体 1 秒：位移约 0.5·g·t² ≈ 4.9m
    for (int i = 0; i < 60; ++i) {
        plugins.update(STEP);
    }
    const float falling_y = falling_entity->transform().position_.y;
    check(falling_y < 6.5f, "自由落体位置下降");
    check(falling_y > 4.0f, "自由落体下落距离符合重力");

    // 碰撞查询：球体与刚体重叠/不重叠
    check(physics_plugin::overlapSphere({0.0f, 3.0f, 8.0f}, 0.3f), "盒内球体检测为重叠");
    check(!physics_plugin::overlapSphere({0.0f, 3.0f, 20.0f}, 0.3f), "远处球体不重叠");

    // 继续 5 秒：落地并静止（盒半高 0.5）
    for (int i = 0; i < 300; ++i) {
        plugins.update(STEP);
    }
    const float rest_y = bouncing_entity->transform().position_.y;
    check(rest_y >= 0.49f, "落体不穿透地面");
    check(rest_y <= 0.52f, "落体最终停在地面高度");
    check(static_entity->transform().position_.y == 3.0f, "无刚体实体不受物理影响");

    plugins.stop();

    if (g_failures == 0) {
        std::fprintf(stderr, "[OK] 物理插件自检全部通过（Jolt）\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项检查失败\n", g_failures);
    return 1;
}
