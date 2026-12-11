// 形态键权重剪辑采样实现。

#include "ow/anim/morph_clip.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace ow::anim {

MorphClip::MorphClip(std::string name, float duration, bool loop,
                     std::uint32_t target_count, std::vector<float> times,
                     std::vector<std::vector<float>> weights,
                     MorphInterpolation interpolation)
    : name_(std::move(name)),
      duration_(duration),
      loop_(loop),
      target_count_(target_count),
      times_(std::move(times)),
      weights_(std::move(weights)),
      interpolation_(interpolation) {
    if (times_.empty() || weights_.size() != times_.size() || target_count_ == 0) {
        throw std::invalid_argument("形态键剪辑缺少关键帧或目标");
    }
    for (std::size_t i = 0; i < times_.size(); ++i) {
        if (!std::isfinite(times_[i]) || (i > 0 && times_[i] <= times_[i - 1])) {
            throw std::invalid_argument("形态键剪辑时间轴必须严格递增");
        }
        if (weights_[i].size() != target_count_) {
            throw std::invalid_argument("形态键剪辑权重数量与目标数不一致");
        }
        for (float weight : weights_[i]) {
            if (!std::isfinite(weight)) {
                throw std::invalid_argument("形态键权重必须是有限值");
            }
        }
    }
    if (!std::isfinite(duration_) || duration_ < times_.back()) {
        duration_ = times_.back();
    }
}

void MorphClip::sample(float time, std::span<float> out) const {
    if (out.empty() || times_.empty()) {
        return;
    }
    float t = time;
    if (loop_ && duration_ > 0.0f) {
        t = std::fmod(t, duration_);
        if (t < 0.0f) {
            t += duration_;
        }
    } else {
        t = std::clamp(t, 0.0f, duration_);
    }
    auto it = std::upper_bound(times_.begin(), times_.end(), t);
    std::size_t index = it == times_.begin()
                            ? 0
                            : static_cast<std::size_t>(
                                  std::distance(times_.begin(), it) - 1);
    const std::size_t count = std::min<std::size_t>(out.size(), target_count_);
    if (interpolation_ == MorphInterpolation::Step || index + 1 >= times_.size()) {
        std::copy_n(weights_[index].begin(), count, out.begin());
        return;
    }
    const float span = times_[index + 1] - times_[index];
    float alpha = span > 1e-8f ? (t - times_[index]) / span : 0.0f;
    alpha = std::clamp(alpha, 0.0f, 1.0f);
    for (std::size_t i = 0; i < count; ++i) {
        out[i] = weights_[index][i] * (1.0f - alpha) + weights_[index + 1][i] * alpha;
    }
}

} // namespace ow::anim
