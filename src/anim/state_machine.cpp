// 动画状态机实现：状态时间推进、触发器转移、淡化混合、事件收集、遮罩叠加。

#include "ow/anim/state_machine.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "ow/log.hpp"

namespace ow::anim {

PoseMask::PoseMask(std::size_t bone_count, float weight) {
    resize(bone_count, weight);
}

void PoseMask::resize(std::size_t bone_count, float weight) {
    weights_.assign(bone_count, weight);
}

void PoseMask::set(std::size_t bone, float weight) {
    if (bone >= weights_.size()) {
        weights_.resize(bone + 1, 0.0f);
    }
    weights_[bone] = std::clamp(weight, 0.0f, 1.0f);
}

float PoseMask::weight(std::size_t bone) const noexcept {
    return bone < weights_.size() ? weights_[bone] : 0.0f;
}

std::size_t PoseMask::boneCount() const noexcept {
    return weights_.size();
}

void applyMaskedOverlay(const Pose& base, const Pose& overlay, const PoseMask& mask,
                        float weight, Pose& out) {
    const float global_weight = std::clamp(weight, 0.0f, 1.0f);
    const std::size_t count = std::max(base.boneCount(), overlay.boneCount());
    out.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        const float blend = mask.weight(i) * global_weight;
        const bool in_base = i < base.boneCount();
        const bool in_overlay = i < overlay.boneCount();
        const glm::vec3 base_t = in_base ? base.translation(i) : glm::vec3(0.0f);
        const glm::vec3 overlay_t = in_overlay ? overlay.translation(i) : glm::vec3(0.0f);
        const glm::quat base_r = in_base ? base.rotation(i) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        glm::quat overlay_r =
            in_overlay ? overlay.rotation(i) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        const glm::vec3 base_s = in_base ? base.scale(i) : glm::vec3(1.0f);
        const glm::vec3 overlay_s = in_overlay ? overlay.scale(i) : glm::vec3(1.0f);
        if (glm::dot(base_r, overlay_r) < 0.0f) {
            overlay_r = -overlay_r;
        }
        out.translation(i) = glm::mix(base_t, overlay_t, blend);
        out.rotation(i) = glm::normalize(glm::slerp(base_r, overlay_r, blend));
        out.scale(i) = glm::mix(base_s, overlay_s, blend);
    }
}

std::size_t StateMachine::addState(StateDesc state) {
    states_.push_back(std::move(state));
    state_times_.push_back(0.0f);
    state_events_.emplace_back();
    return states_.size() - 1;
}

void StateMachine::addTransition(TransitionDesc transition) {
    transitions_.push_back(std::move(transition));
}

void StateMachine::addEvent(std::size_t state, ClipEvent event) {
    if (state < state_events_.size()) {
        state_events_[state].push_back(std::move(event));
    }
}

void StateMachine::setInitialState(std::size_t state) {
    if (state < states_.size()) {
        current_ = state;
        previous_ = kAnyState;
        fade_elapsed_ = 0.0f;
        fade_duration_ = 0.0f;
        state_times_[state] = 0.0f;
    }
}

void StateMachine::setFloat(std::string_view name, float value) {
    if (!name.empty()) {
        float_params_[std::string(name)] = value;
    }
}

void StateMachine::setBool(std::string_view name, bool value) {
    if (!name.empty()) {
        bool_params_[std::string(name)] = value;
    }
}

float StateMachine::floatParam(std::string_view name) const {
    const auto it = float_params_.find(std::string(name));
    return it != float_params_.end() ? it->second : 0.0f;
}

bool StateMachine::boolParam(std::string_view name) const {
    const auto it = bool_params_.find(std::string(name));
    return it != bool_params_.end() ? it->second : false;
}

bool StateMachine::conditionsMet(const TransitionDesc& transition) const {
    if (!transition.trigger_.empty() && !triggers_.contains(transition.trigger_)) {
        return false;
    }
    if (!transition.float_param_.empty()) {
        const auto it = float_params_.find(transition.float_param_);
        if (it == float_params_.end()) {
            return false;
        }
        const float value = it->second;
        switch (transition.float_op_) {
            case CompareOp::Less:
                if (!(value < transition.float_threshold_)) {
                    return false;
                }
                break;
            case CompareOp::LessEqual:
                if (!(value <= transition.float_threshold_)) {
                    return false;
                }
                break;
            case CompareOp::Greater:
                if (!(value > transition.float_threshold_)) {
                    return false;
                }
                break;
            case CompareOp::GreaterEqual:
                if (!(value >= transition.float_threshold_)) {
                    return false;
                }
                break;
        }
    }
    if (!transition.bool_param_.empty()) {
        const auto it = bool_params_.find(transition.bool_param_);
        if (it == bool_params_.end() || it->second != transition.bool_value_) {
            return false;
        }
    }
    return true;
}

void StateMachine::setTrigger(std::string_view name) {
    if (!name.empty()) {
        triggers_.emplace(name);
    }
}

