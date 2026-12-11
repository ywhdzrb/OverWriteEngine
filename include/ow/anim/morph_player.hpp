// 形态键权重播放器：剪辑时间推进与采样，不拥有剪辑。
// 用途：把 glTF weights 动画（MorphClip）绑定到网格的形态键权重，
//       减少每帧手写时间累计与循环/结束处理。
// 线程安全：主线程。

#pragma once

#include <cstdint>
#include <span>

#include "ow/anim/morph_clip.hpp"

namespace ow::anim {

class MorphPlayer {
public:
    MorphPlayer() = default;

    // 开始播放；clip 必须比播放器活得久。restart=false 保留当前时间
    //（用于循环剪辑续播）。空剪辑/零目标抛 std::invalid_argument。
    void play(const MorphClip* clip, bool restart = true);

    // 停止并清空剪辑；sampleInto 之后输出 0
    void stop() noexcept;

    // 推进时间：循环剪辑取模；非循环到达 duration 后停止（保留末帧时间）
    void update(float delta_seconds) noexcept;

    // 跳到指定时间；循环剪辑在采样时取模，非循环夹到 [0, duration]
    void seek(float time) noexcept;

    [[nodiscard]] bool playing() const noexcept { return playing_; }
    [[nodiscard]] float time() const noexcept { return time_; }
    [[nodiscard]] const MorphClip* clip() const noexcept { return clip_; }
    [[nodiscard]] std::uint32_t targetCount() const noexcept {
        return clip_ != nullptr ? clip_->targetCount() : 0;
    }

    // 把当前权重采样到 out（至少 targetCount() 个元素）；无剪辑时清零
    void sampleInto(std::span<float> out) const;

private:
    const MorphClip* clip_ = nullptr;
    float time_ = 0.0f;
    bool playing_ = false;
};

} // namespace ow::anim
