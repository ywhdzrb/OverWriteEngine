// 2D 精灵帧序列采样实现。

#include "ow/gfx/sprite_animation.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace ow::gfx {

SpriteAnimation::SpriteAnimation(std::vector<SpriteFrame> frames, bool loop)
    : frames_(std::move(frames)), loop_(loop) {
    if (frames_.empty()) {
        throw std::invalid_argument("SpriteAnimation 至少需要 1 帧");
    }
    starts_.reserve(frames_.size());
    float cursor = 0.0f;
    for (const SpriteFrame& frame : frames_) {
        if (!std::isfinite(frame.duration_) || frame.duration_ <= 0.0f) {
            throw std::invalid_argument("SpriteFrame 时长必须是有限正数");
        }
        starts_.push_back(cursor);
        cursor += frame.duration_;
    }
    duration_ = cursor;
}

std::size_t SpriteAnimation::frameIndex(float seconds) const noexcept {
    if (seconds <= 0.0f || starts_.empty()) {
        return 0;
    }
    float time = seconds;
    if (loop_) {
        time = std::fmod(time, duration_);
        if (time < 0.0f) {
            time += duration_;
        }
    } else {
        time = std::min(time, duration_);
    }
    // 找到最后一个 start <= time（starts_ 已排序）
    const auto it = std::upper_bound(starts_.begin(), starts_.end(), time);
    if (it == starts_.begin()) {
        return 0;
    }
    const std::size_t index =
        static_cast<std::size_t>(std::distance(starts_.begin(), it) - 1);
    return std::min(index, frames_.size() - 1);
}

const SpriteFrame& SpriteAnimation::frame(float seconds) const noexcept {
    return frames_[frameIndex(seconds)];
}

const glm::vec4& SpriteAnimation::uv(float seconds) const noexcept {
    return frames_[frameIndex(seconds)].uv_;
}

} // namespace ow::gfx
