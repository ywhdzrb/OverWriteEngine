// 渲染器实现：着色器加载、RHI 管线创建、帧 uniform 上传与逐实体绘制。

#include "ow/gfx/renderer.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <fstream>
#include <stdexcept>
#include <vector>

#include "ow/gfx/camera.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/gfx/mesh_component.hpp"
#include "ow/gfx/texture.hpp"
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

Renderer::Renderer(rhi::Device& device, std::string_view shader_dir) : device_(device) {
    createPipelines(device, shader_dir);
    white_texture_ = Texture::createSolid(device, glm::vec4{1.0f}, /*srgb=*/false);
    default_material_.albedo_ = white_texture_;

    // 帧槽双缓冲：每帧写入不覆盖在途帧
    for (auto& buffer : frame_uniforms_) {
        rhi::BufferDesc desc{};
        desc.usage_ = rhi::BufferUsage::Uniform;
        const FrameUniforms empty{};
        desc.data_ = std::as_bytes(std::span(&empty, 1));
        desc.dynamic_ = true;
        buffer = device_.createBuffer(desc);
    }

    opaque_items_.reserve(256);
    transparent_items_.reserve(64);
    OW_LOG_INFO("渲染器就绪：{} 后端（Lambert / PBR / Toon + 透明 pass）",
                device.backendName());
}

Renderer::~Renderer() = default;

RendererStats Renderer::render(rhi::CommandList& commands, rhi::Extent2D extent,
                               const scene::Scene& scene, const Camera& camera) {
    RendererStats stats{};
    if (extent.width_ == 0 || extent.height_ == 0) {
        return stats;
    }

    uploadFrameUniforms(camera);

    opaque_items_.clear();
    transparent_items_.clear();
    const glm::vec3 camera_position = camera.position();

    scene.forEachEntity([&](life::Handle<scene::Entity>, const scene::Entity& entity) {
        if (!entity.visible()) {
            return;
        }
        const auto* mesh_component = entity.get<MeshComponent>();
        if (mesh_component == nullptr || mesh_component->mesh_ == nullptr) {
            return;
        }
        const Material* material =
            mesh_component->material_ != nullptr ? mesh_component->material_.get()
                                                 : &default_material_;
        DrawItem item{};
        item.mesh_ = mesh_component->mesh_.get();
        item.material_ = material;
        item.model_ = entity.transform().matrix();
        // 透明排序用模型原点到相机的距离；对单个网格足够，后续可换成包围盒中心
        item.distance_ = glm::length(glm::vec3(item.model_[3]) - camera_position);
        if (material->transparent()) {
            transparent_items_.push_back(item);
        } else {
            opaque_items_.push_back(item);
        }
    });

    // 不透明 pass：深度写开，按着色模型切换管线（Lambert / PBR / Toon）
    ShadingModel opaque_model = ShadingModel::Lambert;
    bool opaque_bound = false;
    for (const DrawItem& item : opaque_items_) {
        if (!opaque_bound || item.material_->shading_ != opaque_model) {
            opaque_model = item.material_->shading_;
            bindPipeline(commands, opaque_model, /*transparent=*/false, /*double_sided=*/true);
            opaque_bound = true;
        }
        drawItem(commands, item);
        ++stats.draw_calls_;
        ++stats.opaque_;
    }

    // 透明 pass：从远到近，避免 alpha 叠加顺序错误；按模型与双面/单面切换管线
    if (!transparent_items_.empty()) {
        std::sort(transparent_items_.begin(), transparent_items_.end(),
                  [](const DrawItem& a, const DrawItem& b) {
                      return a.distance_ > b.distance_;
                  });
        ShadingModel transparent_model = ShadingModel::Lambert;
        bool transparent_double_sided = true;
        bool transparent_bound = false;
        for (const DrawItem& item : transparent_items_) {
            if (!transparent_bound || item.material_->shading_ != transparent_model ||
                item.material_->double_sided_ != transparent_double_sided) {
                transparent_model = item.material_->shading_;
                transparent_double_sided = item.material_->double_sided_;
                bindPipeline(commands, transparent_model, /*transparent=*/true,
                             transparent_double_sided);
                transparent_bound = true;
            }
            drawItem(commands, item);
            ++stats.draw_calls_;
            ++stats.transparent_;
        }
    }

    return stats;
}

void Renderer::setSunDirection(const glm::vec3& direction) noexcept {
    const float length = glm::length(direction);
    sun_direction_ = length > 1e-6f ? direction / length : glm::vec3{0.0f, 1.0f, 0.0f};
}

void Renderer::setSunColor(const glm::vec3& color, float intensity) noexcept {
    sun_color_ = color;
    sun_intensity_ = std::max(intensity, 0.0f);
}

void Renderer::setAmbient(const glm::vec3& color) noexcept {
    ambient_ = color;
}

const glm::vec3& Renderer::sunDirection() const noexcept {
    return sun_direction_;
}

const glm::vec3& Renderer::sunColor() const noexcept {
    return sun_color_;
}

float Renderer::sunIntensity() const noexcept {
    return sun_intensity_;
}

const glm::vec3& Renderer::ambient() const noexcept {
    return ambient_;
}

