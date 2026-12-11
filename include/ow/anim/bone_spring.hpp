// 骨骼弹簧：对指定骨骼链施加世界空间弹簧-阻尼，用于头发、裙摆、尾巴等次级动画。
// 用法：Animator 写入 Pose 后、计算蒙皮矩阵前调用 update()。
// 模型：每根弹簧骨骼视为父骨骼末端的一个质点，弹簧追随动画驱动的目标位置，
// 受世界重力与阻尼；积分后把骨骼约束回静止段长，并写回局部平移。
// 骨骼旋转保持动画值，因此适合“关节位置摆动”的链式挂件。
// 线程安全：无，主线程使用。

#pragma once

#include <ow/anim/skeleton.hpp>

#include <glm/glm.hpp>

#include <cstddef>
#include <span>
#include <string>
#include <vector>

namespace ow::anim {

struct SpringBoneDesc {
    std::string bone_;           // Skeleton 骨骼名，必须有父骨骼与静止段长
    float stiffness_ = 20.0f;    // 弹簧刚度（1/s^2）
    float damping_ = 5.0f;       // 阻尼（1/s）
    float gravity_scale_ = 1.0f; // 世界重力倍率
};

class BoneSpring {
public:
    // 解析骨骼名并校验：必须存在、有父骨骼、静止平移非零、不重复
    BoneSpring(const Skeleton& skeleton, std::span<const SpringBoneDesc> bones,
               glm::vec3 gravity = {0.0f, -9.81f, 0.0f});

    // 读取当前姿态，按骨骼索引顺序更新弹簧骨骼的局部平移
    void update(const Skeleton& skeleton, Pose& pose, float delta_seconds);
    void reset() noexcept;

    [[nodiscard]] std::size_t springCount() const noexcept { return states_.size(); }

private:
    struct State {
        std::size_t bone_ = 0;
        float length_ = 0.0f;
        glm::vec3 position_{0.0f};
        glm::vec3 velocity_{0.0f};
        float stiffness_ = 20.0f;
        float damping_ = 5.0f;
        float gravity_scale_ = 1.0f;
        bool initialized_ = false;
    };

    std::vector<State> states_;
    std::vector<glm::mat4> globals_;
    glm::vec3 gravity_{0.0f, -9.81f, 0.0f};
};

} // namespace ow::anim
