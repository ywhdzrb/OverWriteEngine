// 形态键通道辅助实现。

#include "morph_weights.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <unordered_map>

namespace ow::gfx::detail {

void buildMorphChannels(std::span<const MorphTarget> targets,
                        std::vector<std::vector<std::uint32_t>>& channels) {
    channels.clear();
    std::unordered_map<int, std::size_t> grouped;
    for (std::size_t i = 0; i < targets.size(); ++i) {
        const MorphTarget& target = targets[i];
        if (!std::isfinite(target.target_weight_)) {
            throw std::runtime_error("形态键 target_weight 必须是有限值");
        }
        if (target.channel_ < 0) {
            // 独立目标：自成一通道
            channels.push_back({static_cast<std::uint32_t>(i)});
            continue;
        }
        const auto it = grouped.find(target.channel_);
        if (it == grouped.end()) {
            grouped.emplace(target.channel_, channels.size());
            channels.push_back({static_cast<std::uint32_t>(i)});
        } else {
            channels[it->second].push_back(static_cast<std::uint32_t>(i));
        }
    }
    // 通道内按权重轴排序，插值依赖顺序
    for (std::vector<std::uint32_t>& channel : channels) {
        std::stable_sort(channel.begin(), channel.end(),
                         [&](std::uint32_t left, std::uint32_t right) {
                             return targets[left].target_weight_ <
                                    targets[right].target_weight_;
                         });
    }
}

void computeMorphChannelWeights(std::span<const MorphTarget> targets,
                                const std::vector<std::vector<std::uint32_t>>& channels,
                                std::span<const float> channel_weights,
                                std::span<float> effective) {
    std::fill(effective.begin(), effective.end(), 0.0f);
    for (std::size_t channel_index = 0; channel_index < channels.size();
         ++channel_index) {
        const std::vector<std::uint32_t>& channel = channels[channel_index];
        if (channel.empty()) {
            continue;
        }
        const float weight =
            channel_index < channel_weights.size() ? channel_weights[channel_index] : 0.0f;
        if (!std::isfinite(weight)) {
            throw std::runtime_error("形态键通道权重必须是有限值");
        }
        if (channel.size() == 1) {
            // 单形状通道：按 target_weight 归一化（常见 Blender shape key 为 1）
            const MorphTarget& target = targets[channel.front()];
            const float scale = target.target_weight_ > 1e-6f ? target.target_weight_ : 1.0f;
            effective[channel.front()] = weight / scale;
            continue;
        }
        const MorphTarget& first = targets[channel.front()];
        const MorphTarget& last = targets[channel.back()];
        if (weight <= first.target_weight_) {
            // 低于权重轴：第一个形状按比例淡入（ufbx 的 zero keyframe 语义）
            const float scale = first.target_weight_ > 1e-6f ? first.target_weight_ : 1.0f;
            effective[channel.front()] = std::clamp(weight / scale, 0.0f, 1.0f);
            continue;
        }
        if (weight >= last.target_weight_) {
            effective[channel.back()] = 1.0f;
            continue;
        }
        for (std::size_t i = 0; i + 1 < channel.size(); ++i) {
            const float lower = targets[channel[i]].target_weight_;
            const float upper = targets[channel[i + 1]].target_weight_;
            if (weight < lower || weight > upper) {
                continue;
            }
            const float span = upper - lower;
            const float t = span > 1e-6f ? (weight - lower) / span : 0.0f;
            effective[channel[i]] = 1.0f - t;
            effective[channel[i + 1]] = t;
            break;
        }
    }
}

} // namespace ow::gfx::detail
