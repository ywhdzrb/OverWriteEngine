// 根运动实现：通道级采样、循环回绕的尾段+首段增量。

#include "ow/anim/root_motion.hpp"

#include <algorithm>
#include <cmath>

namespace ow::anim {
namespace {

float wrapTime(double time, double duration) noexcept {
    double wrapped = std::fmod(time, duration);
    if (wrapped < 0.0) {
        wrapped += duration;
    }
    return static_cast<float>(wrapped);
}

glm::quat rotationDelta(const glm::quat& from, const glm::quat& to) noexcept {
    return glm::normalize(to * glm::conjugate(from));
}

RootMotionDelta sampleDelta(const RootMotionSample& from, const RootMotionSample& to) noexcept {
    RootMotionDelta delta;
    delta.translation_ = to.translation_ - from.translation_;
    delta.rotation_ = rotationDelta(from.rotation_, to.rotation_);
    return delta;
}

} // namespace

RootMotionSample sampleRootMotion(const AnimationClip& clip, std::size_t root_bone,
                                  float time) {
    RootMotionSample sample;
    if (root_bone >= clip.channelCount()) {
        return sample;
    }
    const BoneChannels& channels = clip.channels(root_bone);
    if (channels.translation_) {
        sample.translation_ = sampleVector(*channels.translation_, time);
    }
    if (channels.rotation_) {
        sample.rotation_ = sampleQuaternion(*channels.rotation_, time);
    }
    return sample;
}

RootMotionDelta computeRootMotionDelta(const AnimationClip& clip, std::size_t root_bone,
                                       float previous_time, float current_time) {
    const float duration = clip.duration();
    if (!clip.loop() || duration <= 1e-6f) {
        const RootMotionSample previous = sampleRootMotion(clip, root_bone, previous_time);
        const RootMotionSample current = sampleRootMotion(clip, root_bone, current_time);
        return sampleDelta(previous, current);
    }

    const auto previous_cycle =
        std::floor(static_cast<double>(previous_time) / static_cast<double>(duration));
    const auto current_cycle =
        std::floor(static_cast<double>(current_time) / static_cast<double>(duration));
    const bool wrapped =
        current_cycle != previous_cycle || current_time < previous_time;
    if (!wrapped) {
        // 循环剪辑：通道采样本身会 clamp，必须先把时间取模到 [0, duration)
        const RootMotionSample previous =
            sampleRootMotion(clip, root_bone, wrapTime(previous_time, duration));
        const RootMotionSample current =
            sampleRootMotion(clip, root_bone, wrapTime(current_time, duration));
        return sampleDelta(previous, current);
    }

    // 跨回绕：尾段（上一时间 → 剪辑尾端点）+ 首段（剪辑首端点 → 当前时间）
    const RootMotionSample previous =
        sampleRootMotion(clip, root_bone, wrapTime(previous_time, duration));
    const RootMotionSample current =
        sampleRootMotion(clip, root_bone, wrapTime(current_time, duration));
    const RootMotionSample start = sampleRootMotion(clip, root_bone, 0.0f);
    const RootMotionSample end = sampleRootMotion(clip, root_bone, duration);

    RootMotionDelta delta;
    delta.translation_ = (end.translation_ - previous.translation_) +
                         (current.translation_ - start.translation_);
    delta.rotation_ = glm::normalize(rotationDelta(previous.rotation_, end.rotation_) *
                                     rotationDelta(start.rotation_, current.rotation_));
    return delta;
}

} // namespace ow::anim
