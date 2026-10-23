// 自动旋转插件：驱动场景中带 SpinComponent 的实体。
// 组件：spin_plugin::SpinComponent（见 spin_component.hpp）。

#include "spin_component.hpp"

#include <glm/gtc/quaternion.hpp>

#include <ow/plugin/plugin.hpp>
#include <ow/scene/scene.hpp>
#include <ow/scene/serialize.hpp>

namespace {

struct SpinModule final : ow::plugin::Module {
    void onUpdate(const ow::plugin::Context& context, float delta_seconds) override {
        if (context.scene == nullptr) {
            return;
        }
        context.scene->forEachEntity(
            [&](ow::life::Handle<ow::scene::Entity>, ow::scene::Entity& entity) {
                auto* spin = entity.get<spin_plugin::SpinComponent>();
                if (spin == nullptr) {
                    return;
                }
                const float speed = glm::length(spin->angular_velocity_);
                if (speed <= 0.0f) {
                    return;
                }
                const glm::vec3 axis = spin->angular_velocity_ / speed;
                entity.transform().rotation_ =
                    glm::angleAxis(speed * delta_seconds, axis) * entity.transform().rotation_;
            });
    }
};

} // namespace

namespace spin_plugin {

void toJson(const SpinComponent& component, ow::scene::Json& json) {
    json["angular_velocity"] = {component.angular_velocity_.x, component.angular_velocity_.y,
                                component.angular_velocity_.z};
}

void fromJson(SpinComponent& component, const ow::scene::Json& json) {
    const auto value = json.find("angular_velocity");
    if (value == json.end() || !value->is_array() || value->size() != 3) {
        return;
    }
    component.angular_velocity_ = {(*value)[0].get<float>(), (*value)[1].get<float>(),
                                   (*value)[2].get<float>()};
}

} // namespace spin_plugin

OW_PLUGIN(spin, SpinModule);
OW_REGISTER_COMPONENT_SERIALIZED(spin_component, spin_plugin::SpinComponent);
