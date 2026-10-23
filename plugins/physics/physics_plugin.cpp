// 物理插件：场景实体 ↔ 物理世界刚体同步（盒/球/胶囊）。
// 依赖：主程序在 PluginHost 的 Context.physics 注入 ow::physics::World；
//       本插件只负责组件生命周期与变换写回，不拥有物理世界。
// 组件：physics_plugin::RigidBody（见 physics_body.hpp）。
// 说明：物理实体的 Transform 由本插件接管，外部不要逐帧写入。

#include "physics_body.hpp"
#include "physics_query.hpp"

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

#include <ow/log.hpp>
#include <ow/physics/world.hpp>
#include <ow/plugin/plugin.hpp>
#include <ow/scene/scene.hpp>
#include <ow/scene/serialize.hpp>

namespace {

// 实体句柄打包成物理 body 的 user_data（插件间共享同一约定）
std::uint64_t entityKey(ow::life::Handle<ow::scene::Entity> handle) noexcept {
    return (static_cast<std::uint64_t>(handle.generation) << 32U) | handle.index;
}

ow::physics::ShapeType toShapeType(physics_plugin::RigidBody::Shape shape) noexcept {
    switch (shape) {
        case physics_plugin::RigidBody::Shape::Sphere:
            return ow::physics::ShapeType::Sphere;
        case physics_plugin::RigidBody::Shape::Capsule:
            return ow::physics::ShapeType::Capsule;
        case physics_plugin::RigidBody::Shape::Box:
        default:
            return ow::physics::ShapeType::Box;
    }
}

const char* shapeName(physics_plugin::RigidBody::Shape shape) noexcept {
    switch (shape) {
        case physics_plugin::RigidBody::Shape::Sphere:
            return "sphere";
        case physics_plugin::RigidBody::Shape::Capsule:
            return "capsule";
        case physics_plugin::RigidBody::Shape::Box:
        default:
            return "box";
    }
}

physics_plugin::RigidBody::Shape shapeFromName(const std::string& name) noexcept {
    if (name == "sphere") {
        return physics_plugin::RigidBody::Shape::Sphere;
    }
    if (name == "capsule") {
        return physics_plugin::RigidBody::Shape::Capsule;
    }
    return physics_plugin::RigidBody::Shape::Box;
}

ow::physics::World* g_active_world = nullptr;

struct PhysicsModule final : ow::plugin::Module {
    void onStart(const ow::plugin::Context& context) override {
        if (context.physics == nullptr) {
            throw std::runtime_error("物理插件需要 Context.physics（主程序创建 ow::physics::World）");
        }
        world_ = context.physics;
        g_active_world = world_;
        OW_LOG_INFO("[physics] 刚体同步启动（盒/球/胶囊，固定步长 1/60）");
    }

    void onUpdate(const ow::plugin::Context& context, float delta_seconds) override {
        if (world_ == nullptr || context.scene == nullptr) {
            return;
        }
        syncBodies(*context.scene);
        world_->step(delta_seconds);
        writeBack(*context.scene);
    }

    void onStop(const ow::plugin::Context& /*context*/) override {
        if (world_ != nullptr) {
            for (const auto& [key, body] : bodies_) {
                (void)key;
                world_->destroyBody(body);
            }
        }
        bodies_.clear();
        world_ = nullptr;
        g_active_world = nullptr;
        OW_LOG_INFO("[physics] 刚体同步关闭");
    }

private:
    void syncBodies(ow::scene::Scene& scene) {
        alive_.clear();
        scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity> handle,
                                ow::scene::Entity& entity) {
            auto* body_component = entity.get<physics_plugin::RigidBody>();
            if (body_component == nullptr) {
                return;
            }
            const std::uint64_t key = entityKey(handle);
            alive_.insert(key);
            if (bodies_.contains(key)) {
                return;
            }

            ow::physics::BodyDesc desc{};
            desc.shape_.type_ = toShapeType(body_component->shape_);
            desc.shape_.half_extent_ = body_component->half_extent_;
            desc.shape_.radius_ = body_component->radius_;
            desc.shape_.half_height_ = body_component->half_height_;
            desc.position_ = entity.transform().position_;
            desc.rotation_ = entity.transform().rotation_;
            desc.initial_velocity_ = body_component->initial_velocity_;
            desc.restitution_ = body_component->restitution_;
            desc.friction_ = body_component->friction_;
            desc.gravity_ = body_component->gravity_;
            desc.dynamic_ = body_component->dynamic_;

            try {
                bodies_.emplace(key, world_->createBody(desc, key));
            } catch (const std::exception& error) {
                OW_LOG_ERROR("[physics] 刚体创建失败：{}", error.what());
            }
        });

