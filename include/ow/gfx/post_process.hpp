// 后处理链：亮部提取 → 双向模糊 Bloom → ACES 色调映射 + 暗角。
// 约束：
//   - prepare 在场景离屏 pass 结束后、交换链 pass 开启前调用（内部有自己的离屏 pass）
//   - composite 必须在已开启的交换链 pass 内调用
//   - 场景颜色目标应与交换链同格式；示例使用 1x 采样（MSAA 与离屏目标组合见 RHI 约束）

#pragma once

#include <memory>
#include <string_view>

#include <glm/glm.hpp>

#include "ow/rhi/rhi.hpp"

namespace ow::gfx {

class PostProcess {
public:
    // bloom_threshold：线性空间亮部阈值（HDR 场景可设高些）；bloom_strength：合成权重
    PostProcess(rhi::Device& device, std::string_view shader_dir, rhi::Extent2D extent,
                float bloom_threshold = 0.85f, float bloom_strength = 0.45f);
    ~PostProcess();
    PostProcess(const PostProcess&) = delete;
    PostProcess& operator=(const PostProcess&) = delete;
    PostProcess(PostProcess&&) = delete;
    PostProcess& operator=(PostProcess&&) = delete;

    // 尺寸变化时重建 Bloom 目标
    void resize(const rhi::Extent2D& extent);

    // Bloom 链（bright + blur H/V），在离屏场景 pass 之后调用
    void prepare(rhi::CommandList& commands, rhi::Texture& scene_color);
    // 最终合成到当前交换链 pass
    void composite(rhi::CommandList& commands, rhi::Texture& scene_color);

    // 曝光（单位：档 / stops；0 = 不调整）
    void setExposure(float stops) noexcept { exposure_ = stops; }
    [[nodiscard]] float exposure() const noexcept { return exposure_; }

    // 白平衡：直接给 RGB 增益（1,1,1 = 不调整）
    void setWhiteBalance(const glm::vec3& gains) noexcept { white_balance_ = gains; }
    [[nodiscard]] const glm::vec3& whiteBalance() const noexcept { return white_balance_; }
    // 按色温设置白平衡（开尔文）；内部换算成 RGB 增益
    void setWhiteBalanceTemperature(float kelvin);

    void setBloomStrength(float strength) noexcept { bloom_strength_ = strength; }
    [[nodiscard]] float bloomStrength() const noexcept { return bloom_strength_; }

    [[nodiscard]] rhi::Extent2D extent() const noexcept {
        return extent_;
    }

private:
    void createTargets();
    void createPipelines(std::string_view shader_dir);

    rhi::Device& device_;
    rhi::Extent2D extent_{};
    float bloom_threshold_ = 0.85f;
    float bloom_strength_ = 0.45f;
    float exposure_ = 0.0f;
    glm::vec3 white_balance_{1.0f, 1.0f, 1.0f};
    std::unique_ptr<rhi::RenderTarget> bloom_a_;
    std::unique_ptr<rhi::RenderTarget> bloom_b_;
    std::unique_ptr<rhi::Pipeline> bright_pipeline_;
    std::unique_ptr<rhi::Pipeline> blur_pipeline_;
    std::unique_ptr<rhi::Pipeline> composite_pipeline_;
};

} // namespace ow::gfx
