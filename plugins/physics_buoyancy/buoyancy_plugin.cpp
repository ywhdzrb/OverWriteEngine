// 浮力插件实现：按浸没比例排水 + 浮心力 + 阻尼。

#include "buoyancy_component.hpp"

#include <algorithm>
#include <cmath>

#include <ow/log.hpp>
#include <ow/physics/world.hpp>
#include <ow/plugin/plugin.hpp>
#include <ow/scene/serialize.hpp>

namespace {

std::uint64_t entityKey(ow::life::Handle<ow::scene::Entity> handle) noexcept {
    return (static_cast<std::uint64_t>(handle.generation) << 32U) |
           static_cast<std::uint64_t>(handle.index);
}

} // namespace

namespace physics_buoyancy {

// 物理 step 之前调用：浮力/阻尼作为下一 step 的外力。
void update(ow::physics::World& world, ow::scene::Scene& scene) {
    scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity> handle,
                            ow::scene::Entity& entity) {
        const auto* component = entity.get<BuoyancyComponent>();
        if (component == nullptr) {
            return;
        }
        const ow::physics::BodyId body = world.findBody(entityKey(handle));
        if (!body.valid()) {
            return;
        }
        const float mass = world.bodyMass(body);
        if (mass <= 0.0f) {
            return;
        }
        const glm::vec3 position = world.bodyPosition(body);
        const glm::vec3 half = glm::max(glm::abs(component->half_extent_), glm::vec3(0.01f));
        const float bottom = position.y - half.y;
        const float top = position.y + half.y;
        const float submerged_height =
            std::clamp(component->water_level_ - bottom, 0.0f, top - bottom);
        if (submerged_height <= 0.0f) {
            return;
        }
        const float submerged_fraction = submerged_height / (top - bottom);
        const float volume = 8.0f * half.x * half.y * half.z * component->volume_scale_;
        const float displaced_mass = volume * submerged_fraction * component->fluid_density_;
        const float gravity = glm::length(world.gravity());
        const glm::vec3 buoyancy{0.0f, displaced_mass * gravity, 0.0f};
        // 浮心在浸没部分中心
        const glm::vec3 center_of_buoyancy{
            position.x, bottom + submerged_height * 0.5f, position.z};

        const glm::vec3 velocity = world.bodyLinearVelocity(body);
        const glm::vec3 angular = world.bodyAngularVelocity(body);
        const glm::vec3 linear_damping = -velocity * (component->linear_drag_ * mass);
        const glm::vec3 angular_damping = -angular * (component->angular_drag_ * mass * 0.1f);
        world.addForceAtPosition(body, buoyancy + linear_damping, center_of_buoyancy);
        world.addForce(body, angular_damping);
    });
}

} // namespace physics_buoyancy

namespace {

struct BuoyancyModule final : ow::plugin::Module {
    void onUpdate(const ow::plugin::Context& context, float /*delta_seconds*/) override {
        if (context.scene == nullptr || context.physics == nullptr) {
            return;
        }
        physics_buoyancy::update(*context.physics, *context.scene);
    }
};

} // namespace

namespace physics_buoyancy {

void toJson(const BuoyancyComponent& component, ow::scene::Json& json) {
    json["water_level"] = component.water_level_;
    json["fluid_density"] = component.fluid_density_;
    json["half_extent"] = {component.half_extent_.x, component.half_extent_.y,
                           component.half_extent_.z};
    json["linear_drag"] = component.linear_drag_;
    json["angular_drag"] = component.angular_drag_;
    json["volume_scale"] = component.volume_scale_;
}

void fromJson(BuoyancyComponent& component, const ow::scene::Json& json) {
    const auto read_float = [&json](const char* name, float& value) {
        const auto found = json.find(name);
        if (found != json.end() && found->is_number()) {
            value = found->get<float>();
        }
    };
    read_float("water_level", component.water_level_);
    read_float("fluid_density", component.fluid_density_);
    read_float("linear_drag", component.linear_drag_);
    read_float("angular_drag", component.angular_drag_);
    read_float("volume_scale", component.volume_scale_);
    const auto half_extent = json.find("half_extent");
    if (half_extent != json.end() && half_extent->is_array() && half_extent->size() == 3) {
        component.half_extent_ = {(*half_extent)[0].get<float>(),
                                  (*half_extent)[1].get<float>(),
                                  (*half_extent)[2].get<float>()};
    }
}

} // namespace physics_buoyancy

OW_PLUGIN(physics_buoyancy, BuoyancyModule);
OW_REGISTER_COMPONENT_SERIALIZED(physics_buoyancy, physics_buoyancy::BuoyancyComponent);