        // 实体销毁 / 组件移除：回收对应刚体
        for (auto it = bodies_.begin(); it != bodies_.end();) {
            if (!alive_.contains(it->first)) {
                world_->destroyBody(it->second);
                it = bodies_.erase(it);
            } else {
                ++it;
            }
        }
    }

    void writeBack(ow::scene::Scene& scene) {
        scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity> handle,
                                ow::scene::Entity& entity) {
            auto* body_component = entity.get<physics_plugin::RigidBody>();
            if (body_component == nullptr || !body_component->dynamic_) {
                return;  // 静态体由场景摆位置，不反向覆盖
            }
            const auto it = bodies_.find(entityKey(handle));
            if (it == bodies_.end()) {
                return;
            }
            entity.transform().position_ = world_->bodyPosition(it->second);
            entity.transform().rotation_ = world_->bodyRotation(it->second);
        });
    }

    ow::physics::World* world_ = nullptr;
    std::unordered_map<std::uint64_t, ow::physics::BodyId> bodies_;
    std::unordered_set<std::uint64_t> alive_;
};

} // namespace

namespace physics_plugin {

bool overlapSphere(const glm::vec3& center, float radius) {
    return g_active_world != nullptr && g_active_world->overlapSphere(center, radius);
}

void toJson(const RigidBody& body, ow::scene::Json& json) {
    json["shape"] = shapeName(body.shape_);
    json["half_extent"] = {body.half_extent_.x, body.half_extent_.y, body.half_extent_.z};
    json["radius"] = body.radius_;
    json["half_height"] = body.half_height_;
    json["initial_velocity"] = {body.initial_velocity_.x, body.initial_velocity_.y,
                                body.initial_velocity_.z};
    json["restitution"] = body.restitution_;
    json["friction"] = body.friction_;
    json["gravity"] = body.gravity_;
    json["dynamic"] = body.dynamic_;
}

void fromJson(RigidBody& body, const ow::scene::Json& json) {
    const auto readVec3 = [&json](const char* key, const glm::vec3& fallback) {
        const auto value = json.find(key);
        if (value == json.end() || !value->is_array() || value->size() != 3) {
            return fallback;
        }
        return glm::vec3{(*value)[0].get<float>(), (*value)[1].get<float>(),
                         (*value)[2].get<float>()};
    };
    body.shape_ = shapeFromName(json.value("shape", std::string("box")));
    body.half_extent_ = readVec3("half_extent", body.half_extent_);
    body.radius_ = json.value("radius", body.radius_);
    body.half_height_ = json.value("half_height", body.half_height_);
    body.initial_velocity_ = readVec3("initial_velocity", body.initial_velocity_);
    body.restitution_ = json.value("restitution", body.restitution_);
    body.friction_ = json.value("friction", body.friction_);
    body.gravity_ = json.value("gravity", body.gravity_);
    body.dynamic_ = json.value("dynamic", body.dynamic_);
}

} // namespace physics_plugin

OW_PLUGIN(physics, PhysicsModule);
OW_REGISTER_COMPONENT_SERIALIZED(physics_body, physics_plugin::RigidBody);
