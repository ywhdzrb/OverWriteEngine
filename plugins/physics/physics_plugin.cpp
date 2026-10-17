// 物理模拟插件：驱动场景中带 RigidBody 组件的实体。
// 组件：physics_plugin::RigidBody（见 physics_body.hpp）。
// 行为：重力积分 → 位置积分 → 地面平面约束与反弹。
// 注意：这是最小实现（单轴重力 + 平地），生产级物理（碰撞形状、约束、休眠）
//       待接入 Jolt Physics 时替换本模块内部实现，组件接口保持。

#include "physics_body.hpp"

#include <ow/log.hpp>
#include <ow/plugin/plugin.hpp>
#include <ow/scene/scene.hpp>

namespace {

constexpr float GRAVITY = 9.81f;        // m/s²
constexpr float REST_THRESHOLD = 0.5f;  // 反弹速度低于此值即静置

struct PhysicsModule final : ow::plugin::Module {
    void onStart(const ow::plugin::Context& context) override {
        (void)context;
        OW_LOG_INFO("[physics] 物理模拟启动（重力 {:.2f} m/s²）", GRAVITY);
    }

    void onUpdate(const ow::plugin::Context& context, float delta_seconds) override {
        if (context.scene == nullptr) {
            return;
        }
        context.scene->forEachEntity(
            [&](ow::life::Handle<ow::scene::Entity>, ow::scene::Entity& entity) {
                auto* body = entity.get<physics_plugin::RigidBody>();
                if (body == nullptr) {
                    return;
                }
                auto& transform = entity.transform();

                if (body->gravity_) {
                    body->velocity_.y -= GRAVITY * delta_seconds;
                }
                transform.position_ += body->velocity_ * delta_seconds;

                // 地面平面（y=0）：质心最低不低于 ground_height_
                if (transform.position_.y < body->ground_height_) {
                    transform.position_.y = body->ground_height_;
                    if (body->velocity_.y < 0.0f) {
                        body->velocity_.y = -body->velocity_.y * body->restitution_;
                        if (body->velocity_.y < REST_THRESHOLD) {
                            body->velocity_.y = 0.0f;  // 静置
                        }
                    }
                }
            });
    }

    void onStop(const ow::plugin::Context& context) override {
        (void)context;
        OW_LOG_INFO("[physics] 物理模拟关闭");
    }
};

} // namespace

OW_PLUGIN(physics, PhysicsModule);
OW_REGISTER_COMPONENT(physics_body, physics_plugin::RigidBody);
