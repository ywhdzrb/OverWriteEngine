// 物理关节插件：DistanceJoint（绳/链）与 HingeJoint（铰链）。
// 依赖：Context.physics（主程序注入的 ow::physics::World）。
// 两端实体必须有 physics_body 刚体；约束在 body 就绪后自动创建（延迟一帧重试）。
// 参数变化（锚点/距离/角度）会按字段哈希触发约束重建。

#include "joint_components.hpp"

#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <stdexcept>
#include <utility>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <ow/log.hpp>
#include <ow/physics/world.hpp>
#include <ow/plugin/plugin.hpp>
#include <ow/scene/scene.hpp>
#include <ow/scene/serialize.hpp>

namespace {

std::uint64_t entityKey(ow::life::Handle<ow::scene::Entity> handle) noexcept {
    return (static_cast<std::uint64_t>(handle.generation) << 32U) | handle.index;
}

ow::life::Handle<ow::scene::Entity> handleFromKey(std::uint64_t key) noexcept {
    return {static_cast<std::uint32_t>(key & 0xFFFFFFFFULL),
            static_cast<std::uint32_t>(key >> 32U)};
}

glm::vec3 worldPoint(const ow::scene::Transform& transform, const glm::vec3& local) {
    return glm::vec3(transform.matrix() * glm::vec4(local, 1.0f));
}

void combine(std::size_t& hash, std::size_t value) {
    hash ^= value + 0x9E3779B97F4A7C15ULL + (hash << 6U) + (hash >> 2U);
}

void combine(std::size_t& hash, float value) {
    combine(hash, std::hash<float>{}(value));
}

void combine(std::size_t& hash, const glm::vec3& value) {
    combine(hash, value.x);
    combine(hash, value.y);
    combine(hash, value.z);
}

std::size_t hashDistance(const physics_plugin::DistanceJoint& joint) {
    std::size_t hash = 0;
    combine(hash, static_cast<std::size_t>(joint.other_.index));
    combine(hash, static_cast<std::size_t>(joint.other_.generation));
    combine(hash, joint.anchor_);
    combine(hash, joint.other_anchor_);
    combine(hash, joint.min_distance_);
    combine(hash, joint.max_distance_);
    return hash;
}

std::size_t hashHinge(const physics_plugin::HingeJoint& joint) {
    std::size_t hash = 0;
    combine(hash, static_cast<std::size_t>(joint.other_.index));
    combine(hash, static_cast<std::size_t>(joint.other_.generation));
    combine(hash, joint.anchor_);
    combine(hash, joint.other_anchor_);
    combine(hash, joint.axis_);
    combine(hash, joint.min_angle_degrees_);
    combine(hash, joint.max_angle_degrees_);
    return hash;
}

struct JointKey {
    std::uint64_t entity_ = 0;
    std::uint8_t kind_ = 0;  // 0 = Distance, 1 = Hinge

    friend bool operator<(const JointKey& a, const JointKey& b) noexcept {
        return a.entity_ < b.entity_ || (a.entity_ == b.entity_ && a.kind_ < b.kind_);
    }
};

struct JointRecord {
    std::uint32_t handle_ = 0;
    std::size_t hash_ = 0;
};

struct JointsModule final : ow::plugin::Module {
    void onStart(const ow::plugin::Context& context) override {
        if (context.physics == nullptr) {
            throw std::runtime_error("physics_joints 需要 Context.physics");
        }
        world_ = context.physics;
        OW_LOG_INFO("[physics_joints] 关节插件启动（距离/铰链）");
    }

    void onUpdate(const ow::plugin::Context& context, float /*delta_seconds*/) override {
        if (world_ == nullptr || context.scene == nullptr) {
            return;
        }
        ow::scene::Scene& scene = *context.scene;
        scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity> handle,
                                ow::scene::Entity& entity) {
            const std::uint64_t key = entityKey(handle);
            if (const auto* distance = entity.get<physics_plugin::DistanceJoint>();
                distance != nullptr) {
                ensureDistance(scene, handle, key, entity, *distance);
            }
            if (const auto* hinge = entity.get<physics_plugin::HingeJoint>(); hinge != nullptr) {
                ensureHinge(scene, handle, key, entity, *hinge);
            }
        });
        prune(scene);
    }

    void onStop(const ow::plugin::Context& /*context*/) override {
        if (world_ != nullptr) {
            for (const auto& [key, record] : records_) {
                (void)key;
                world_->destroyJoint(record.handle_);
            }
        }
        records_.clear();
        world_ = nullptr;
        OW_LOG_INFO("[physics_joints] 关节插件关闭");
    }

