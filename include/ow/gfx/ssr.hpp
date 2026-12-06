// 屏幕空间反射（SSR）：用上一帧的颜色/深度与相机矩阵做世界空间 ray march，
// 输出 RGB + alpha 命中掩码，PBR 材质按屏幕 UV 采样。
// 前向管线无法在绘制前拿到当前帧颜色，因此 SSR 天然落后一帧；相机运动时有轻微错位。
// 线程安全：无（主线程渲染命令内使用）。

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "ow/rhi/rhi.hpp"

namespace ow::gfx {

class Camera;
class Texture;

class SsrPass {
public:
    SsrPass(rhi::Device& device, std::string_view shader_dir, rhi::Extent2D extent,
            rhi::RenderTargetFormat color_format = rhi::RenderTargetFormat::Rgba16Float);
    ~SsrPass();
    SsrPass(const SsrPass&) = delete;
    SsrPass& operator=(const SsrPass&) = delete;
    SsrPass(SsrPass&&) = delete;
    SsrPass& operator=(SsrPass&&) = delete;

    void resize(rhi::Extent2D extent);

    // 记录本帧场景的 VP/相机位置。必须在 resolve 之后、场景渲染之前，
    // 用“本帧”相机调用：resolve 用上一帧 VP 采样上一帧颜色/深度，
    // setCurrentView 把本帧 VP 留给下一帧 SSR。
    void setCurrentView(const Camera& camera);

    // 在场景 pass 之前调用：采样上一帧颜色/深度，输出本帧反射纹理。
    [[nodiscard]] rhi::RenderTarget& resolve(rhi::CommandList& commands,
                                             rhi::Texture& prev_color,
                                             rhi::Texture& prev_depth);

    [[nodiscard]] rhi::RenderTarget& result() noexcept {
        return *outputs_[device_.frameSlot()];
    }
    void reset() noexcept;

private:
    struct Uniforms {
        glm::mat4 inv_prev_view_projection_{1.0f};
        glm::mat4 prev_view_projection_{1.0f};
        glm::vec4 prev_camera_position_{0.0f};  // xyz, w = 历史有效
    };

    void createOutputs();
    void createPipelineAndUniforms();

    rhi::Device& device_;
    std::string shader_dir_;
    rhi::Extent2D extent_{};
    rhi::RenderTargetFormat format_ = rhi::RenderTargetFormat::Rgba16Float;
    std::unique_ptr<rhi::Pipeline> pipeline_;
    std::unique_ptr<rhi::Texture> fallback_color_;
    std::vector<std::unique_ptr<rhi::RenderTarget>> outputs_;
    std::vector<std::unique_ptr<rhi::Buffer>> uniform_buffers_;
    std::vector<std::unique_ptr<rhi::PassUniformSet>> uniform_sets_;
    bool has_history_ = false;
    glm::mat4 prev_view_projection_{1.0f};
    glm::vec3 prev_camera_position_{0.0f};
};

} // namespace ow::gfx
