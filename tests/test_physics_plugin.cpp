// 物理插件自检：自由落体、地面碰撞与反弹、无刚体实体不受影响。
// 运行方式：ctest --test-dir build --output-on-failure

#include "physics_body.hpp"

#include <ow/plugin/plugin.hpp>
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

    // 1. 自由落体：速度按重力累积、位置下降
    const auto falling = scene.createEntity();
    auto* falling_entity = scene.getEntity(falling);
    falling_entity->transform().position_ = {0.0f, 10.0f, 0.0f};
    auto& falling_body = falling_entity->add<physics_plugin::RigidBody>();
    falling_body.ground_height_ = -1000.0f;  // 不触地

    // 2. 落地反弹后静止
    const auto bouncing = scene.createEntity();
    auto* bouncing_entity = scene.getEntity(bouncing);
    bouncing_entity->transform().position_ = {5.0f, 5.0f, 0.0f};
    auto& bouncing_body = bouncing_entity->add<physics_plugin::RigidBody>();
    bouncing_body.ground_height_ = 0.5f;

    // 3. 无刚体实体：位置不应变化
    const auto static_entity_handle = scene.createEntity();
    auto* static_entity = scene.getEntity(static_entity_handle);
    static_entity->transform().position_ = {0.0f, 3.0f, 0.0f};

    ow::plugin::Context context{};
    context.scene = &scene;
    ow::plugin::PluginHost plugins(context);
    plugins.start();

    // 自由落体 1 秒（60 帧）
    for (int i = 0; i < 60; ++i) {
        plugins.update(STEP);
    }
    check(falling_entity->transform().position_.y < 6.0f, "自由落体位置下降");
    check(falling_body.velocity_.y < -8.0f && falling_body.velocity_.y > -11.0f,
          "自由落体速度接近 g×t");

    // 继续模拟至落地静止（共 6 秒）
    for (int i = 0; i < 300; ++i) {
        plugins.update(STEP);
    }
    check(bouncing_entity->transform().position_.y >= 0.5f - 0.001f, "落体不穿透地面");
    check(bouncing_entity->transform().position_.y <= 0.6f, "落体最终停在地面附近");
    check(bouncing_body.velocity_.y == 0.0f, "落体最终静止");
    check(static_entity->transform().position_.y == 3.0f, "无刚体实体不受物理影响");

    plugins.stop();

    if (g_failures == 0) {
        std::fprintf(stderr, "[OK] 物理插件自检全部通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项检查失败\n", g_failures);
    return 1;
}
