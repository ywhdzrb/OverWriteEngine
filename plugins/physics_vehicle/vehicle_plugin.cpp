// 射线悬挂车辆插件实现。

#include "vehicle_component.hpp"

#define GLM_ENABLE_EXPERIMENTAL
#include <algorithm>
#include <cmath>
#include <unordered_set>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/matrix_decompose.hpp>

#include <ow/plugin/plugin.hpp>
#include <ow/scene/serialize.hpp>

namespace {

std::uint64_t entityKey(ow::life::Handle<ow::scene::Entity> handle) noexcept {
    return (static_cast<std::uint64_t>(handle.generation) << 32U) |
           static_cast<std::uint64_t>(handle.index);
}

} // namespace

namespace physics_vehicle {

void VehicleSystem::update(ow::physics::World& world, ow::scene::Scene& scene,
                           float delta_seconds) {
    if (world_ != &world) {
        states_.clear();
        world_ = &world;
    }
    const float dt = std::clamp(delta_seconds, 0.0f, 0.1f);
    std::unordered_set<std::uint64_t> seen;

    scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity> handle,
                            ow::scene::Entity& entity) {
        auto* component = entity.get<VehicleComponent>();
        if (component == nullptr) {
            return;
        }
        const std::uint64_t key = entityKey(handle);
        seen.insert(key);
        State& state = states_[key];

        if (!state.body_.valid()) {
            glm::vec3 position{0.0f};
            glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
            glm::vec3 scale{1.0f};
            glm::vec3 skew{0.0f};
            glm::vec4 perspective{0.0f};
            glm::decompose(scene.worldMatrix(handle), scale, rotation, position, skew,
                           perspective);
            ow::physics::BodyDesc desc{};
            desc.shape_.type_ = ow::physics::ShapeType::Box;
            desc.shape_.half_extent_ =
                glm::max(glm::abs(component->half_extent_), glm::vec3(0.05f));
            desc.position_ = position;
            desc.rotation_ = glm::dot(rotation, rotation) > 1e-8f ? glm::normalize(rotation)
                                                            : glm::quat{1.0f, 0.0f, 0.0f, 0.0f};
            desc.friction_ = 0.6f;
            desc.restitution_ = 0.1f;
            state.body_ = world.createBody(desc, key ^ 0x56454849434C45ULL);
            if (!state.body_.valid()) {
                return;
            }
        }

        const glm::vec3 center = world.bodyPosition(state.body_);
        const glm::quat rotation = world.bodyRotation(state.body_);
        entity.transform().position_ = center;
        entity.transform().rotation_ = rotation;

        const float mass = world.bodyMass(state.body_);
        if (mass <= 0.0f) {
            return;
        }
        const glm::vec3 linear = world.bodyLinearVelocity(state.body_);
        const glm::vec3 angular = world.bodyAngularVelocity(state.body_);
        const glm::vec3 up = rotation * glm::vec3(0.0f, 1.0f, 0.0f);
        const glm::vec3 down = -up;
        const float steer_radians = glm::radians(component->steer_degrees_);

        std::size_t drive_wheels = 0;
        for (const WheelDesc& wheel : component->wheels_) {
            if (wheel.drive_) {
                ++drive_wheels;
            }
        }
        drive_wheels = std::max<std::size_t>(drive_wheels, 1U);

        state.wheels_.assign(component->wheels_.size(), glm::mat4(1.0f));
        for (std::size_t index = 0; index < component->wheels_.size(); ++index) {
            const WheelDesc& wheel = component->wheels_[index];
            const glm::vec3 mount = center + rotation * wheel.offset_;
            const glm::vec3 ray_start = mount + down * 0.02f;
            const float ray_length = wheel.suspension_rest_ + wheel.radius_;
            float distance = 0.0f;
            const bool hit = world.raycast(ray_start, ray_start + down * ray_length, distance);
            const glm::vec3 forward_base = rotation * glm::vec3(0.0f, 0.0f, -1.0f);
            const glm::vec3 steer_axis = up;
            const glm::vec3 forward =
                wheel.steer_ ? glm::normalize(glm::angleAxis(steer_radians, steer_axis) *
                                               forward_base)
                             : forward_base;
            const glm::vec3 right = glm::normalize(glm::cross(forward, up));

            if (!hit || distance > ray_length) {
                state.wheels_[index] = glm::translate(glm::mat4(1.0f),
                                                      mount + down * wheel.radius_);
                continue;
            }
            const float compression =
                std::clamp(ray_length - distance, 0.0f, wheel.suspension_rest_);
            const glm::vec3 contact = ray_start + down * distance;
            const glm::vec3 offset = contact - center;
            const glm::vec3 contact_velocity = linear + glm::cross(angular, offset);

            // 悬挂：弹簧 + 阻尼沿法线；法线在平地上取 up（射线 API 不返回法线）
            const float spring = wheel.stiffness_ * compression;
            const float damper = wheel.damping_ * glm::dot(contact_velocity, up);
            const float normal_force = std::max(0.0f, spring - damper);

            const float wheel_mass = mass / static_cast<float>(component->wheels_.size());
            const float v_forward = glm::dot(contact_velocity, forward);
            const float v_lateral = glm::dot(contact_velocity, right);

            // 驱动/刹车
            float longitudinal = 0.0f;
            if (wheel.drive_) {
                const float speed = std::abs(v_forward);
                float engine = component->throttle_ * component->engine_force_ /
                               static_cast<float>(drive_wheels);
                if (speed >= component->max_speed_ &&
                    glm::sign(component->throttle_) == glm::sign(v_forward)) {
                    engine = 0.0f;
                }
                longitudinal += engine;
            }
            if (std::abs(v_forward) > 0.1f) {
                longitudinal -= glm::sign(v_forward) * component->brake_ *
                                component->brake_force_ /
                                static_cast<float>(drive_wheels);
            }
            longitudinal -= v_forward * component->rolling_resistance_ * wheel_mass;

            // 横向抓地：把横向速度压向 0
            const float lateral = -v_lateral * wheel_mass * 14.0f;

            // 轮胎合力受法向力 × 摩擦系数限制
            const float max_force = normal_force * wheel.friction_;
            glm::vec2 tire{longitudinal, lateral};
            const float tire_length = glm::length(tire);
            if (tire_length > max_force && tire_length > 1e-6f) {
                tire *= max_force / tire_length;
            }

            const glm::vec3 force = up * normal_force + forward * tire.x + right * tire.y;
            world.addForceAtPosition(state.body_, force, contact);
            (void)dt;
            state.wheels_[index] =
                glm::translate(glm::mat4(1.0f), contact + up * wheel.radius_) *
                glm::mat4_cast(rotation * glm::angleAxis(steer_radians, glm::vec3(0.0f, 1.0f, 0.0f)));
        }

        // 空气阻力（质心）
        world.addForce(state.body_, -linear * (component->drag_ * mass));
        component->wheel_matrices_ = state.wheels_;
    });

    for (auto iterator = states_.begin(); iterator != states_.end();) {
        if (seen.contains(iterator->first)) {
            ++iterator;
            continue;
        }
        world.destroyBody(iterator->second.body_);
        iterator = states_.erase(iterator);
    }
}