private:
    void resetRecord(const JointKey& key) {
        const auto it = records_.find(key);
        if (it != records_.end()) {
            world_->destroyJoint(it->second.handle_);
            records_.erase(it);
        }
    }

    void ensureDistance(ow::scene::Scene& scene, ow::life::Handle<ow::scene::Entity> handle,
                        std::uint64_t key, ow::scene::Entity& entity,
                        const physics_plugin::DistanceJoint& component) {
        (void)handle;
        const JointKey joint_key{key, 0};
        const std::size_t hash = hashDistance(component);
        const auto existing = records_.find(joint_key);
        if (existing != records_.end() && existing->second.hash_ == hash) {
            return;
        }
        resetRecord(joint_key);

        const ow::physics::BodyId body_a = world_->findBody(key);
        if (!body_a.valid()) {
            return;  // physics 插件尚未创建刚体，下一帧重试
        }
        ow::physics::JointDesc desc{};
        desc.type_ = ow::physics::JointDesc::Type::Distance;
        desc.body_a_ = body_a;
        desc.anchor_a_ = worldPoint(entity.transform(), component.anchor_);
        if (const ow::scene::Entity* other = scene.getEntity(component.other_);
            other != nullptr) {
            const ow::physics::BodyId body_b = world_->findBody(entityKey(component.other_));
            if (!body_b.valid()) {
                return;
            }
            desc.body_b_ = body_b;
            desc.anchor_b_ = worldPoint(other->transform(), component.other_anchor_);
        } else {
            desc.anchor_b_ = component.other_anchor_;  // 世界坐标
        }
        desc.min_distance_ = component.min_distance_;
        desc.max_distance_ = component.max_distance_;

        const std::uint32_t joint = world_->createJoint(desc);
        if (joint != 0) {
            records_[joint_key] = JointRecord{joint, hash};
            OW_LOG_INFO("[physics_joints] 距离约束已创建（句柄 {}，最大长度 {:.2f}）", joint,
                        component.max_distance_);
        }
    }

    void ensureHinge(ow::scene::Scene& scene, ow::life::Handle<ow::scene::Entity> handle,
                     std::uint64_t key, ow::scene::Entity& entity,
                     const physics_plugin::HingeJoint& component) {
        (void)handle;
        const JointKey joint_key{key, 1};
        const std::size_t hash = hashHinge(component);
        const auto existing = records_.find(joint_key);
        if (existing != records_.end() && existing->second.hash_ == hash) {
            return;
        }
        resetRecord(joint_key);

        const ow::physics::BodyId body_a = world_->findBody(key);
        if (!body_a.valid()) {
            return;
        }
        ow::physics::JointDesc desc{};
        desc.type_ = ow::physics::JointDesc::Type::Hinge;
        desc.body_a_ = body_a;
        desc.anchor_a_ = worldPoint(entity.transform(), component.anchor_);
        if (const ow::scene::Entity* other = scene.getEntity(component.other_);
            other != nullptr) {
            const ow::physics::BodyId body_b = world_->findBody(entityKey(component.other_));
            if (!body_b.valid()) {
                return;
            }
            desc.body_b_ = body_b;
            desc.anchor_b_ = worldPoint(other->transform(), component.other_anchor_);
        } else {
            desc.anchor_b_ = component.other_anchor_;
        }
        glm::vec3 axis = glm::mat3(entity.transform().matrix()) * component.axis_;
        if (glm::dot(axis, axis) < 1e-8f) {
            axis = {0.0f, 1.0f, 0.0f};
        }
        desc.axis_ = glm::normalize(axis);
        desc.min_angle_degrees_ = component.min_angle_degrees_;
        desc.max_angle_degrees_ = component.max_angle_degrees_;

        const std::uint32_t joint = world_->createJoint(desc);
        if (joint != 0) {
            records_[joint_key] = JointRecord{joint, hash};
            OW_LOG_INFO("[physics_joints] 铰链约束已创建（句柄 {}，角度 [{:.0f}, {:.0f}]）", joint,
                        component.min_angle_degrees_, component.max_angle_degrees_);
        }
    }

    // 实体/组件消失后回收约束（组件移除、实体销毁、另一端失效）
    void prune(const ow::scene::Scene& scene) {
        for (auto it = records_.begin(); it != records_.end();) {
            const std::uint64_t key = it->first.entity_;
            const ow::scene::Entity* entity = scene.getEntity(handleFromKey(key));
            const bool present =
                entity != nullptr &&
                ((it->first.kind_ == 0 && entity->get<physics_plugin::DistanceJoint>() != nullptr) ||
                 (it->first.kind_ == 1 && entity->get<physics_plugin::HingeJoint>() != nullptr));
            if (!present) {
                world_->destroyJoint(it->second.handle_);
                it = records_.erase(it);
            } else {
                ++it;
            }
        }
    }

    ow::physics::World* world_ = nullptr;
    std::map<JointKey, JointRecord> records_;
};

} // namespace

