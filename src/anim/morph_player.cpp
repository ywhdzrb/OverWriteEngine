// 形态键权重播放器实现。

#include "ow/anim/morph_player.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace ow::anim {

void MorphPlayer::play(const MorphClip* clip, bool restart) {
    if (clip == nullptr || clip->targetCount() == 0) {
        throw std::invalid_argument("形态键播放器需要非空剪辑");
    }
    clip_ = clip;
    if (restart) {
        time_ = 0.0f;
    }
    playing_ = true;
}

void MorphPlayer::stop() noexcept {
    clip_ = nullptr;
    time_ = 0.0f;
    playing_ = false;
}

void MorphPlayer::update(float delta_seconds) noexcept {
    if (!playing_ || clip_ == nullptr || delta_seconds <= 0.0f) {
        return;
    }
    if (!std::isfinite(delta_seconds)) {
        return;
    }
    time_ += delta_seconds;
    const float duration = clip_->duration();
    if (clip_->loop()) {
        if (duration > 0.0f) {
            time_ = std::fmod(time_, duration);
        }
    } else if (time_ >= duration) {
        time_ = duration;
        playing_ = false;
    }
}

void MorphPlayer::seek(float time) noexcept {
    if (clip_ == nullptr) {
        return;
    }
    if (clip_->loop()) {
        time_ = time;
    } else {
        time_ = std::clamp(time, 0.0f, clip_->duration());
    }
}

void MorphPlayer::sampleInto(std::span<float> out) const {
    std::fill(out.begin(), out.end(), 0.0f);
    if (clip_ == nullptr || out.empty()) {
        return;
    }
    clip_->sample(time_, out);
}

} // namespace ow::anim
