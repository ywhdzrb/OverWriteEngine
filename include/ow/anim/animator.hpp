// 动画器：单层剪辑播放与交叉淡化。
// 职责：推进时间、采样当前/上一份剪辑、按淡化权重混合姿态。
// 设计：
//   - 单层（YAGNI）：大型动画图/叠加层/遮罩是后续扩展点，接口以"播放一个剪辑"为单位
//   - 淡化：play() 时记录旧剪辑与旧时间，fade 期间两份剪辑各自推进并混合
//   - 内存：update 只复用内部 Pose，不每帧分配
// 线程安全：非线程安全，每实例单线程使用。
// 用法：
//   animator.setBoneCount(skeleton.boneCount());
//   animator.play(&walk_clip, 0.25f);
//   while (running) { animator.update(dt); computeSkinningMatrices(skeleton, animator.pose(), out); }

#pragma once

#include <cstddef>

#include "ow/anim/clip.hpp"
#include "ow/anim/skeleton.hpp"

namespace ow::anim {

class Animator {
public:
    // 绑定骨骼数；也允许 update 时按剪辑通道数自动调整
    void setBoneCount(std::size_t bone_count);
    [[nodiscard]] std::size_t boneCount() const noexcept;

    // 播放剪辑；fade_seconds > 0 时从当前姿态平滑过渡。
    // clip 为空等价于 stop()。调用方保证 clip 生命周期覆盖播放期。
    void play(const AnimationClip* clip, float fade_seconds = 0.25f);
    void stop();

    // 推进 dt 秒；dt <= 0 或 non-finite 时忽略
    void update(float dt);

    [[nodiscard]] const Pose& pose() const noexcept;
    [[nodiscard]] const AnimationClip* clip() const noexcept;
    [[nodiscard]] float time() const noexcept;
    // 非循环剪辑播放到尾部（之后 pose 停在最后一帧）
    [[nodiscard]] bool finished() const noexcept;

    // 是否处于交叉淡化过渡中（过渡期姿态逐帧变化，不能被其他 Animator 共享槽位）
    [[nodiscard]] bool blending() const noexcept { return fade_elapsed_ < fade_duration_; }

private:
    void sampleClip(const AnimationClip* clip, float time, Pose& out) const;

    Pose pose_;
    Pose previous_pose_;
    std::size_t bone_count_ = 0;

    const AnimationClip* current_ = nullptr;
    float time_ = 0.0f;

    const AnimationClip* previous_ = nullptr;
    float previous_time_ = 0.0f;
    float fade_duration_ = 0.0f;
    float fade_elapsed_ = 0.0f;
};

} // namespace ow::anim
