// 动画器实现：时间推进、当前/上一份剪辑采样、淡化混合。

#include "ow/anim/animator.hpp"

#include <algorithm>
#include <cmath>

namespace ow::anim {

void Animator::setBoneCount(std::size_t bone_count) {
    bone_count_ = bone_count;
    pose_.resize(bone_count);
    previous_pose_.resize(bone_count);
}

std::size_t Animator::boneCount() const noexcept {
    return bone_count_;
}

void Animator::play(const AnimationClip* clip, float fade_seconds) {
    if (clip == nullptr) {
        stop();
        return;
    }
    // 首次播放或目标相同：直接切换；否则把当前状态记为淡化源
    const bool has_current = current_ != nullptr;
    if (has_current && current_ != clip && fade_seconds > 0.0f) {
        previous_ = current_;
        previous_time_ = time_;
        fade_duration_ = fade_seconds;
        fade_elapsed_ = 0.0f;
    } else {
        previous_ = nullptr;
        fade_duration_ = 0.0f;
        fade_elapsed_ = 0.0f;
    }
    current_ = clip;
    time_ = 0.0f;
    if (clip->channelCount() != bone_count_) {
        setBoneCount(clip->channelCount());
    }
}

void Animator::stop() {
    current_ = nullptr;
    previous_ = nullptr;
    time_ = 0.0f;
    fade_duration_ = 0.0f;
    fade_elapsed_ = 0.0f;
    pose_.reset();
}

void Animator::update(float dt) {
    if (!(dt > 0.0f) || !std::isfinite(dt) || current_ == nullptr) {
        return;
    }
    time_ += dt;

    const bool fading = previous_ != nullptr && fade_elapsed_ < fade_duration_;
    if (fading) {
        fade_elapsed_ += dt;
        previous_time_ += dt;
    }

    sampleClip(current_, time_, pose_);

    if (fading) {
        sampleClip(previous_, previous_time_, previous_pose_);
        const float alpha = fade_duration_ > 0.0f
                                ? std::clamp(fade_elapsed_ / fade_duration_, 0.0f, 1.0f)
                                : 1.0f;
        // 输出与输入同索引重合：blendPoses 逐元素读写，彼此不重叠
        blendPoses(previous_pose_, pose_, alpha, pose_);
        if (fade_elapsed_ >= fade_duration_) {
            previous_ = nullptr;
            fade_duration_ = 0.0f;
            fade_elapsed_ = 0.0f;
        }
    }
}

const Pose& Animator::pose() const noexcept {
    return pose_;
}

const AnimationClip* Animator::clip() const noexcept {
    return current_;
}

float Animator::time() const noexcept {
    return time_;
}

bool Animator::finished() const noexcept {
    if (current_ == nullptr) {
        return true;
    }
    return !current_->loop() && current_->duration() > 0.0f && time_ >= current_->duration();
}

void Animator::sampleClip(const AnimationClip* clip, float time, Pose& out) const {
    if (clip == nullptr) {
        out.reset();
        return;
    }
    clip->sample(time, out);
}

} // namespace ow::anim
