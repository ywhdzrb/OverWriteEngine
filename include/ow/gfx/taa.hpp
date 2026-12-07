// TAA（时间抗锯齿）：Halton 亚像素抖动 + 历史颜色重投影/邻域钳制。
// 场景先渲染到可采样的颜色/深度目标，再由 resolve 输出累积结果；
// 输出本身也是下一帧的历史，因此调用方应使用 result() 做后处理/呈现。
// 可选速度缓冲（Renderer::renderVelocity）：速度纹理 A 为覆盖掩码，覆盖像素按
// 屏幕空间速度重投影，未覆盖像素（透明/蒙皮/天空）回退到相机重投影；相机 cut 由调用方 reset()。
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

class TaaPass {
public:
    TaaPass(rhi::Device& device, std::string_view shader_dir, rhi::Extent2D extent,
            rhi::RenderTargetFormat color_format = rhi::RenderTargetFormat::Rgba16Float);
    ~TaaPass();
    TaaPass(const TaaPass&) = delete;
    TaaPass& operator=(const TaaPass&) = delete;
    TaaPass(TaaPass&&) = delete;
    TaaPass& operator=(TaaPass&&) = delete;

    // 尺寸变化时重建历史缓冲并清空历史（调用方负责先 waitIdle 或重建场景目标）
    void resize(rhi::Extent2D extent);

    // 每帧场景渲染前调用：计算 Halton 抖动并写入相机投影。
    void beginFrame(Camera& camera);

    // 场景颜色/深度 pass 结束后调用；两者必须已 endPass（可采样）。
    // velocity 非空时使用速度缓冲（xy = 当前 UV - 上一帧 UV）做运动矢量重投影，
    // 否则回退到相机重投影（只对相机运动正确）。
    // 返回本帧累积输出，可直接给后处理或呈现。
    [[nodiscard]] rhi::RenderTarget& resolve(rhi::CommandList& commands,
                                             rhi::Texture& scene_color,
                                             rhi::Texture& scene_depth,
                                             const Camera& camera,
                                             rhi::Texture* velocity = nullptr);

    [[nodiscard]] rhi::RenderTarget& result() noexcept {
        return *history_[1U - history_index_];
    }
    [[nodiscard]] glm::vec2 jitterNdc() const noexcept {
        return jitter_ndc_;
    }

    // 相机瞬移/场景切换时调用，丢弃历史
    void reset() noexcept;

private:
    struct Uniforms {
        glm::mat4 inv_view_projection_{1.0f};
        glm::mat4 prev_view_projection_{1.0f};
        glm::vec4 params_{0.0f};
        // x = 是否使用速度缓冲（1 = 采样 set4 的速度纹理）
        glm::vec4 params2_{0.0f};
    };

    void createTargets();
    void createPipelineAndUniforms();

    rhi::Device& device_;
    std::string shader_dir_;
    rhi::Extent2D extent_{};
    rhi::RenderTargetFormat format_ = rhi::RenderTargetFormat::Rgba16Float;
    std::unique_ptr<rhi::RenderTarget> history_[2];
    std::unique_ptr<rhi::Pipeline> pipeline_;
    // 1x1 黑色占位速度纹理：无速度缓冲时绑定，shader 在 params2.x=0 时不采样
    std::unique_ptr<rhi::Texture> velocity_fallback_;
    std::vector<std::unique_ptr<rhi::Buffer>> uniform_buffers_;
    std::vector<std::unique_ptr<rhi::PassUniformSet>> uniform_sets_;
    std::uint32_t history_index_ = 0;  // 本帧写入的历史缓冲下标
    std::uint32_t frame_index_ = 0;
    bool has_history_ = false;
    glm::mat4 prev_view_projection_{1.0f};
    glm::vec2 jitter_ndc_{0.0f};
};

} // namespace ow::gfx
