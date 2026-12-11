// 形态键权重剪辑：glTF weights 动画的采样数据。
// 每个剪辑对应一个节点/网格的 target 权重序列，与骨骼 AnimationClip 分开。

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace ow::anim {

enum class MorphInterpolation { Linear, Step };

class MorphClip {
public:
    MorphClip() = default;
    // times 严格递增；weights 每个关键帧 target_count 个权重；非有限值/尺寸不符抛异常
    MorphClip(std::string name, float duration, bool loop, std::uint32_t target_count,
              std::vector<float> times, std::vector<std::vector<float>> weights,
              MorphInterpolation interpolation = MorphInterpolation::Linear);

    // 采样到 out（至少 target_count 个元素）；循环取模、非循环夹紧
    void sample(float time, std::span<float> out) const;

    [[nodiscard]] const std::string& name() const noexcept { return name_; }
    [[nodiscard]] float duration() const noexcept { return duration_; }
    [[nodiscard]] bool loop() const noexcept { return loop_; }
    [[nodiscard]] std::uint32_t targetCount() const noexcept { return target_count_; }
    [[nodiscard]] std::size_t keyCount() const noexcept { return times_.size(); }

private:
    std::string name_;
    float duration_ = 0.0f;
    bool loop_ = true;
    std::uint32_t target_count_ = 0;
    std::vector<float> times_;
    std::vector<std::vector<float>> weights_;
    MorphInterpolation interpolation_ = MorphInterpolation::Linear;
};

} // namespace ow::anim
