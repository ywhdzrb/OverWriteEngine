// 布娃娃插件实现：盒形刚体链 + SwingTwist 关节 + 实体生命周期清理。

#include "ragdoll_component.hpp"

#define GLM_ENABLE_EXPERIMENTAL

#include <algorithm>
#include <cmath>
#include <unordered_set>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/matrix_decompose.hpp>

#include <ow/log.hpp>
#include <ow/plugin/plugin.hpp>
#include <ow/scene/serialize.hpp>

namespace {

std::uint64_t entityKey(ow::life::Handle<ow::scene::Entity> handle) noexcept {
    return (static_cast<std::uint64_t>(handle.generation) << 32U) |
           static_cast<std::uint64_t>(handle.index);
}

} // namespace

namespace physics_ragdoll {

void RagdollSystem::spawn(ow::physics::World& world, ow::scene::Scene& scene,
                          ow::life::Handle<ow::scene::Entity> handle,
                          RagdollComponent& component, State& state) {
    if (component.bones_.empty()) {
        return;
    }
    glm::vec3 root_position{0.0f};
    glm::quat root_rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 root_scale{1.0f};
    glm::vec3 skew{0.0f};
    glm::vec4 perspective{0.0f};
    glm::decompose(scene.worldMatrix(handle), root_scale, root_rotation, root_position, skew,
                   perspective);
    if (glm::dot(root_rotation, root_rotation) < 1e-8f) {
        root_rotation = glm::quat{1.0f, 0.0f, 0.0f, 0.0f};
    } else {
        root_rotation = glm::normalize(root_rotation);
    }

    std::vector<glm::vec3> positions(component.bones_.size(), root_position);
    std::vector<glm::quat> rotations(component.bones_.size(), root_rotation);
    std::vector<glm::vec3> joint_positions(component.bones_.size(), root_position);
    std::vector<int> body_index(component.bones_.size(), -1);
    state.bodies_.reserve(component.bones_.size());
    state.joints_.reserve(component.bones_.size());
    state.matrices_.resize(component.bones_.size());

    for (std::size_t index = 0; index < component.bones_.size(); ++index) {
        const BoneDesc& bone = component.bones_[index];
        const bool has_parent = bone.parent_ >= 0 &&
                                static_cast<std::size_t>(bone.parent_) < index;
        const glm::vec3 parent_position = has_parent
                                              ? positions[static_cast<std::size_t>(bone.parent_)]
                                              : root_position;
        const glm::quat parent_rotation = has_parent
                                              ? rotations[static_cast<std::size_t>(bone.parent_)]
                                              : root_rotation;
        const glm::vec3 joint_position = parent_position + parent_rotation * bone.joint_offset_;
        const glm::vec3 center = joint_position + parent_rotation * bone.center_offset_;

        ow::physics::BodyDesc desc{};
        desc.shape_.type_ = ow::physics::ShapeType::Box;
        desc.shape_.half_extent_ = glm::max(glm::abs(bone.half_extent_), glm::vec3(0.01f));
        desc.position_ = center;
        desc.rotation_ = parent_rotation;
        desc.friction_ = std::max(0.0f, bone.friction_);
        // user_data 必须逐骨骼唯一：World 用它作为 findBody 的键
        const std::uint64_t bone_user_data =
            entityKey(handle) ^ (static_cast<std::uint64_t>(index + 1U) * 0x9E3779B97F4A7C15ULL);
        const ow::physics::BodyId body = world.createBody(desc, bone_user_data);
        if (!body.valid()) {
            continue;
        }
        positions[index] = center;
        rotations[index] = parent_rotation;
        joint_positions[index] = joint_position;
        body_index[index] = static_cast<int>(state.bodies_.size());
        state.bodies_.push_back(body);
    }

    // 关节在全部刚体创建后建立；锚点为创建时的世界坐标。
    for (std::size_t index = 0; index < component.bones_.size(); ++index) {
        const int parent_index = component.bones_[index].parent_;
        if (parent_index < 0 || static_cast<std::size_t>(parent_index) >= index ||
            body_index[index] < 0 || body_index[static_cast<std::size_t>(parent_index)] < 0) {
            continue;
        }
        ow::physics::JointDesc joint{};
        joint.type_ = ow::physics::JointDesc::Type::SwingTwist;
        joint.body_a_ = state.bodies_[static_cast<std::size_t>(body_index[parent_index])];
        joint.body_b_ = state.bodies_[static_cast<std::size_t>(body_index[index])];
        joint.anchor_a_ = joint_positions[index];
        joint.anchor_b_ = joint_positions[index];
        joint.swing_limit_degrees_ = 70.0f;
        joint.twist_min_degrees_ = -45.0f;
        joint.twist_max_degrees_ = 45.0f;
        const std::uint32_t joint_id = world.createJoint(joint);
        if (joint_id != 0U) {
            state.joints_.push_back(joint_id);
        }
    }
    state.matrices_.resize(state.bodies_.size(), glm::mat4(1.0f));
}

void RagdollSystem::update(ow::physics::World& world, ow::scene::Scene& scene,
                           float /*delta_seconds*/) {
    if (world_ != &world) {
        // 旧 World 已销毁时不能解引用；只清状态
        states_.clear();
        world_ = &world;
    }
    std::unordered_set<std::uint64_t> seen;
    scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity> handle,
                            ow::scene::Entity& entity) {
        auto* component = entity.get<RagdollComponent>();
        if (component == nullptr) {
            return;
        }
        const std::uint64_t key = entityKey(handle);
        seen.insert(key);
        State& state = states_[key];
        if (state.bodies_.empty()) {
            spawn(world, scene, handle, *component, state);
        }
        if (state.bodies_.empty()) {
            return;
        }
        state.matrices_.resize(state.bodies_.size());
        for (std::size_t index = 0; index < state.bodies_.size(); ++index) {
            const glm::vec3 position = world.bodyPosition(state.bodies_[index]);
            const glm::quat rotation = world.bodyRotation(state.bodies_[index]);
            state.matrices_[index] =
                glm::translate(glm::mat4(1.0f), position) * glm::mat4_cast(rotation);
        }
        component->bone_matrices_ = state.matrices_;
    });

    for (auto iterator = states_.begin(); iterator != states_.end();) {
        if (seen.contains(iterator->first)) {
            ++iterator;
            continue;
        }
        destroyState(world, iterator->second);
        iterator = states_.erase(iterator);
    }
}

