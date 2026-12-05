// 动画剪辑：关键帧通道、采样、循环/夹紧语义。
// 职责：存储每骨骼 TRS 关键帧，提供按时间采样到 Pose。
// 约定：
//   - 通道时间轴严格递增（valid() 校验）；采样用二分查找 + 线性插值
//   - 通道缺省时输出单位值（平移 0 / 旋转单位四元数 / 缩放 1）
//   - 循环剪辑采样时对时间取模；非循环剪辑在首尾夹紧
//   - 采样不分配内存（Pose 尺寸不符时由调用方先 resize；sample 内部做防御性 resize）
// 线程安全：只读采样可多线程并发（Pose 每线程独立）。

#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "ow/anim/skeleton.hpp"

namespace ow::anim {

struct VectorChannel {
    std::vector<float> times_;
    std::vector<glm::vec3> values_;
};

struct QuaternionChannel {
    std::vector<float> times_;
    std::vector<glm::quat> values_;
};

struct BoneChannels {
    std::optional<VectorChannel> translation_;
    std::optional<QuaternionChannel> rotation_;
    std::optional<VectorChannel> scale_;
};

class AnimationClip {
public:
    AnimationClip() = default;
    AnimationClip(std::string name, float duration, std::vector<BoneChannels> channels, bool loop = true);

    // 采样到 pose：pose 尺寸自动调整为通道数；缺失通道保持单位值
    void sample(float time, Pose& pose) const;

    [[nodiscard]] bool valid() const noexcept;  // 时间轴递增、通道尺寸一致
    [[nodiscard]] const std::string& name() const noexcept;
    [[nodiscard]] float duration() const noexcept;
    [[nodiscard]] bool loop() const noexcept;
    [[nodiscard]] std::size_t channelCount() const noexcept;
    [[nodiscard]] const BoneChannels& channels(std::size_t index) const;

private:
    std::string name_;
    float duration_ = 0.0f;
    std::vector<BoneChannels> channels_;
    bool loop_ = true;
};

// 通道采样工具（供测试与导入器复用）
[[nodiscard]] glm::vec3 sampleVector(const VectorChannel& channel, float time);
[[nodiscard]] glm::quat sampleQuaternion(const QuaternionChannel& channel, float time);

} // namespace ow::anim
