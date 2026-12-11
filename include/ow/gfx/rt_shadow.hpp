// 硬件光追太阳阴影：RayTracingScene + ray query 计算屏幕空间遮罩。
// 职责：从场景收集静态三角形建 TLAS，用当前帧深度重建世界坐标，向太阳
//       发射遮挡射线，输出 RGBA8 可见度遮罩供 Renderer::setShadowMaskTexture。
// 设计：
//   - 每帧写一份纹理、采样上一帧结果（front/back 交替），避免同帧读写竞争
//   - 顶点在 build 时变换到世界空间，实例使用单位变换
//   - 只收集不透明网格（alpha < 1 或 alpha cutoff 跳过），不处理蒙皮/粒子/透明
//   - 设备不支持硬件光追时 supported() = false，纹理保持全白（无阴影）
// 生命周期：设备与纹理由调用方持有；build/render 限主线程。
// 用法：
//   RtShadowPass pass(device, shader_dir, width, height);
//   pass.build(scene);
//   renderer.setShadowMaskTexture(pass.shadowTexture());  // 上一帧结果
//   ... 场景 pass ...
//   pass.render(commands, *depth_target, camera, sun_direction);  // 场景 pass 之后

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "ow/rhi/rhi.hpp"

namespace ow::gfx {

class Camera;

} // namespace ow::gfx

namespace ow::scene {
class Scene;
}

namespace ow::gfx {

class RtShadowPass {
public:
    RtShadowPass(rhi::Device& device, std::string_view shader_dir, std::uint32_t width,
                 std::uint32_t height);
    ~RtShadowPass();
    RtShadowPass(const RtShadowPass&) = delete;
    RtShadowPass& operator=(const RtShadowPass&) = delete;
    RtShadowPass(RtShadowPass&&) = delete;
    RtShadowPass& operator=(RtShadowPass&&) = delete;

    [[nodiscard]] bool supported() const noexcept { return supported_; }
    [[nodiscard]] std::uint32_t width() const noexcept { return width_; }
    [[nodiscard]] std::uint32_t height() const noexcept { return height_; }

    // 从场景重建 TLAS（同步等待 GPU；几何变化后调用）。
    // 收集 MeshComponent 的基础网格与子网格（不含 LOD/虚拟几何/impostor）。
    void build(const scene::Scene& scene);

    // 用当前帧深度计算阴影遮罩，写入背面纹理并交换；在场景 pass 结束、
    // 深度附件转 SHADER_READ 之后调用。无场景/不支持时为 no-op。
    void render(rhi::CommandList& commands, rhi::Texture& depth, const Camera& camera,
                const glm::vec3& sun_direction);

    // 最近一次 render 的结果（第一帧为全白）；可直接传给 Renderer
    [[nodiscard]] rhi::Texture* shadowTexture() noexcept { return front_.get(); }
    [[nodiscard]] std::uint32_t triangleCount() const noexcept { return triangle_count_; }
    [[nodiscard]] std::uint32_t instanceCount() const noexcept {
        return static_cast<std::uint32_t>(geometries_.size());
    }

private:
    struct Geometry {
        std::vector<float> vertices_;  // xyz world space
        std::vector<std::uint32_t> indices_;
        std::unique_ptr<rhi::RayTracingGeometry> geometry_;
    };

    void collectMesh(const class Mesh& mesh, const glm::mat4& world);

    rhi::Device* device_ = nullptr;
    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    bool supported_ = false;
    std::unique_ptr<rhi::Pipeline> pipeline_;
    std::unique_ptr<rhi::Texture> front_;
    std::unique_ptr<rhi::Texture> back_;
    std::unique_ptr<rhi::RayTracingScene> tlas_;
    std::vector<std::unique_ptr<Geometry>> geometries_;
    std::uint32_t triangle_count_ = 0;
};

} // namespace ow::gfx
