// 后处理链：亮部提取 → 双向模糊 Bloom → ACES 色调映射 + 暗角。
// 约束：
//   - prepare 在场景离屏 pass 结束后、交换链 pass 开启前调用（内部有自己的离屏 pass）
//   - composite 必须在已开启的交换链 pass 内调用
//   - 场景颜色目标应与交换链同格式；示例使用 1x 采样（MSAA 与离屏目标组合见 RHI 约束）

#pragma once

#include <algorithm>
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
    // 合成到离屏 LDR 目标（截图/录像/photo mode）。target 使用 Rgba8Srgb，
    // 与 composite 走同一套调色，但写入内部目标而不是交换链。
    void compositeTo(rhi::CommandList& commands, rhi::Texture& scene_color,
                     rhi::RenderTarget& target);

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

    // 调色（ACES 之后、暗角之前）：1 = 不调整。二次元画面常把饱和度抬到 1.1~1.3。
    void setSaturation(float value) noexcept { saturation_ = std::max(value, 0.0f); }
    [[nodiscard]] float saturation() const noexcept { return saturation_; }
    // 对比度围绕 0.5 拉伸：1 = 不调整
    void setContrast(float value) noexcept { contrast_ = std::max(value, 0.0f); }
    [[nodiscard]] float contrast() const noexcept { return contrast_; }
    // 暗部染色：tint 为乘性颜色（线性，1,1,1 = 不变），strength 为混合权重
    void setShadowTint(const glm::vec3& tint, float strength) noexcept {
        shadow_tint_ = tint;
        shadow_tint_strength_ = std::clamp(strength, 0.0f, 1.0f);
    }
    [[nodiscard]] const glm::vec3& shadowTint() const noexcept { return shadow_tint_; }
    // lift/gain：输出 = 颜色 * gain + lift（均为 ACES 后的 [0,1] 空间）
    void setLiftGain(float lift, float gain) noexcept {
        lift_ = lift;
        gain_ = gain;
    }
    // 暗角强度（0 = 关闭；默认 0.8 与旧版一致）
    void setVignette(float value) noexcept { vignette_ = std::clamp(value, 0.0f, 2.0f); }
    [[nodiscard]] float vignette() const noexcept { return vignette_; }
    // 胶片颗粒强度（0..0.2）；时间用于让颗粒每帧变化
    void setGrain(float amount) noexcept { grain_ = std::max(amount, 0.0f); }
    void setGradeTime(float seconds) noexcept { grade_time_ = seconds; }

    // Tonemap：Uchimura/GT 曲线 + 保色相路径混合。k 越大越保色相（0..1，默认 0.35）。
    // k = 0 为逐通道曲线（高对比、但明显偏色），1 = 纯亮度保色相（最平）。
    void setTonemapHueSafe(float k) noexcept { tonemap_hue_safe_ = std::clamp(k, 0.0f, 1.0f); }
    [[nodiscard]] float tonemapHueSafe() const noexcept { return tonemap_hue_safe_; }
    // tonemap 前的调色（线性空间、pivot = 0.18）：对比系数与饱和度，1 = 不调整
    void setPreGrade(float contrast, float saturation) noexcept {
        pre_contrast_ = std::max(contrast, 0.0f);
        pre_saturation_ = std::max(saturation, 0.0f);
    }
    // 高光染色（tonemap 之后乘性）：暖色高光是二次元画面的常见处理
    void setHighlightTint(const glm::vec3& tint, float strength) noexcept {
        highlight_tint_ = tint;
        highlight_tint_strength_ = std::clamp(strength, 0.0f, 1.0f);
    }
    // 径向色差强度（0 = 关闭；二次元通常 0.0005~0.001）
    void setChromaticAberration(float strength) noexcept {
        chromatic_aberration_ = std::max(strength, 0.0f);
    }
    // 8 bit 输出前的抖动幅度（默认 1/255，用于打散天空色带；0 = 关闭）
    void setDither(float amount) noexcept { dither_ = std::max(amount, 0.0f); }

    [[nodiscard]] rhi::Extent2D extent() const noexcept {
        return extent_;
    }

private:
    void createTargets();
    void createPipelines(std::string_view shader_dir);
    // 上传合成阶段的调色推送常量（64 字节，composite/compositeTo 共用）
    void pushCompositeConstants(rhi::CommandList& commands) const;

    rhi::Device& device_;
    rhi::Extent2D extent_{};
    float bloom_threshold_ = 0.85f;
    float bloom_strength_ = 0.45f;
    float exposure_ = 0.0f;
    glm::vec3 white_balance_{1.0f, 1.0f, 1.0f};
    float saturation_ = 1.0f;
    float contrast_ = 1.0f;
    float vignette_ = 0.8f;
    glm::vec3 shadow_tint_{1.0f};
    float shadow_tint_strength_ = 0.0f;
    float lift_ = 0.0f;
    float gain_ = 1.0f;
    float grain_ = 0.0f;
    float grade_time_ = 0.0f;
    float tonemap_hue_safe_ = 0.35f;
    float pre_contrast_ = 1.0f;
    float pre_saturation_ = 1.0f;
    glm::vec3 highlight_tint_{1.0f};
    float highlight_tint_strength_ = 0.0f;
    float chromatic_aberration_ = 0.0f;
    float dither_ = 1.0f / 255.0f;
    std::unique_ptr<rhi::RenderTarget> bloom_a_;
    std::unique_ptr<rhi::RenderTarget> bloom_b_;
    std::unique_ptr<rhi::Pipeline> bright_pipeline_;
    std::unique_ptr<rhi::Pipeline> blur_pipeline_;
    std::unique_ptr<rhi::Pipeline> composite_pipeline_;
    std::unique_ptr<rhi::Pipeline> composite_capture_pipeline_;
};

} // namespace ow::gfx
