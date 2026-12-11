// GPU 草：交叉草叶 quad 的实例化渲染器。
// 职责：把撒点结果（位置/朝向/缩放）转换为实例缓冲，一次 drawIndexedInstanced
//       绘制全部草叶；风摆与高度渐变在顶点着色器中完成。
// 设计：
//   - 共享 8 顶点交叉 quad（两片），实例提供世界位置/高度/颜色/yaw
//   - 实例数据在 setPlacements 时上传（撒点静态），draw 只更新推送常量
//   - 不透明、关闭背面剔除；深度测试开、写开（调用方的 pass 要有深度附件）
// 依赖：RHI 图形管线、Camera、VegetationPlacement。
// 线程安全：限主线程。

#pragma once

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "ow/gfx/terrain.hpp"
#include "ow/gfx/texture.hpp"
#include "ow/rhi/rhi.hpp"

namespace ow::gfx {

class Camera;

// 草叶顶点（位置/法线/UV，32 字节）。主网格与独立低模网格共用该布局。
struct GrassVertex {
    glm::vec3 position_{0.0f};
    glm::vec3 normal_{0.0f, 0.0f, 1.0f};
    glm::vec2 uv_{0.0f};
};
static_assert(sizeof(GrassVertex) == 32, "草叶顶点必须为 32 字节");

class GpuGrass {
public:
    // color_format 为空时跟随交换链；离屏测试必须与附件格式一致。
    GpuGrass(rhi::Device& device, std::string_view shader_dir,
             std::optional<rhi::RenderTargetFormat> color_format = std::nullopt,
             std::uint32_t sample_count = 0);
    ~GpuGrass();
    GpuGrass(const GpuGrass&) = delete;
    GpuGrass& operator=(const GpuGrass&) = delete;

    // 草叶贴图（RGBA，alpha cutout 决定草叶形状）；空 = 内部 1x1 白色
    // （纯顶点色矩形）。纹理不拥有，生命周期须覆盖 draw。
    void setTexture(Texture* texture) noexcept {
        texture_ = texture;
    }
    [[nodiscard]] Texture* texture() const noexcept { return texture_; }

    // 从撒点重建实例：位置、yaw、缩放（高度 = scale * height_scale）。
    // 颜色按位置哈希做轻微变化；空列表清空实例。
    void setPlacements(std::span<const VegetationPlacement> placements,
                       float height_scale = 0.6f);
    void clear();
    [[nodiscard]] std::size_t instanceCount() const noexcept { return instances_.size(); }

    // 视距/密度剔除：超过 max_distance 不绘制；fade_start..max_distance 之间
    // 哈希密度从 1 递减到 min_density（0 = 剔除远处全部）。max_distance <= 0 关闭。
    void setCulling(float max_distance, float fade_start = 0.0f,
                    float min_density = 0.0f) noexcept {
        cull_distance_ = std::max(max_distance, 0.0f);
        cull_fade_start_ = std::max(fade_start, 0.0f);
        cull_min_density_ = std::clamp(min_density, 0.0f, 1.0f);
    }
    // 草叶 LOD：距离超过该值只绘制第一片 quad（单面低模），减少远处
    // 顶点/填充开销；0 关闭（始终双面交叉）。近处草叶不受影响。
    void setLeafLod(float distance) noexcept {
        leaf_lod_distance_ = std::max(distance, 0.0f);
    }
    // 独立低模网格：距离超过低模阈值的草叶整体换成这套顶点/索引绘制
    // （主网格在远处退化、低模在近处退化，顶点着色器按实例距离分流）。
    // 顶点布局同 GrassVertex；空数据清除低模路径。索引越界或空网格抛
    // std::invalid_argument。
    void setLowMesh(std::span<const GrassVertex> vertices,
                    std::span<const std::uint32_t> indices);
    // 低模切换距离；0 或未设置低模网格时不生效
    void setLowDistance(float distance) noexcept {
        low_distance_ = std::max(distance, 0.0f);
    }
    [[nodiscard]] bool hasLowMesh() const noexcept {
        return low_vertex_buffer_ != nullptr;
    }

    // 在已开启的 pass 内绘制（一次实例化 draw）。
    void draw(rhi::CommandList& commands, const Camera& camera, float time_seconds,
              const glm::vec3& sun_direction = {0.4f, 1.0f, 0.3f},
              const glm::vec3& sun_color = {1.0f, 1.0f, 1.0f},
              float sun_intensity = 1.0f,
              const glm::vec3& ambient = {0.25f, 0.28f, 0.22f},
              float wind_strength = 0.08f);

    // 最近一次 draw 的实例化 draw call 数（0/1，测试用）
    [[nodiscard]] std::uint32_t lastDrawCalls() const noexcept { return draw_calls_; }

private:
    struct Instance {
        glm::vec4 position_height_{0.0f};  // xyz = 世界位置，w = 高度
        glm::vec4 color_yaw_{0.0f};        // rgb = 颜色，w = yaw
    };

    void uploadInstances();

    rhi::Device& device_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
    std::unique_ptr<rhi::Buffer> vertex_buffer_;
    std::unique_ptr<rhi::Buffer> index_buffer_;
    // 独立低模网格（距离超过 low_distance_ 时绘制）
    std::unique_ptr<rhi::Buffer> low_vertex_buffer_;
    std::unique_ptr<rhi::Buffer> low_index_buffer_;
    std::uint32_t low_index_count_ = 0;
    std::unique_ptr<rhi::Buffer> instance_buffer_;
    std::shared_ptr<Texture> default_texture_;
    Texture* texture_ = nullptr;
    std::vector<Instance> instances_;
    std::uint32_t instance_capacity_ = 0;
    bool instances_dirty_ = false;
    std::uint32_t draw_calls_ = 0;
    float cull_distance_ = 0.0f;
    float cull_fade_start_ = 0.0f;
    float cull_min_density_ = 0.0f;
    float leaf_lod_distance_ = 0.0f;
    float low_distance_ = 0.0f;
};

} // namespace ow::gfx
