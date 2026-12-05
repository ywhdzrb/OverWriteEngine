// 根运动：从动画剪辑的根骨骼通道提取位移/旋转增量，供实体 Transform 驱动。
// 职责：把"动画里的根骨骼移动"转成"实体移动"，并支持循环剪辑的回绕语义。
// 约定：
//   - 根骨骼默认索引 0；采样直接走通道（clamp 到首尾），不经过 clip.sample 的循环取模，
//     以便明确区分剪辑首尾端点
//   - 循环剪辑跨回绕时，增量 = (尾端点 - 上一时间) + (当前时间 - 首端点)，
//     使"位移曲线首尾不同"的循环动画也能连续累积位移
//   - 非循环剪辑：增量 = 采样差值；时间倒退时允许负增量
// 用法：
//   RootMotionDelta delta = computeRootMotionDelta(clip, 0, prev_time, curr_time);
//   entity.transform().position_ += delta.translation_;
//   然后把姿态里的根骨骼平移归零（避免骨骼与实体双倍移动）。

#pragma once

#include <cstddef>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "ow/anim/clip.hpp"

namespace ow::anim {

struct RootMotionSample {
    glm::vec3 translation_{0.0f};
    glm::quat rotation_{1.0f, 0.0f, 0.0f, 0.0f};
};

struct RootMotionDelta {
    glm::vec3 translation_{0.0f};
    glm::quat rotation_{1.0f, 0.0f, 0.0f, 0.0f};
};

// 采样剪辑在 time 时刻的根骨骼局部 TRS（通道缺失输出单位值）
[[nodiscard]] RootMotionSample sampleRootMotion(const AnimationClip& clip,
                                                std::size_t root_bone, float time);

// 计算 [previous_time, current_time] 的根运动增量
[[nodiscard]] RootMotionDelta computeRootMotionDelta(const AnimationClip& clip,
                                                     std::size_t root_bone,
                                                     float previous_time,
                                                     float current_time);

} // namespace ow::anim
