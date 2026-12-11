// 2D 精灵帧序列采样：循环取模或单次夹紧，输出图集 UV。
// 纯 CPU、不可变；不依赖 GPU，可在动画/渲染线程之外采样。

#pragma once

#include <glm/glm.hpp>

#include <cstddef>
#include <vector>

namespace ow::gfx {

struct SpriteFrame {
    glm::vec4 uv_{0.0f, 0.0f, 1.0f, 1.0f};  // u0/v0/u1/v1
    float duration_ = 0.1f;                  // 秒，必须 > 0
};

class SpriteAnimation {
public:
    // frames 不能为空，每帧时长必须有限且 > 0
    explicit SpriteAnimation(std::vector<SpriteFrame> frames, bool loop = true);

    // 按时间采样帧索引：负时间按 0；循环取模，单次夹紧到末帧
    [[nodiscard]] std::size_t frameIndex(float seconds) const noexcept;
    [[nodiscard]] const glm::vec4& uv(float seconds) const noexcept;
    [[nodiscard]] const SpriteFrame& frame(float seconds) const noexcept;

    [[nodiscard]] float duration() const noexcept { return duration_; }
    [[nodiscard]] std::size_t frameCount() const noexcept { return frames_.size(); }
    [[nodiscard]] bool loop() const noexcept { return loop_; }

private:
    std::vector<SpriteFrame> frames_;
    std::vector<float> starts_;  // 每帧起始秒数，递增
    float duration_ = 0.0f;
    bool loop_ = true;
};

} // namespace ow::gfx