void Renderer::uploadFrameUniforms(const Camera& camera) {
    FrameUniforms uniforms{};
    uniforms.view_projection_ = camera.projectionMatrix() * camera.viewMatrix();
    uniforms.camera_position_ = glm::vec4(camera.position(), 1.0f);
    uniforms.sun_direction_ = glm::vec4(sun_direction_, sun_intensity_);
    uniforms.sun_color_ = glm::vec4(sun_color_, 0.0f);
    uniforms.ambient_color_ = glm::vec4(ambient_, 0.0f);

    auto& buffer = frame_uniforms_[device_.frameSlot()];
    buffer->update(std::as_bytes(std::span(&uniforms, 1)));
}

void Renderer::drawItem(rhi::CommandList& commands, const DrawItem& item) {
    PushConstants push{};
    push.model_ = item.model_;
    push.base_color_ = glm::vec4(item.material_->base_color_, item.material_->alpha_);
    push.params0_ = glm::vec4(item.material_->specular_, item.material_->shininess_,
                              item.material_->uv_scale_.x, item.material_->uv_scale_.y);
    // params1 的 z 槽按模型复用：PBR 存 ao，Toon 存边缘光强度
    push.params1_ = glm::vec4(
        item.material_->metallic_, item.material_->roughness_,
        item.material_->shading_ == ShadingModel::Toon ? item.material_->rim_
                                                       : item.material_->ao_,
        item.material_->toon_steps_);
    commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));

    // 无贴图材质用 1x1 白纹理占位：着色器无需分支，管线也不需要变体
    Texture* texture = item.material_->albedo_ != nullptr ? item.material_->albedo_.get()
                                                          : white_texture_.get();
    commands.bindTexture(texture->rhiTexture());

    commands.bindVertexBuffer(item.mesh_->vertexBuffer());
    commands.bindIndexBuffer(item.mesh_->indexBuffer());
    commands.drawIndexed(item.mesh_->indexCount());
}

void Renderer::createPipelines(rhi::Device& device, std::string_view shader_dir) {
    const std::vector<std::byte> vertex_shader =
        readBinaryFile(std::format("{}/object.vert.spv", shader_dir));
    // 每种着色模型一个 fragment shader：Lambert / PBR / Toon
    const std::array<std::string, 3> fragment_files = {
        std::format("{}/object.frag.spv", shader_dir),
        std::format("{}/pbr.frag.spv", shader_dir),
        std::format("{}/toon.frag.spv", shader_dir),
    };

    const rhi::VertexAttribute attributes[] = {
        {.location_ = 0, .offset_ = static_cast<std::uint32_t>(offsetof(Vertex, position_)),
         .componentCount_ = 3},
        {.location_ = 1, .offset_ = static_cast<std::uint32_t>(offsetof(Vertex, normal_)),
         .componentCount_ = 3},
        {.location_ = 2, .offset_ = static_cast<std::uint32_t>(offsetof(Vertex, uv_)),
         .componentCount_ = 2},
        {.location_ = 3, .offset_ = static_cast<std::uint32_t>(offsetof(Vertex, color_)),
         .componentCount_ = 3},
    };

    for (std::size_t model = 0; model < fragment_files.size(); ++model) {
        const std::vector<std::byte> fragment_shader =
            readBinaryFile(fragment_files[model]);
        const auto makeDesc = [&](bool blend, bool depth_write, bool cull_back) {
            rhi::PipelineDesc desc{};
            desc.vertexShader_ = vertex_shader;
            desc.fragmentShader_ = fragment_shader;
            desc.vertexLayout_ = {.stride_ = static_cast<std::uint32_t>(sizeof(Vertex)),
                                  .attributes_ = attributes};
            desc.depthTest_ = true;
            desc.depthWrite_ = depth_write;
            desc.cullBack_ = cull_back;
            desc.pushConstantSize_ = static_cast<std::uint32_t>(sizeof(PushConstants));
            desc.pushConstantsToFragment_ = true;
            desc.uniformBuffer_ = true;
            desc.texture_ = true;
            desc.blend_ = blend;
            return desc;
        };
        PipelineSet& set = pipelines_[model];
        set.opaque_ = device.createPipeline(makeDesc(false, true, true));
        // 透明物体多为薄壳（玻璃/水面）：不写深度；默认双面，单面材质走 culled 管线
        set.transparent_ = device.createPipeline(makeDesc(true, false, false));
        set.transparent_culled_ = device.createPipeline(makeDesc(true, false, true));
    }
}

void Renderer::bindPipeline(rhi::CommandList& commands, ShadingModel model, bool transparent,
                            bool double_sided) {
    const auto index = static_cast<std::size_t>(model);
    const PipelineSet& set = pipelines_[index];
    rhi::Pipeline* pipeline = nullptr;
    if (!transparent) {
        pipeline = set.opaque_.get();
    } else {
        pipeline = double_sided ? set.transparent_.get() : set.transparent_culled_.get();
    }
    commands.bindPipeline(*pipeline);
    commands.bindUniformBuffer(*frame_uniforms_[device_.frameSlot()]);
}

} // namespace ow::gfx
