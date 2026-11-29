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

Renderer::Renderer(rhi::Device& device, std::string_view shader_dir,
                   std::optional<rhi::RenderTargetFormat> scene_format)
    : device_(device), scene_format_(scene_format) {
    createPipelines(device, shader_dir);
    createShadowResources(device, shader_dir);
    white_texture_ = Texture::createSolid(device, glm::vec4{1.0f}, /*srgb=*/false);
    normal_texture_ = Texture::createSolid(device, {0.5f, 0.5f, 1.0f, 1.0f}, /*srgb=*/false);
    orm_texture_ = Texture::createSolid(device, glm::vec4{1.0f}, /*srgb=*/false);
    environment_texture_ = Texture::createSolid(device, {0.5f, 0.55f, 0.65f, 1.0f},
                                                /*srgb=*/false);
    irradiance_texture_ = Texture::createSolid(device, {0.25f, 0.28f, 0.32f, 1.0f},
                                               /*srgb=*/false);
    default_material_.albedo_ = white_texture_;
    default_material_.normal_ = normal_texture_;
    default_material_.metallic_roughness_ = orm_texture_;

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

    // 不透明 pass：深度写开，按着色模型 + 单/双面切换管线
    ShadingModel opaque_model = ShadingModel::Lambert;
    bool opaque_double_sided = false;
    bool opaque_bound = false;
    for (const DrawItem& item : opaque_items_) {
        if (!opaque_bound || item.material_->shading_ != opaque_model ||
            item.material_->double_sided_ != opaque_double_sided) {
            opaque_model = item.material_->shading_;
            opaque_double_sided = item.material_->double_sided_;
            bindPipeline(commands, opaque_model, /*transparent=*/false, opaque_double_sided);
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

void Renderer::setEnvironment(std::shared_ptr<Texture> radiance,
                              std::shared_ptr<Texture> irradiance) {
    if (radiance != nullptr) {
        environment_texture_ = std::move(radiance);
        environment_set_ = true;
    }
    if (irradiance != nullptr) {
        irradiance_texture_ = std::move(irradiance);
    }
}

void Renderer::drawSky(rhi::CommandList& commands) {
    if (sky_pipeline_ == nullptr || !environment_set_) {
        return;
    }
    commands.bindPipeline(*sky_pipeline_);
    commands.bindUniformBuffer(*frame_uniforms_[device_.frameSlot()]);
    commands.bindTexture(environment_texture_->rhiTexture(), rhi::TextureSlot::Environment);
    commands.draw(3);
}

void Renderer::uploadFrameUniforms(const Camera& camera) {
    FrameUniforms uniforms{};
    uniforms.view_projection_ = camera.projectionMatrix() * camera.viewMatrix();
    uniforms.camera_position_ = glm::vec4(camera.position(), 1.0f);
    uniforms.sun_direction_ = glm::vec4(sun_direction_, sun_intensity_);
    uniforms.sun_color_ = glm::vec4(sun_color_, 0.0f);
    uniforms.ambient_color_ = glm::vec4(ambient_, 0.0f);
    uniforms.light_view_projection_ = light_view_projection_;
    uniforms.shadow_params_ = glm::vec4(shadow_ready_ ? 1.0f : 0.0f, 0.0015f,
                                       1.0f / 2048.0f, 0.0f);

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
    push.params2_ = glm::vec4(item.material_->alpha_cutoff_, 0.0f, 0.0f, 0.0f);
    commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));

    // 材质纹理槽位：缺失时用 1x1 默认纹理（白/法线/白 ORM），着色器无需分支
    const auto bindTexture = [&](const std::shared_ptr<Texture>& texture,
                                 const std::shared_ptr<Texture>& fallback,
                                 rhi::TextureSlot slot) {
        Texture* selected = texture != nullptr ? texture.get() : fallback.get();
        commands.bindTexture(selected->rhiTexture(), slot);
    };
    bindTexture(item.material_->albedo_, white_texture_, rhi::TextureSlot::Albedo);
    bindTexture(item.material_->normal_, normal_texture_, rhi::TextureSlot::Normal);
    bindTexture(item.material_->metallic_roughness_, orm_texture_,
                rhi::TextureSlot::MetallicRoughness);
    commands.bindTexture(environment_texture_->rhiTexture(), rhi::TextureSlot::Environment);
    commands.bindTexture(irradiance_texture_->rhiTexture(), rhi::TextureSlot::Irradiance);
    if (shadow_ready_ && shadow_target_ != nullptr) {
        commands.bindTexture(*shadow_target_, rhi::TextureSlot::Shadow);
    } else {
        // 本帧未渲染阴影：绑定白色纹理（布局可采样），shader 由 shadow_params 跳过采样
        commands.bindTexture(white_texture_->rhiTexture(), rhi::TextureSlot::Shadow);
    }

    commands.bindVertexBuffer(item.mesh_->vertexBuffer());
    commands.bindIndexBuffer(item.mesh_->indexBuffer());
    commands.drawIndexed(item.mesh_->indexCount());
}

namespace {
struct ShadowPushConstants {
    glm::mat4 light_view_projection_;
    glm::mat4 model_;
};
static_assert(sizeof(ShadowPushConstants) == 128, "阴影推送常量必须为 128 字节");
} // namespace

void Renderer::createShadowResources(rhi::Device& device, std::string_view shader_dir) {
    try {
        rhi::RenderTargetDesc target_desc{};
        target_desc.size_ = {2048, 2048};
        target_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
        shadow_target_ = device.createRenderTarget(target_desc);

        const std::vector<std::byte> vertex_shader =
            readBinaryFile(std::format("{}/shadow.vert.spv", shader_dir));
        const std::vector<std::byte> fragment_shader =
            readBinaryFile(std::format("{}/shadow.frag.spv", shader_dir));
        const rhi::VertexAttribute position_attribute{
            .location_ = 0,
            .offset_ = static_cast<std::uint32_t>(offsetof(Vertex, position_)),
            .componentCount_ = 3,
        };
        rhi::PipelineDesc desc{};
        desc.vertexShader_ = vertex_shader;
        desc.fragmentShader_ = fragment_shader;
        desc.vertexLayout_ = {.stride_ = static_cast<std::uint32_t>(sizeof(Vertex)),
                              .attributes_ = std::span(&position_attribute, 1)};
        desc.depthTest_ = true;
        desc.depthWrite_ = true;
        desc.cullBack_ = true;
        desc.pushConstantSize_ = static_cast<std::uint32_t>(sizeof(ShadowPushConstants));
        desc.pushConstantsToFragment_ = false;
        desc.uniformBuffer_ = false;
        desc.texture_ = false;
        desc.blend_ = false;
        desc.color_attachment_ = false;  // 只有深度附件
        desc.sample_count_ = 1;          // 阴影贴图为单采样
        shadow_pipeline_ = device.createPipeline(desc);
        OW_LOG_INFO("阴影贴图就绪：2048x2048（定向光 PCF 3x3）");
    } catch (const std::exception& error) {
        OW_LOG_WARN("阴影初始化失败（将禁用）：{}", error.what());
        shadow_target_.reset();
        shadow_pipeline_.reset();
    }
}

void Renderer::renderShadow(rhi::CommandList& commands, const scene::Scene& scene,
                            const glm::vec3& center, float radius) {
    if (shadow_target_ == nullptr || shadow_pipeline_ == nullptr) {
        shadow_ready_ = false;
        return;
    }
    const glm::vec3 light_dir = glm::normalize(sun_direction_);
    const glm::vec3 up = std::abs(glm::dot(light_dir, glm::vec3{0.0f, 1.0f, 0.0f})) > 0.99f
                             ? glm::vec3{0.0f, 0.0f, 1.0f}
                             : glm::vec3{0.0f, 1.0f, 0.0f};
    const glm::mat4 view = glm::lookAt(center + light_dir * (radius * 2.0f), center, up);
    const glm::mat4 projection =
        glm::ortho(-radius, radius, -radius, radius, 0.1f, radius * 4.0f);
    light_view_projection_ = projection * view;

    rhi::RenderPassDesc pass{};
    pass.depth_target_ = shadow_target_.get();
    pass.clear_depth_ = true;
    commands.beginPass(pass);
    commands.bindPipeline(*shadow_pipeline_);
    scene.forEachEntity([&](life::Handle<scene::Entity>, const scene::Entity& entity) {
        if (!entity.visible()) {
            return;
        }
        const auto* mesh_component = entity.get<MeshComponent>();
        if (mesh_component == nullptr || mesh_component->mesh_ == nullptr) {
            return;
        }
        // 透明材质（水面/玻璃）不写阴影，否则会投出实心黑影
        const auto& material = mesh_component->material_;
        if (material != nullptr && material->alpha_ < 1.0f) {
            return;
        }
        const ShadowPushConstants push{light_view_projection_, entity.transform().matrix()};
        commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
        Mesh& mesh = *mesh_component->mesh_;
        commands.bindVertexBuffer(mesh.vertexBuffer());
        commands.bindIndexBuffer(mesh.indexBuffer());
        commands.drawIndexed(mesh.indexCount());
    });
    commands.endPass();
    shadow_ready_ = true;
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
            if (scene_format_.has_value()) {
                desc.color_format_ = *scene_format_;
            }
            return desc;
        };
        PipelineSet& set = pipelines_[model];
        set.opaque_ = device.createPipeline(makeDesc(false, true, true));
        // 双面不透明：模型/草叶等需要看到背面（cull none + 深度写）
        set.opaque_double_ = device.createPipeline(makeDesc(false, true, false));
        // 透明物体多为薄壳（玻璃/水面）：不写深度；默认双面，单面材质走 culled 管线
        set.transparent_ = device.createPipeline(makeDesc(true, false, false));
        set.transparent_culled_ = device.createPipeline(makeDesc(true, false, true));
    }

    // 天空：全屏三角形，读取帧 uniform 与 environment（set4）
    const std::vector<std::byte> fullscreen_vertex =
        readBinaryFile(std::format("{}/fullscreen.vert.spv", shader_dir));
    const std::vector<std::byte> sky_fragment =
        readBinaryFile(std::format("{}/sky.frag.spv", shader_dir));
    rhi::PipelineDesc sky_desc{};
    sky_desc.vertexShader_ = fullscreen_vertex;
    sky_desc.fragmentShader_ = sky_fragment;
    sky_desc.vertexLayout_ = {};
    sky_desc.depthTest_ = false;
    sky_desc.depthWrite_ = false;
    sky_desc.cullBack_ = false;
    sky_desc.uniformBuffer_ = true;
    sky_desc.texture_ = true;
    if (scene_format_.has_value()) {
        sky_desc.color_format_ = *scene_format_;
    }
    sky_pipeline_ = device.createPipeline(sky_desc);
}

void Renderer::bindPipeline(rhi::CommandList& commands, ShadingModel model, bool transparent,
                            bool double_sided) {
    const auto index = static_cast<std::size_t>(model);
    const PipelineSet& set = pipelines_[index];
    rhi::Pipeline* pipeline = nullptr;
    if (!transparent) {
        pipeline = double_sided ? set.opaque_double_.get() : set.opaque_.get();
    } else {
        pipeline = double_sided ? set.transparent_.get() : set.transparent_culled_.get();
    }
    commands.bindPipeline(*pipeline);
    commands.bindUniformBuffer(*frame_uniforms_[device_.frameSlot()]);
}

} // namespace ow::gfx