namespace physics_plugin {

std::uint64_t packHandle(ow::life::Handle<ow::scene::Entity> handle) noexcept {
    return entityKey(handle);
}

ow::life::Handle<ow::scene::Entity> unpackHandle(std::uint64_t value) noexcept {
    return handleFromKey(value);
}

void toJson(const DistanceJoint& joint, ow::scene::Json& json) {
    json["other"] = packHandle(joint.other_);
    json["anchor"] = {joint.anchor_.x, joint.anchor_.y, joint.anchor_.z};
    json["other_anchor"] = {joint.other_anchor_.x, joint.other_anchor_.y,
                            joint.other_anchor_.z};
    json["min_distance"] = joint.min_distance_;
    json["max_distance"] = joint.max_distance_;
}

void fromJson(DistanceJoint& joint, const ow::scene::Json& json) {
    joint.other_ = unpackHandle(json.value("other", std::uint64_t{0}));
    const auto readVec3 = [&json](const char* key, const glm::vec3& fallback) {
        const auto value = json.find(key);
        if (value == json.end() || !value->is_array() || value->size() != 3) {
            return fallback;
        }
        return glm::vec3{(*value)[0].get<float>(), (*value)[1].get<float>(),
                         (*value)[2].get<float>()};
    };
    joint.anchor_ = readVec3("anchor", joint.anchor_);
    joint.other_anchor_ = readVec3("other_anchor", joint.other_anchor_);
    joint.min_distance_ = json.value("min_distance", joint.min_distance_);
    joint.max_distance_ = json.value("max_distance", joint.max_distance_);
}

void toJson(const HingeJoint& joint, ow::scene::Json& json) {
    json["other"] = packHandle(joint.other_);
    json["anchor"] = {joint.anchor_.x, joint.anchor_.y, joint.anchor_.z};
    json["other_anchor"] = {joint.other_anchor_.x, joint.other_anchor_.y,
                            joint.other_anchor_.z};
    json["axis"] = {joint.axis_.x, joint.axis_.y, joint.axis_.z};
    json["min_angle"] = joint.min_angle_degrees_;
    json["max_angle"] = joint.max_angle_degrees_;
}

void fromJson(HingeJoint& joint, const ow::scene::Json& json) {
    joint.other_ = unpackHandle(json.value("other", std::uint64_t{0}));
    const auto readVec3 = [&json](const char* key, const glm::vec3& fallback) {
        const auto value = json.find(key);
        if (value == json.end() || !value->is_array() || value->size() != 3) {
            return fallback;
        }
        return glm::vec3{(*value)[0].get<float>(), (*value)[1].get<float>(),
                         (*value)[2].get<float>()};
    };
    joint.anchor_ = readVec3("anchor", joint.anchor_);
    joint.other_anchor_ = readVec3("other_anchor", joint.other_anchor_);
    joint.axis_ = readVec3("axis", joint.axis_);
    joint.min_angle_degrees_ = json.value("min_angle", joint.min_angle_degrees_);
    joint.max_angle_degrees_ = json.value("max_angle", joint.max_angle_degrees_);
}

} // namespace physics_plugin

OW_PLUGIN(physics_joints, JointsModule);
OW_REGISTER_COMPONENT_SERIALIZED(distance_joint, physics_plugin::DistanceJoint);
OW_REGISTER_COMPONENT_SERIALIZED(hinge_joint, physics_plugin::HingeJoint);
