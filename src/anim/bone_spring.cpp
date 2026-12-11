// 骨骼弹簧实现：世界空间半隐式欧拉积分 + 段长约束。

#include "ow/anim/bone_spring.hpp"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <unordered_set>

namespace ow::anim {
namespace {

glm::mat4 localMatrix(const Pose& pose, std::size_t index) {
    return glm::translate(glm::mat4(1.0f), pose.translation(index)) *
           glm::mat4_cast(pose.rotation(index)) *
           glm::scale(glm::mat4(1.0f), pose.scale(index));
}

void computeGlobals(const Skeleton& skeleton, const Pose& pose,
                    std::vector<glm::mat4>& globals) {
    const std::size_t count = skeleton.boneCount();
    globals.resize(count);
    for (std::size_t index = 0; index < count; ++index) {
        const glm::mat4 local = localMatrix(pose, index);
        const int parent = skeleton.bone(index).parent_;
        globals[index] = parent < 0 ? local : globals[static_cast<std::size_t>(parent)] * local;
    }
}

} // namespace

BoneSpring::BoneSpring(const Skeleton& skeleton, std::span<const SpringBoneDesc> bones,
                       glm::vec3 gravity)
    : gravity_(gravity) {
    if (!skeleton.valid()) {
        throw std::invalid_argument("Skeleton 拓扑非法，无法创建骨骼弹簧");
    }
    std::unordered_set<std::size_t> used;
    for (const SpringBoneDesc& desc : bones) {
        const int index = skeleton.findBone(desc.bone_);
        if (index < 0) {
            throw std::invalid_argument("弹簧骨骼不存在：" + desc.bone_);
        }
        const Bone& bone = skeleton.bone(static_cast<std::size_t>(index));
        if (bone.parent_ < 0) {
            throw std::invalid_argument("弹簧骨骼必须有父骨骼：" + desc.bone_);
        }
        const float length = glm::length(bone.rest_translation_);
        if (length <= 1e-5f) {
            throw std::invalid_argument("弹簧骨骼静止段长为 0：" + desc.bone_);
        }
        if (!used.insert(static_cast<std::size_t>(index)).second) {
            throw std::invalid_argument("弹簧骨骼重复：" + desc.bone_);
        }
        State state;
        state.bone_ = static_cast<std::size_t>(index);
        state.length_ = length;
        state.velocity_ = glm::vec3(0.0f);
        state.stiffness_ = desc.stiffness_;
        state.damping_ = desc.damping_;
        state.gravity_scale_ = desc.gravity_scale_;
        states_.push_back(state);
    }
    // 按骨骼索引升序处理，保证父弹簧先于子弹簧（拓扑序）
    std::sort(states_.begin(), states_.end(),
              [](const State& a, const State& b) { return a.bone_ < b.bone_; });
}

void BoneSpring::update(const Skeleton& skeleton, Pose& pose, float delta_seconds) {
    if (skeleton.boneCount() != pose.boneCount()) {
        throw std::invalid_argument("骨骼弹簧：Skeleton 与 Pose 数量不一致");
    }
    if (delta_seconds <= 0.0f || states_.empty()) {
        return;
    }
    const float dt = std::clamp(delta_seconds, 1e-4f, 1.0f / 30.0f);
    computeGlobals(skeleton, pose, globals_);
    for (std::size_t i = 0; i < states_.size(); ++i) {
        State& state = states_[i];
        const std::size_t bone_index = state.bone_;
        const int parent = skeleton.bone(bone_index).parent_;
        const glm::vec3 parent_position =
            glm::vec3(globals_[static_cast<std::size_t>(parent)][3]);
        // 目标是父骨骼当前变换下的静止段位置；骨骼自身动画平移不参与，
        // 避免弹簧把上一帧修正当成新的动画输入
        const glm::vec3 target = glm::vec3(
            globals_[static_cast<std::size_t>(parent)] *
            glm::vec4(skeleton.bone(bone_index).rest_translation_, 1.0f));
        if (!state.initialized_) {
            // 第一帧直接对齐动画目标，不从零速度做一次积分（reset 后立即稳定）
            state.position_ = target;
            state.velocity_ = glm::vec3(0.0f);
            state.initialized_ = true;
            const glm::mat4 inverse_parent =
                glm::inverse(globals_[static_cast<std::size_t>(parent)]);
            const glm::vec4 local =
                inverse_parent * glm::vec4(state.position_, 1.0f);
            pose.translation(bone_index) = glm::vec3(local);
            computeGlobals(skeleton, pose, globals_);
            continue;
        }
        const glm::vec3 acceleration = (target - state.position_) * state.stiffness_ -
                                       state.velocity_ * state.damping_ +
                                       gravity_ * state.gravity_scale_;
        state.velocity_ += acceleration * dt;
        state.position_ += state.velocity_ * dt;

        glm::vec3 direction = state.position_ - parent_position;
        if (glm::length(direction) <= 1e-5f) {
            const glm::vec3 rest_world = glm::mat3(globals_[static_cast<std::size_t>(parent)]) *
                                        skeleton.bone(bone_index).rest_translation_;
            direction = rest_world;
            if (glm::length(direction) <= 1e-5f) {
                direction = glm::vec3(0.0f, 1.0f, 0.0f);
            }
        }
        direction = glm::normalize(direction);
        state.position_ = parent_position + direction * state.length_;

        const glm::mat4 inverse_parent =
            glm::inverse(globals_[static_cast<std::size_t>(parent)]);
        const glm::vec4 local = inverse_parent * glm::vec4(state.position_, 1.0f);
        pose.translation(bone_index) = glm::vec3(local);
        computeGlobals(skeleton, pose, globals_);
    }
}

void BoneSpring::reset() noexcept {
    for (State& state : states_) {
        state.initialized_ = false;
        state.position_ = glm::vec3(0.0f);
        state.velocity_ = glm::vec3(0.0f);
    }
}

} // namespace ow::anim
