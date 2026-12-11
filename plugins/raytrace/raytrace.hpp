// CPU 路径追踪插件：场景三角形 BVH + 渐进累积，输出 RGBA8 纹理。
// 用途：离线预览/截图/低帧率反射光照验证；不参与主渲染管线。
// 限制：只取 MeshComponent/submeshes 的基础色（不采样贴图），不处理蒙皮/粒子/透明。
// 生命周期：纹理与内部 RHI 资源必须早于 Device 销毁；render/build 由单线程调用，
// 不得与彼此并发（render 内部已自带多线程）。

#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include <glm/glm.hpp>

#include <ow/gfx/camera.hpp>
#include <ow/gfx/texture.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/scene/scene.hpp>

namespace raytrace {

struct RayTracerDesc {
    std::uint32_t width_ = 128;
    std::uint32_t height_ = 128;
    int max_bounces_ = 3;
    glm::vec3 sun_direction_{0.4f, 1.0f, 0.3f};  // 指向太阳
    glm::vec3 sun_color_{3.0f};
    glm::vec3 sky_top_{0.15f, 0.25f, 0.55f};
    glm::vec3 sky_bottom_{0.55f, 0.6f, 0.65f};
    // true = 输出 Rgba16Float 线性辐射度（不色调映射），可传给
    // Renderer::setGiTexture 参与实时渲染；false = RGBA8 色调映射预览
    bool linear_output_ = false;
};

class RayTracer {
public:
    RayTracer(ow::rhi::Device& device, RayTracerDesc desc);
    ~RayTracer();
    RayTracer(const RayTracer&) = delete;
    RayTracer& operator=(const RayTracer&) = delete;
    RayTracer(RayTracer&&) = delete;
    RayTracer& operator=(RayTracer&&) = delete;

    // 从场景重建 BVH（世界空间三角形）。透明材质/空网格跳过。
    void build(const ow::scene::Scene& scene);

    // 累积一次采样（samples 次/像素）；相机变化时自动清空历史。
    void render(const ow::gfx::Camera& camera, int samples = 1);

    // 清空累积缓冲（几何或光照变化后调用）。
    void reset();

    // 把当前累积结果上传到纹理（LDR 色调映射或线性半浮点，见 linear_output_）。
    // 主线程调用，内部等待 GPU 空闲。
    void updateTexture();

    [[nodiscard]] std::uint32_t triangleCount() const noexcept;
    [[nodiscard]] std::uint64_t sampleCount() const noexcept;
    [[nodiscard]] std::shared_ptr<ow::gfx::Texture> texture() const noexcept;

private:
    struct Triangle {
        glm::vec3 v0_{0.0f};
        glm::vec3 edge1_{0.0f};
        glm::vec3 edge2_{0.0f};
        glm::vec3 normal_{0.0f, 1.0f, 0.0f};
        glm::vec3 albedo_{0.8f};
        glm::vec3 emission_{0.0f};
    };
    struct Node {
        glm::vec3 min_{0.0f};
        glm::vec3 max_{0.0f};
        int left_ = -1;
        int right_ = -1;
        std::uint32_t start_ = 0;
        std::uint32_t count_ = 0;
    };

    int buildNode(std::uint32_t start, std::uint32_t count);
    bool intersect(const glm::vec3& origin, const glm::vec3& direction, float t_min,
                   float t_max, float& out_t, std::uint32_t& out_triangle) const;
    bool occluded(const glm::vec3& origin, const glm::vec3& direction, float t_max) const;
    glm::vec3 trace(const glm::vec3& origin, const glm::vec3& direction,
                    std::uint64_t& random_state) const;
    glm::vec3 sky(const glm::vec3& direction) const;
    void resetAccumulation();

    ow::rhi::Device* device_ = nullptr;
    RayTracerDesc desc_{};
    std::vector<Triangle> triangles_;
    std::vector<std::uint32_t> indices_;
    std::vector<Node> nodes_;
    std::shared_ptr<ow::gfx::Texture> texture_;
    std::vector<glm::vec3> accumulation_;
    std::uint64_t sample_count_ = 0;
    glm::mat4 last_view_projection_{1.0f};
    bool has_history_ = false;
};

} // namespace raytrace
