// 后处理链：亮部提取 → 双向模糊 Bloom → ACES 色调映射 + 暗角。
// 约束：
//   - prepare 在场景离屏 pass 结束后、交换链 pass 开启前调用（内部有自己的离屏 pass）
//   - composite 必须在已开启的交换链 pass 内调用
//   - 场景颜色目标应与交换链同格式；示例使用 1x 采样（MSAA 与离屏目标组合见 RHI 约束）

#pragma once

#include <memory>
#include <string_view>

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
    std::unique_ptr<rhi::RenderTarget> bloom_a_;
    std::unique_ptr<rhi::RenderTarget> bloom_b_;
    std::unique_ptr<rhi::Pipeline> bright_pipeline_;
    std::unique_ptr<rhi::Pipeline> blur_pipeline_;
    std::unique_ptr<rhi::Pipeline> composite_pipeline_;
};

} // namespace ow::gfx
