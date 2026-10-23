// 渲染器：实体渲染管线与绘制编排（基于 RHI 接口，无图形 API 细节）。
// 职责：
//   - 不透明 pass：深度写开、背面剔除，逐实体绘制
//   - 透明 pass：深度写关、alpha 混合、按相机距离从远到近排序（双面）
//   - 帧级 uniform：视图投影 + 相机位置 + 方向光/环境光（按帧槽双缓冲）
//   - 每实体推送常量：模型矩阵 + 基色/透明度 + 高光参数
// 依赖：着色器为构建期编译的 SPIR-V（object.vert.spv / object.frag.spv），
//       由构建系统放入 shader_dir（见 CMake 的 OW_SHADER_DIR）。
// 约束：必须晚于渲染设备创建、早于其销毁；颜色目标格式由后端管线决定。
// 扩展预留：多光源、阴影、后处理在此对象上叠加。

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "ow/gfx/material.hpp"
#include "ow/rhi/rhi.hpp"

namespace ow::scene {
class Scene;
} // namespace ow::scene

namespace ow::gfx {

class Camera;
class Texture;

// 单帧绘制统计（调试面板与冒烟检查用）
struct RendererStats {
    std::uint32_t draw_calls_ = 0;
    std::uint32_t opaque_ = 0;
    std::uint32_t transparent_ = 0;
};

class Renderer {
public:
    Renderer(rhi::Device& device, std::string_view shader_dir);
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;
    Renderer(Renderer&&) = delete;
    Renderer& operator=(Renderer&&) = delete;

    // 在 beginFrame 与 endFrame 之间调用（在帧录制的渲染区段内）
    [[nodiscard]] RendererStats render(rhi::CommandList& commands, rhi::Extent2D extent,
                                       const scene::Scene& scene, const Camera& camera);

    // 方向光：sun_direction 为"从场景指向太阳"的单位方向（内部归一化）
    void setSunDirection(const glm::vec3& direction) noexcept;
    void setSunColor(const glm::vec3& color, float intensity) noexcept;
    void setAmbient(const glm::vec3& color) noexcept;

    [[nodiscard]] const glm::vec3& sunDirection() const noexcept;
    [[nodiscard]] const glm::vec3& sunColor() const noexcept;
    [[nodiscard]] float sunIntensity() const noexcept;
    [[nodiscard]] const glm::vec3& ambient() const noexcept;

private:
    // 帧级 uniform（std140 布局，128 字节）
    struct FrameUniforms {
        glm::mat4 view_projection_;
        glm::vec4 camera_position_;  // xyz = 世界坐标，w 未用
        glm::vec4 sun_direction_;    // xyz = 指向太阳的方向，w = 强度
        glm::vec4 sun_color_;        // rgb = 颜色
        glm::vec4 ambient_color_;    // rgb = 环境光
    };
    static_assert(sizeof(FrameUniforms) == 128, "帧 uniform 必须按 std140 对齐");

    // 每实体推送常量（112 字节，低于 Vulkan 保底 128）
    // 不同着色模型复用同一布局：
    //   Lambert：params0.x 高光强度，params0.y 高光指数，params0.zw 贴图平铺
    //   PBR：    params1.x metallic，params1.y roughness，params1.z ao
    //   Toon：   params0.x 高光强度，params1.z 边缘光，params1.w 色阶数
    struct PushConstants {
        glm::mat4 model_;
        glm::vec4 base_color_;  // rgb 基色，a 透明度
        glm::vec4 params0_;
        glm::vec4 params1_;
    };
    static_assert(sizeof(PushConstants) == 112, "推送常量布局必须与着色器一致");

    // 每种着色模型一套管线（不透明 / 透明双面 / 透明单面）
    struct PipelineSet {
        std::unique_ptr<rhi::Pipeline> opaque_;
        std::unique_ptr<rhi::Pipeline> transparent_;
        std::unique_ptr<rhi::Pipeline> transparent_culled_;
    };

    struct DrawItem {
        class Mesh* mesh_ = nullptr;
        const Material* material_ = nullptr;
        glm::mat4 model_{1.0f};
        float distance_ = 0.0f;
    };

    void createPipelines(rhi::Device& device, std::string_view shader_dir);
    void uploadFrameUniforms(const Camera& camera);
    void drawItem(rhi::CommandList& commands, const DrawItem& item);
    void bindPipeline(rhi::CommandList& commands, ShadingModel model, bool transparent,
                      bool double_sided);

    rhi::Device& device_;
    std::array<PipelineSet, 3> pipelines_{};
    std::array<std::unique_ptr<rhi::Buffer>, 2> frame_uniforms_;
    std::shared_ptr<Texture> white_texture_;
    Material default_material_;

    glm::vec3 sun_direction_{-0.35f, 0.85f, 0.4f};
    glm::vec3 sun_color_{1.0f, 0.96f, 0.88f};
    float sun_intensity_ = 1.15f;
    glm::vec3 ambient_{0.16f, 0.19f, 0.24f};

    // 每帧复用，避免热路径分配
    std::vector<DrawItem> opaque_items_;
    std::vector<DrawItem> transparent_items_;
};

} // namespace ow::gfx
