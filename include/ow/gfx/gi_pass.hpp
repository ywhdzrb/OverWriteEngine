// 屏幕空间 SDF GI 通道（全局光照时间累积）。
// 职责：
//   - 从场景深度重建可见表面，在场景 SDF 中软光追间接光
//   - 用上一帧视图投影重投影历史，做时间累积与邻域钳制降噪
// 约束：
//   - 必须在场景离屏 pass 结束之后、交换链 pass 开启前调用（内部开启离屏 pass）
//   - depth 尺寸必须与 extent 一致；SDF 由调用方通过 setSceneSdf 同源提供
//   - 主线程使用；历史状态跨帧保存，相机瞬移后应调用 resetHistory()
//   - device 与传入的深度/SDF 纹理必须晚于 GiPass 销毁
// 依赖：rhi::Device（离屏目标/管线/uniform）、场景深度与 SDF 纹理。

#pragma once

#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "ow/gfx/texture.hpp"
#include "ow/rhi/rhi.hpp"

namespace ow::gfx {

class GiPass {
public:
    // shader_dir 下需存在 fullscreen.vert.spv、gi_screen.frag.spv、gi_reproject.frag.spv
    GiPass(rhi::Device& device, std::string_view shader_dir, rhi::Extent2D extent);
    ~GiPass();
    GiPass(const GiPass&) = delete;
    GiPass& operator=(const GiPass&) = delete;
    GiPass(GiPass&&) = delete;
    GiPass& operator=(GiPass&&) = delete;

    // 尺寸变化时重建 GI 目标并清空历史
    void resize(const rhi::Extent2D& extent);

    // 间接光强度（写入 GI 输出的缩放，默认 1）
    void setIntensity(float intensity) noexcept { intensity_ = intensity; }
    // 关闭后历史按当前 UV 采样（仅用于对比测试/调试）
    void setReprojectionEnabled(bool enabled) noexcept { reprojection_enabled_ = enabled; }
    // 路径追踪最大反弹次数（含首次命中；1 = 单次反弹，1..4）
    void setBounceCount(std::uint32_t count) noexcept {
        bounce_count_ = count < 1U ? 1U : (count > 4U ? 4U : count);
    }
    // 清空时间累积（相机瞬移、场景切换后调用）
    void resetHistory() noexcept;
    // 运动量 0..1：静止时加强历史累积抑制噪声，快速移动时降低历史权重
    // 避免重投影拖影（果冻）。默认 0.095 保持原 8% 当前权重行为。
    void setFrameMotion(float motion) noexcept {
        frame_motion_ = motion < 0.0f ? 0.0f : (motion > 1.0f ? 1.0f : motion);
    }

    // 世界空间 GI 缓存：render() 内由 GPU compute 从当前屏幕 GI + 深度
    // 逐帧写入 3D 纹理；未覆盖体素保留旧值（离屏表面不清零）。
    // 纹理按帧槽独立，材质读取的是该槽上一次使用的结果。
    [[nodiscard]] bool hasWorldGi() const noexcept { return !world_gi_textures_.empty(); }
    [[nodiscard]] std::shared_ptr<Texture> worldGiTexture() const {
        if (world_gi_textures_.empty()) {
            return nullptr;
        }
        const std::size_t slot = std::min<std::size_t>(
            device_.frameSlot(), world_gi_textures_.size() - 1U);
        return world_gi_textures_[slot];
    }
    [[nodiscard]] const glm::vec3& worldGiBoundsMin() const noexcept {
        return world_gi_min_;
    }
    [[nodiscard]] const glm::vec3& worldGiBoundsSize() const noexcept {
        return world_gi_size_;
    }
    [[nodiscard]] std::uint32_t worldGiResolution() const noexcept {
        return world_gi_resolution_;
    }
    // 世界 GI 缓存范围与每轴体素数（16..128）：重建每帧槽的 3D 纹理（内容清零）。
    // 必须在帧外调用（旧纹理销毁时 GPU 可能仍在使用）；非法参数抛 invalid_argument。
    void setWorldGiBounds(const glm::vec3& min, const glm::vec3& size,
                          std::uint32_t resolution);