void RagdollSystem::shutdown(ow::physics::World& world) {
    if (world_ != &world) {
        states_.clear();
        world_ = nullptr;
        return;
    }
    for (auto& [key, state] : states_) {
        (void)key;
        destroyState(world, state);
    }
    states_.clear();
    world_ = nullptr;
}

std::size_t RagdollSystem::bodyCount() const noexcept {
    std::size_t count = 0;
    for (const auto& [key, state] : states_) {
        (void)key;
        count += state.bodies_.size();
    }
    return count;
}

void RagdollSystem::destroyState(ow::physics::World& world, State& state) {
    for (ow::physics::BodyId body : state.bodies_) {
        world.destroyBody(body);
    }
    state.bodies_.clear();
    state.joints_.clear();
    state.matrices_.clear();
}

} // namespace physics_ragdoll

namespace {

struct RagdollModule final : ow::plugin::Module {
    physics_ragdoll::RagdollSystem system_;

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

namespace physics_ragdoll {

void toJson(const RagdollComponent& component, ow::scene::Json& json) {
    ow::scene::Json bones = ow::scene::Json::array();
    for (const BoneDesc& bone : component.bones_) {
        ow::scene::Json item;
        item["name"] = bone.name_;
        item["parent"] = bone.parent_;
        item["joint_offset"] = {bone.joint_offset_.x, bone.joint_offset_.y, bone.joint_offset_.z};
        item["center_offset"] = {bone.center_offset_.x, bone.center_offset_.y,
                                 bone.center_offset_.z};
        item["half_extent"] = {bone.half_extent_.x, bone.half_extent_.y, bone.half_extent_.z};
        item["friction"] = bone.friction_;
        bones.push_back(std::move(item));
    }
    json["bones"] = std::move(bones);
}

void fromJson(RagdollComponent& component, const ow::scene::Json& json) {
    component.bones_.clear();
    component.bone_matrices_.clear();
    const auto bones = json.find("bones");
    if (bones == json.end() || !bones->is_array()) {
        return;
    }
    const auto read_vec3 = [](const ow::scene::Json& value, const glm::vec3& fallback) {
        if (!value.is_array() || value.size() != 3) {
            return fallback;
        }
        return glm::vec3{value[0].get<float>(), value[1].get<float>(), value[2].get<float>()};
    };
    for (const auto& item : *bones) {
        if (!item.is_object()) {
            continue;
        }
        BoneDesc bone;
        const auto name = item.find("name");
        if (name != item.end() && name->is_string()) {
            bone.name_ = name->get<std::string>();
        }
        const auto parent = item.find("parent");
        if (parent != item.end() && parent->is_number_integer()) {
            bone.parent_ = parent->get<int>();
        }
        const auto joint_offset = item.find("joint_offset");
        if (joint_offset != item.end()) {
            bone.joint_offset_ = read_vec3(*joint_offset, bone.joint_offset_);
        }
        const auto center_offset = item.find("center_offset");
        if (center_offset != item.end()) {
            bone.center_offset_ = read_vec3(*center_offset, bone.center_offset_);
        }
        const auto half_extent = item.find("half_extent");
        if (half_extent != item.end()) {
            bone.half_extent_ = read_vec3(*half_extent, bone.half_extent_);
        }
        const auto friction = item.find("friction");
        if (friction != item.end() && friction->is_number()) {
            bone.friction_ = friction->get<float>();
        }
        component.bones_.push_back(std::move(bone));
    }
}

} // namespace physics_ragdoll

OW_PLUGIN(physics_ragdoll, RagdollModule);
OW_REGISTER_COMPONENT_SERIALIZED(physics_ragdoll, physics_ragdoll::RagdollComponent);
