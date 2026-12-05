// 骨骼与姿态实现：拓扑校验、姿态混合、蒙皮矩阵计算。

#include "ow/anim/skeleton.hpp"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>

namespace ow::anim {

Skeleton::Skeleton(std::vector<Bone> bones) : bones_(std::move(bones)) {}

std::size_t Skeleton::boneCount() const noexcept {
    return bones_.size();
}

const Bone& Skeleton::bone(std::size_t index) const {
    return bones_.at(index);
}

int Skeleton::findBone(std::string_view name) const noexcept {
    for (std::size_t i = 0; i < bones_.size(); ++i) {
        if (bones_[i].name_ == name) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool Skeleton::valid() const noexcept {
    for (std::size_t i = 0; i < bones_.size(); ++i) {
        const int parent = bones_[i].parent_;
        if (parent < -1 || parent >= static_cast<int>(i)) {
            return false;
        }
    }
    return true;
}

Pose::Pose(std::size_t bone_count) {
    resize(bone_count);
}

void Pose::resize(std::size_t bone_count) {
    translations_.resize(bone_count, glm::vec3(0.0f));
    rotations_.resize(bone_count, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    scales_.resize(bone_count, glm::vec3(1.0f));
}

std::size_t Pose::boneCount() const noexcept {
    return translations_.size();
}

void Pose::reset() noexcept {
    std::fill(translations_.begin(), translations_.end(), glm::vec3(0.0f));
    std::fill(rotations_.begin(), rotations_.end(), glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
    std::fill(scales_.begin(), scales_.end(), glm::vec3(1.0f));
}

glm::vec3& Pose::translation(std::size_t index) noexcept {
    return translations_[index];
}

const glm::vec3& Pose::translation(std::size_t index) const noexcept {
    return translations_[index];
}

glm::quat& Pose::rotation(std::size_t index) noexcept {
    return rotations_[index];
}

const glm::quat& Pose::rotation(std::size_t index) const noexcept {
    return rotations_[index];
}

glm::vec3& Pose::scale(std::size_t index) noexcept {
    return scales_[index];
}

const glm::vec3& Pose::scale(std::size_t index) const noexcept {
    return scales_[index];
}

void blendPoses(const Pose& a, const Pose& b, float weight, Pose& out) {
    const float w = std::clamp(weight, 0.0f, 1.0f);
    const std::size_t count = std::max(a.boneCount(), b.boneCount());
    if (out.boneCount() != count) {
        out.resize(count);
    }
    for (std::size_t i = 0; i < count; ++i) {
        const bool in_a = i < a.boneCount();
        const bool in_b = i < b.boneCount();
        const glm::vec3 ta = in_a ? a.translation(i) : glm::vec3(0.0f);
        const glm::vec3 tb = in_b ? b.translation(i) : glm::vec3(0.0f);
        const glm::quat ra = in_a ? a.rotation(i) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        glm::quat rb = in_b ? b.rotation(i) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        const glm::vec3 sa = in_a ? a.scale(i) : glm::vec3(1.0f);
        const glm::vec3 sb = in_b ? b.scale(i) : glm::vec3(1.0f);

        // 四元数取短路径：负点积时翻转，避免绕远路插值
        if (glm::dot(ra, rb) < 0.0f) {
            rb = -rb;
        }
        out.translation(i) = glm::mix(ta, tb, w);
        out.rotation(i) = glm::normalize(glm::slerp(ra, rb, w));
        out.scale(i) = glm::mix(sa, sb, w);
    }
}

bool computeSkinningMatrices(const Skeleton& skeleton, const Pose& pose,
                             std::vector<glm::mat4>& out) {
    const std::size_t count = skeleton.boneCount();
    if (count == 0 || pose.boneCount() != count || !skeleton.valid()) {
        return false;
    }
    // 先存全局变换，再原地乘 inverseBind 覆盖为蒙皮矩阵，避免额外分配
    out.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        const glm::mat4 local = glm::translate(glm::mat4(1.0f), pose.translation(i)) *
                                glm::mat4_cast(pose.rotation(i)) *
                                glm::scale(glm::mat4(1.0f), pose.scale(i));
        const int parent = skeleton.bone(i).parent_;
        out[i] = parent >= 0 ? out[static_cast<std::size_t>(parent)] * local : local;
    }
    for (std::size_t i = 0; i < count; ++i) {
        out[i] *= skeleton.bone(i).inverse_bind_;
    }
    return true;
}

} // namespace ow::anim