void VehicleSystem::shutdown(ow::physics::World& world) {
    if (world_ != &world) {
        states_.clear();
        world_ = nullptr;
        return;
    }
    for (auto& [key, state] : states_) {
        (void)key;
        world.destroyBody(state.body_);
    }
    states_.clear();
    world_ = nullptr;
}

std::size_t VehicleSystem::vehicleCount() const noexcept {
    return states_.size();
}

} // namespace physics_vehicle

namespace {

struct VehicleModule final : ow::plugin::Module {
    physics_vehicle::VehicleSystem system_;

    void onUpdate(const ow::plugin::Context& context, float delta_seconds) override {
        if (context.scene == nullptr || context.physics == nullptr) {
            return;
        }
        system_.update(*context.physics, *context.scene, delta_seconds);
    }

    void onStop(const ow::plugin::Context& context) override {
        if (context.physics != nullptr) {
            system_.shutdown(*context.physics);
        }
    }
};

} // namespace

namespace physics_vehicle {

void toJson(const VehicleComponent& component, ow::scene::Json& json) {
    json["half_extent"] = {component.half_extent_.x, component.half_extent_.y,
                           component.half_extent_.z};
    json["engine_force"] = component.engine_force_;
    json["brake_force"] = component.brake_force_;
    json["max_speed"] = component.max_speed_;
    json["drag"] = component.drag_;
    json["rolling_resistance"] = component.rolling_resistance_;
    ow::scene::Json wheels = ow::scene::Json::array();
    for (const WheelDesc& wheel : component.wheels_) {
        ow::scene::Json item;
        item["offset"] = {wheel.offset_.x, wheel.offset_.y, wheel.offset_.z};
        item["radius"] = wheel.radius_;
        item["suspension_rest"] = wheel.suspension_rest_;
        item["stiffness"] = wheel.stiffness_;
        item["damping"] = wheel.damping_;
        item["friction"] = wheel.friction_;
        item["steer"] = wheel.steer_;
        item["drive"] = wheel.drive_;
        wheels.push_back(std::move(item));
    }
    json["wheels"] = std::move(wheels);
}

void fromJson(VehicleComponent& component, const ow::scene::Json& json) {
    const auto read_vec3 = [](const ow::scene::Json& value, const glm::vec3& fallback) {
        if (!value.is_array() || value.size() != 3) {
            return fallback;
        }
        return glm::vec3{value[0].get<float>(), value[1].get<float>(), value[2].get<float>()};
    };
    component.wheels_.clear();
    component.wheel_matrices_.clear();
    const auto half_extent = json.find("half_extent");
    if (half_extent != json.end()) {
        component.half_extent_ = read_vec3(*half_extent, component.half_extent_);
    }
    const auto read_float = [&json](const char* name, float& value) {
        const auto found = json.find(name);
        if (found != json.end() && found->is_number()) {
            value = found->get<float>();
        }
    };
    read_float("engine_force", component.engine_force_);
    read_float("brake_force", component.brake_force_);
    read_float("max_speed", component.max_speed_);
    read_float("drag", component.drag_);
    read_float("rolling_resistance", component.rolling_resistance_);
    const auto wheels = json.find("wheels");
    if (wheels == json.end() || !wheels->is_array()) {
        return;
    }
    for (const auto& item : *wheels) {
        if (!item.is_object()) {
            continue;
        }
        WheelDesc wheel;
        const auto offset = item.find("offset");
        if (offset != item.end()) {
            wheel.offset_ = read_vec3(*offset, wheel.offset_);
        }
        const auto read = [&item](const char* name, float& value) {
            const auto found = item.find(name);
            if (found != item.end() && found->is_number()) {
                value = found->get<float>();
            }
        };
        read("radius", wheel.radius_);
        read("suspension_rest", wheel.suspension_rest_);
        read("stiffness", wheel.stiffness_);
        read("damping", wheel.damping_);
        read("friction", wheel.friction_);
        const auto steer = item.find("steer");
        if (steer != item.end() && steer->is_boolean()) {
            wheel.steer_ = steer->get<bool>();
        }
        const auto drive = item.find("drive");
        if (drive != item.end() && drive->is_boolean()) {
            wheel.drive_ = drive->get<bool>();
        }
        component.wheels_.push_back(std::move(wheel));
    }
}

} // namespace physics_vehicle

OW_PLUGIN(physics_vehicle, VehicleModule);
OW_REGISTER_COMPONENT_SERIALIZED(physics_vehicle, physics_vehicle::VehicleComponent);