    // 渲染当前帧 GI 并累积；view_projection 为当前相机矩阵，
    // sdf_bounds_size 为世界包围盒尺寸（非 max）。
    // emission_texture：与 SDF 同分辨率的自发辐射体积（RGBA32F/RGBA16F，RGB =
    // 辐射亮度），为空时绑定 1×1×1 零体积。emission_texture 不被本函数持有。
    void render(rhi::CommandList& commands, rhi::Texture& depth, rhi::Texture& sdf_texture,
                const glm::vec3& sdf_bounds_min, const glm::vec3& sdf_bounds_size,
                const glm::mat4& view_projection, const glm::vec3& camera_position,
                rhi::Texture* emission_texture = nullptr);

    // 累积结果（上一次 render 的输出，可直接作为纹理采样）
    [[nodiscard]] rhi::Texture& result() noexcept;
    // 当前帧未累积的 GI（调试/测试基线）
    [[nodiscard]] rhi::Texture& current() noexcept;
    [[nodiscard]] std::uint32_t frameIndex() const noexcept { return frame_index_; }

private:
    // 与 gi_screen.frag / gi_reproject.frag 的 GiUniforms 布局一致（std140）
    struct Uniforms {
        glm::mat4 inv_view_projection_{1.0f};
        glm::mat4 prev_view_projection_{1.0f};
        glm::vec4 sdf_bounds_min_{0.0f};
        glm::vec4 sdf_bounds_size_{1.0f};
        glm::vec4 camera_position_{0.0f};
        glm::vec4 params_{0.0f};
        glm::vec4 trace_params_{4.0f, 0.0f, 0.0f, 0.0f};
        glm::vec4 screen_{0.0f};
    };

    void createTargets();
    void createWorldGiTargets();
    void createPipelines(std::string_view shader_dir);
    void renderWorldGi(rhi::CommandList& commands, rhi::Texture& depth,
                       const glm::mat4& view_projection, rhi::Texture& sdf_texture);
    [[nodiscard]] std::uint32_t frameSlotCount() const noexcept;

    rhi::Device& device_;
    rhi::Extent2D extent_{};
    // 无 emission 纹理时的零体积回退（sampler3D 不能留空）
    std::unique_ptr<rhi::Texture> emission_fallback_;
    // 按帧槽分开：CPU 写当前帧 uniform 时，GPU 可能仍在读取前几帧的缓冲
    std::vector<std::unique_ptr<rhi::Buffer>> uniform_buffers_;
    std::vector<std::unique_ptr<rhi::PassUniformSet>> uniform_sets_;
    std::unique_ptr<rhi::Pipeline> screen_pipeline_;
    std::unique_ptr<rhi::Pipeline> reproject_pipeline_;
    std::unique_ptr<rhi::RenderTarget> current_;
    std::unique_ptr<rhi::RenderTarget> history_a_;
    std::unique_ptr<rhi::RenderTarget> history_b_;
    rhi::RenderTarget* history_ = nullptr;  // 最新累积结果（双缓冲之一）
    glm::mat4 previous_view_projection_{1.0f};
    bool has_previous_ = false;
    std::uint32_t frame_index_ = 0;
    // 0 = 静止（0.02 当前权重），1 = 快速移动（0.65）；默认等价原 0.08
    float frame_motion_ = 0.095f;
    // 世界空间 GI 缓存：GPU compute 逐帧写入（每帧槽一张 3D 纹理）
    std::unique_ptr<rhi::Pipeline> world_voxel_pipeline_;
    std::unique_ptr<rhi::Pipeline> world_store_pipeline_;
    std::unique_ptr<rhi::Pipeline> world_fill_pipeline_;
    std::vector<std::unique_ptr<rhi::Buffer>> world_voxel_buffers_;
    std::vector<std::shared_ptr<Texture>> world_gi_textures_;
    // 固定世界包围盒：不随 SDF clipmap 重心移动，避免采样到旧 bounds 的缓存
    glm::vec3 world_gi_min_{-64.0f, -8.0f, -64.0f};
    glm::vec3 world_gi_size_{128.0f, 64.0f, 128.0f};
    std::uint32_t world_gi_resolution_ = 64;
    float intensity_ = 1.0f;
    bool reprojection_enabled_ = true;
    std::uint32_t bounce_count_ = 3;
};

} // namespace ow::gfx