void StateMachine::update(float dt) {
    events_.clear();
    if (states_.empty()) {
        return;
    }
    const float step = (dt > 0.0f && std::isfinite(dt)) ? dt : 0.0f;

    // 1. 推进当前状态时间并检测事件
    if (current_ < states_.size()) {
        const StateDesc& current = states_[current_];
        const float old_time = state_times_[current_];
        const float speed = std::isfinite(current.speed_) ? current.speed_ : 1.0f;
        state_times_[current_] += step * speed;
        if (current.clip_ != nullptr) {
            checkEvents(current_, old_time, state_times_[current_]);
        }
    }

    // 2. 转移检查（按添加顺序）
    if (current_ < states_.size()) {
        for (const TransitionDesc& transition : transitions_) {
            if (transition.from_ != kAnyState && transition.from_ != current_) {
                continue;
            }
            if (transition.to_ >= states_.size()) {
                continue;
            }
            if (transition.trigger_.empty() && transition.float_param_.empty() &&
                transition.bool_param_.empty()) {
                // 无条件转移：立即触发（目标成为当前后不会再匹配同一条）
                startTransition(transition);
                break;
            }
            if (conditionsMet(transition)) {
                if (!transition.trigger_.empty()) {
                    triggers_.erase(transition.trigger_);
                }
                startTransition(transition);
                break;
            }
        }
    }

    // 3. 淡化推进
    const bool fading = previous_ != kAnyState && fade_elapsed_ < fade_duration_;
    if (fading) {
        fade_elapsed_ += step;
        // 旧状态时间继续推进（动画连续），事件不重复触发
        if (previous_ < states_.size()) {
            const StateDesc& previous = states_[previous_];
            const float speed = std::isfinite(previous.speed_) ? previous.speed_ : 1.0f;
            state_times_[previous_] += step * speed;
        }
    }

    // 4. 采样与混合
    if (current_ < states_.size()) {
        const StateDesc& current = states_[current_];
        if (current.clip_ != nullptr) {
            current.clip_->sample(state_times_[current_], pose_);
        } else {
            pose_.reset();
        }
    }
    if (fading && previous_ < states_.size()) {
        const StateDesc& previous = states_[previous_];
        if (previous.clip_ != nullptr) {
            previous.clip_->sample(state_times_[previous_], previous_pose_);
        } else {
            previous_pose_.reset();
        }
        const float alpha = fade_duration_ > 0.0f
                                ? std::clamp(fade_elapsed_ / fade_duration_, 0.0f, 1.0f)
                                : 1.0f;
        blendPoses(previous_pose_, pose_, alpha, pose_);
    }
    if (previous_ != kAnyState && fade_elapsed_ >= fade_duration_) {
        previous_ = kAnyState;
        fade_duration_ = 0.0f;
        fade_elapsed_ = 0.0f;
    }
}

const Pose& StateMachine::pose() const noexcept {
    return pose_;
}

std::size_t StateMachine::currentState() const noexcept {
    return current_;
}

float StateMachine::currentStateTime() const noexcept {
    return current_ < state_times_.size() ? state_times_[current_] : 0.0f;
}

std::size_t StateMachine::stateCount() const noexcept {
    return states_.size();
}

std::span<const std::string> StateMachine::events() const noexcept {
    return events_;
}

bool StateMachine::finished() const noexcept {
    if (current_ >= states_.size()) {
        return true;
    }
    const StateDesc& current = states_[current_];
    if (current.clip_ == nullptr) {
        return false;
    }
    return !current.clip_->loop() && current.clip_->duration() > 0.0f &&
           state_times_[current_] >= current.clip_->duration();
}

void StateMachine::checkEvents(std::size_t state, float old_time, float new_time) {
    if (state >= state_events_.size() || state_events_[state].empty()) {
        return;
    }
    const StateDesc& desc = states_[state];
    if (desc.clip_ == nullptr) {
        return;
    }
    const float duration = desc.clip_->duration();
    if (!(duration > 0.0f)) {
        return;
    }
    const float span = new_time - old_time;
    if (span <= 0.0f) {
        return;
    }
    if (desc.clip_->loop()) {
        // 跨多圈：所有事件至少触发一次
        if (span >= duration) {
            for (const ClipEvent& event : state_events_[state]) {
                events_.push_back(event.name_);
            }
            return;
        }
        const float t0 = old_time - std::floor(old_time / duration) * duration;
        const float t1 = t0 + span;  // 可能超过 duration，表示回绕
        for (const ClipEvent& event : state_events_[state]) {
            const bool hit = t1 <= duration
                                 ? (event.time_ > t0 && event.time_ <= t1)
                                 : (event.time_ > t0 || event.time_ <= t1 - duration);
            if (hit) {
                events_.push_back(event.name_);
            }
        }
    } else {
        const float clamped_old = std::min(old_time, duration);
        const float clamped_new = std::min(new_time, duration);
        for (const ClipEvent& event : state_events_[state]) {
            if (event.time_ > clamped_old && event.time_ <= clamped_new) {
                events_.push_back(event.name_);
            }
        }
    }
}

void StateMachine::startTransition(const TransitionDesc& transition) {
    if (transition.to_ >= states_.size()) {
        return;
    }
    previous_ = current_;
    current_ = transition.to_;
    state_times_[current_] = 0.0f;
    fade_elapsed_ = 0.0f;
    fade_duration_ = std::max(transition.fade_seconds_, 0.0f);
    if (fade_duration_ <= 0.0f) {
        previous_ = kAnyState;
    } else if (previous_ == current_) {
        // 自转移：直接重播，不进入淡化
        previous_ = kAnyState;
        fade_duration_ = 0.0f;
    }
}

} // namespace ow::anim
