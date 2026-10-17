// 渲染器：实体渲染管线与绘制编排（基于 RHI 接口，无图形 API 细节）。
// 职责：持有图形管线（顶点色 + 深度测试 + 背面剔除），在帧录制的渲染区段内
//       遍历场景实体逐个绘制（视图投影与模型矩阵经推送常量下发）。
// 依赖：着色器为构建期编译的 SPIR-V（object.vert.spv / object.frag.spv），
//       由构建系统放入 shader_dir（见 CMake 的 OW_SHADER_DIR）。
// 约束：必须晚于渲染设备创建、早于其销毁；颜色目标格式由后端管线决定。
// 扩展预留：材质系统、多管线切换、间接绘制在此对象上叠加。

#pragma once

#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "ow/rhi/rhi.hpp"

namespace ow::scene {
class Scene;
} // namespace ow::scene

namespace ow::gfx {

class Camera;

class Renderer {
public:
    Renderer(rhi::Device& device, std::string_view shader_dir);
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;
    Renderer(Renderer&&) = delete;
    Renderer& operator=(Renderer&&) = delete;

    // 在 beginFrame 与 endFrame 之间调用（在帧录制的渲染区段内）
    void render(rhi::CommandList& commands, rhi::Extent2D extent, const scene::Scene& scene,
                const Camera& camera);

private:
    // 推送常量：视图投影 + 模型（128 字节，恰为 Vulkan 保底上限）
    struct PushConstants {
        glm::mat4 view_projection_;
        glm::mat4 model_;
    };

    void createPipeline(rhi::Device& device, std::string_view shader_dir);

    std::unique_ptr<rhi::Pipeline> pipeline_;
};

} // namespace ow::gfx
