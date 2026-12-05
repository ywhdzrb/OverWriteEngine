// 动画剪辑实现：二分查找采样、循环取模与边界夹紧。

#include "ow/anim/clip.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace ow::anim {

namespace {

// 在递增时间轴上定位插值区间：返回区间起点索引（time 落在 [times[i], times[i+1]]）
std::size_t findSpan(const std::vector<float>& times, float time) noexcept {
    // first > time 的位置，减一即左端点；time 已保证在首尾之间
    const auto it = std::upper_bound(times.begin(), times.end(), time);
    const std::size_t index = static_cast<std::size_t>(it - times.begin());
    return index == 0 ? 0 : index - 1;
}

} // namespace

glm::vec3 sampleVector(const VectorChannel& channel, float time) {
    if (channel.times_.empty() || channel.values_.size() != channel.times_.size()) {
        return glm::vec3(0.0f);
    }
    if (channel.times_.size() == 1 || time <= channel.times_.front()) {
        return channel.values_.front();
    }
    if (time >= channel.times_.back()) {
        return channel.values_.back();
    }
    const std::size_t i = findSpan(channel.times_, time);
    const float t0 = channel.times_[i];
    const float t1 = channel.times_[i + 1];
    const float u = t1 > t0 ? (time - t0) / (t1 - t0) : 0.0f;
    return glm::mix(channel.values_[i], channel.values_[i + 1], u);
}

glm::quat sampleQuaternion(const QuaternionChannel& channel, float time) {
    if (channel.times_.empty() || channel.values_.size() != channel.times_.size()) {
        return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    }
    if (channel.times_.size() == 1 || time <= channel.times_.front()) {
        return glm::normalize(channel.values_.front());
    }
    if (time >= channel.times_.back()) {
        return glm::normalize(channel.values_.back());
    }
    const std::size_t i = findSpan(channel.times_, time);
    const float t0 = channel.times_[i];
    const float t1 = channel.times_[i + 1];
    const float u = t1 > t0 ? (time - t0) / (t1 - t0) : 0.0f;
    glm::quat b = channel.values_[i + 1];
    const glm::quat a = channel.values_[i];
    if (glm::dot(a, b) < 0.0f) {
        b = -b;
    }
    return glm::normalize(glm::slerp(a, b, u));
}

AnimationClip::AnimationClip(std::string name, float duration,
                             std::vector<BoneChannels> channels, bool loop)
    : name_(std::move(name)), duration_(duration), channels_(std::move(channels)), loop_(loop) {}

void AnimationClip::sample(float time, Pose& pose) const {
    const std::size_t count = channels_.size();
    if (pose.boneCount() != count) {
        pose.resize(count);
    }
    pose.reset();

    float t = time;
    if (duration_ > 0.0f) {
        if (loop_) {
            t = std::fmod(time, duration_);
            if (t < 0.0f) {
                t += duration_;
            }
        } else {
            t = std::clamp(time, 0.0f, duration_);
        }
    } else {
        t = 0.0f;
    }

    for (std::size_t i = 0; i < count; ++i) {
        const BoneChannels& channel = channels_[i];
        if (channel.translation_) {
            pose.translation(i) = sampleVector(*channel.translation_, t);
        }
        if (channel.rotation_) {
            pose.rotation(i) = sampleQuaternion(*channel.rotation_, t);
        }
        if (channel.scale_) {
            pose.scale(i) = sampleVector(*channel.scale_, t);
        }
    }
}

bool AnimationClip::valid() const noexcept {
    if (!std::isfinite(duration_) || duration_ < 0.0f) {
        return false;
    }
    const auto valid_times = [](const std::vector<float>& times) {
        if (times.empty()) {
            return false;
        }
        if (!std::isfinite(times.front()) || !std::isfinite(times.back())) {
            return false;
        }
        for (std::size_t i = 1; i < times.size(); ++i) {
            if (!(times[i] > times[i - 1])) {
                return false;
            }
        }
        return true;
    };
    for (const BoneChannels& channel : channels_) {
        if (channel.translation_ &&
            (channel.translation_->times_.size() != channel.translation_->values_.size() ||
             !valid_times(channel.translation_->times_))) {
            return false;
        }
        if (channel.rotation_ &&
            (channel.rotation_->times_.size() != channel.rotation_->values_.size() ||
             !valid_times(channel.rotation_->times_))) {
            return false;
        }
        if (channel.scale_ &&
            (channel.scale_->times_.size() != channel.scale_->values_.size() ||
             !valid_times(channel.scale_->times_))) {
            return false;
        }
    }
    return true;
}

const std::string& AnimationClip::name() const noexcept {
    return name_;
}

float AnimationClip::duration() const noexcept {
    return duration_;
}

bool AnimationClip::loop() const noexcept {
    return loop_;
}

std::size_t AnimationClip::channelCount() const noexcept {
    return channels_.size();
}

const BoneChannels& AnimationClip::channels(std::size_t index) const {
    return channels_.at(index);
}

} // namespace ow::anim
