// 渲染器实现：着色器加载、RHI 管线创建与逐实体绘制。

#include "ow/gfx/renderer.hpp"

#include <cstddef>
#include <format>
#include <fstream>
#include <stdexcept>
#include <vector>

#include "ow/gfx/camera.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/gfx/mesh_component.hpp"
#include "ow/log.hpp"
#include "ow/scene/scene.hpp"

namespace ow::gfx {
namespace {

// 读取二进制文件（SPIR-V）
std::vector<std::byte> readBinaryFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        throw std::runtime_error(std::format("无法打开着色器文件：{}", path));
    }
    const std::streamsize size = file.tellg();
    file.seekg(0, std::ios::beg);
    std::vector<std::byte> buffer(static_cast<std::size_t>(size));
    if (!file.read(reinterpret_cast<char*>(buffer.data()), size)) {
        throw std::runtime_error(std::format("读取着色器文件失败：{}", path));
    }
    return buffer;
}

} // namespace

Renderer::Renderer(rhi::Device& device, std::string_view shader_dir) {
    createPipeline(device, shader_dir);
}

Renderer::~Renderer() = default;

void Renderer::render(rhi::CommandList& commands, rhi::Extent2D extent, const scene::Scene& scene,
                      const Camera& camera) {
    if (extent.width_ == 0 || extent.height_ == 0) {
        return;
    }

    // 视口/剪刀为全帧范围，由后端在 beginFrame 时设置
    commands.bindPipeline(*pipeline_);

    const glm::mat4 view_projection = camera.projectionMatrix() * camera.viewMatrix();

    scene.forEachEntity([&](life::Handle<scene::Entity>, const scene::Entity& entity) {
        if (!entity.visible()) {
            return;
        }
        const auto* mesh_component = entity.get<MeshComponent>();
        if (mesh_component == nullptr || mesh_component->mesh_ == nullptr) {
            return;
        }
        const PushConstants push{view_projection, entity.transform().matrix()};
        commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));

        Mesh& mesh = *mesh_component->mesh_;
        commands.bindVertexBuffer(mesh.vertexBuffer());
        commands.bindIndexBuffer(mesh.indexBuffer());
        commands.drawIndexed(mesh.indexCount());
    });
}

void Renderer::createPipeline(rhi::Device& device, std::string_view shader_dir) {
    static_assert(sizeof(PushConstants) == 128, "推送常量必须恰好 128 字节（Vulkan 保底上限）");

    const std::vector<std::byte> vertex_shader =
        readBinaryFile(std::format("{}/object.vert.spv", shader_dir));
    const std::vector<std::byte> fragment_shader =
        readBinaryFile(std::format("{}/object.frag.spv", shader_dir));

    const rhi::VertexAttribute attributes[] = {
        {.location_ = 0, .offset_ = 0, .componentCount_ = 3},
        {.location_ = 1, .offset_ = static_cast<std::uint32_t>(sizeof(glm::vec3)),
         .componentCount_ = 3},
    };

    rhi::PipelineDesc desc{};
    desc.vertexShader_ = vertex_shader;
    desc.fragmentShader_ = fragment_shader;
    desc.vertexLayout_ = {.stride_ = static_cast<std::uint32_t>(sizeof(Vertex)),
                          .attributes_ = attributes};
    desc.depthTest_ = true;
    desc.depthWrite_ = true;
    desc.cullBack_ = true;
    desc.pushConstantSize_ = static_cast<std::uint32_t>(sizeof(PushConstants));

    pipeline_ = device.createPipeline(desc);
    OW_LOG_INFO("渲染器就绪：顶点色管线（{} 后端）", device.backendName());
}

} // namespace ow::gfx
