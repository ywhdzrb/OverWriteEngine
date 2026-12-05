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

    // 蒙皮关节矩阵缓冲：帧槽双缓冲，每槽 kSkinnedSlots 个 16KB 槽位
    {
        std::vector<std::byte> placeholder(kSkinnedSlots * kJointSlotBytes);
        for (auto& buffer : skinned_joint_buffers_) {
            rhi::BufferDesc desc{};
            desc.usage_ = rhi::BufferUsage::Uniform;
            desc.data_ = placeholder;
            desc.dynamic_ = true;
            buffer = device_.createBuffer(desc);
        }
    }

    ensureInstanceCapacity(kInstanceCapacityInitial);
    opaque_items_.reserve(256);
    transparent_items_.reserve(64);
    skinned_items_.reserve(64);
    transparent_skinned_.reserve(64);
    joint_scratch_.reserve(kMaxJoints);
    instance_keys_.reserve(256);
    instance_groups_.reserve(64);
    instance_matrices_.reserve(kInstanceCapacityInitial);
    OW_LOG_INFO("渲染器就绪：{} 后端（Lambert / PBR / Toon + 透明 pass + GPU 蒙皮）",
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
    device_.setJointBuffer(*skinned_joint_buffers_[device_.frameSlot()]);

    opaque_items_.clear();
    transparent_items_.clear();
    skinned_items_.clear();
    const glm::vec3 camera_position = camera.position();

    scene.forEachEntity([&](life::Handle<scene::Entity>, const scene::Entity& entity) {
        if (!entity.visible()) {
            return;
        }
        // 蒙皮实例：网格/骨架/动画状态由组件自带，Renderer 只读
        if (const auto* skinned = entity.get<SkinnedMeshComponent>()) {
            if (skinned->mesh_ != nullptr && skinned->model_ != nullptr) {
                SkinnedDrawItem item{};
                item.component_ = skinned;
                item.model_ = entity.transform().matrix();
                item.distance_ = glm::length(glm::vec3(item.model_[3]) - camera_position);
                const Material* material =
                    skinned->material_ != nullptr ? skinned->material_.get() : &default_material_;
                item.transparent_ = material->transparent();
                skinned_items_.push_back(item);
            }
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
        // LOD：按距离选择网格（有 LOD 链时忽略基础网格）
        if (!mesh_component->lod_meshes_.empty()) {
            const std::size_t lod = selectLod(mesh_component->lod_max_distances_, item.distance_);
            if (lod < mesh_component->lod_meshes_.size() &&
                mesh_component->lod_meshes_[lod] != nullptr) {
                item.mesh_ = mesh_component->lod_meshes_[lod].get();
            }
        }
        if (material->transparent()) {
            transparent_items_.push_back(item);
        } else {
            opaque_items_.push_back(item);
        }
    });

    // 蒙皮实例：统一分配关节槽位并上传矩阵（renderShadow 独立准备，写入相同槽位）
    prepareSkinnedJoints();

    // 实例化批次：共享网格+材质的不透明物体合并（逐实例矩阵走 binding 1）
    buildInstanceBatches();

    // 实例化批次优先（减少管线切换）
    drawInstancedBatches(commands, stats);

    // 不透明 pass：深度写开，按着色模型 + 单/双面切换管线（跳过已实例化的物体）
    ShadingModel opaque_model = ShadingModel::Lambert;
    bool opaque_double_sided = false;
    bool opaque_bound = false;
    for (std::size_t item_index = 0; item_index < opaque_items_.size(); ++item_index) {
        if (item_index < item_in_batch_.size() && item_in_batch_[item_index]) {
            continue;
        }
        const DrawItem& item = opaque_items_[item_index];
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

    // 蒙皮不透明：GPU 蒙皮顶点着色，关节矩阵按帧槽上传
    drawSkinnedItems(commands, stats);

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

    // 透明蒙皮：在普通透明之后绘制，从远到近
    drawTransparentSkinnedItems(commands, stats);

    return stats;
}

void Renderer::setInstancingEnabled(bool enabled) noexcept {
    instancing_enabled_ = enabled;
}

bool Renderer::instancingEnabled() const noexcept {
    return instancing_enabled_;
}

void Renderer::ensureInstanceCapacity(std::uint32_t instance_count) {
    if (instance_count <= instance_capacity_) {
        return;
    }
    std::uint32_t capacity = std::max(instance_capacity_, kInstanceCapacityInitial);
    while (capacity < instance_count) {
        capacity *= 2;
    }
    // 重建两个帧槽的实例缓冲；旧缓冲由 GPU 空闲时回收（帧边界外的旧引用已提交完毕）
    device_.waitIdle();
    const std::vector<std::byte> placeholder(static_cast<std::size_t>(capacity) *
                                             sizeof(glm::mat4));
    for (auto& buffer : instance_buffers_) {
        rhi::BufferDesc desc{};
        desc.usage_ = rhi::BufferUsage::Vertex;
        desc.data_ = placeholder;
        desc.dynamic_ = true;
        buffer = device_.createBuffer(desc);
    }
    instance_capacity_ = capacity;
    OW_LOG_INFO("实例缓冲扩容：{} 个实例（{} KB）", capacity,
                (capacity * sizeof(glm::mat4)) / 1024);
}

void Renderer::buildInstanceBatches() {
    instance_groups_.clear();
    item_in_batch_.assign(opaque_items_.size(), false);
    if (!instancing_enabled_ || opaque_items_.size() < 2) {
        return;
    }

    instance_keys_.clear();
    for (const DrawItem& item : opaque_items_) {
        instance_keys_.push_back(
            {reinterpret_cast<std::uintptr_t>(item.mesh_),
             reinterpret_cast<std::uintptr_t>(item.material_)});
    }
    buildInstanceGroups(instance_keys_, 2, instance_groups_);
    if (instance_groups_.empty()) {
        return;
    }

    std::size_t total = 0;
    for (const InstanceGroup& group : instance_groups_) {
        total += group.items_.size();
    }
    ensureInstanceCapacity(static_cast<std::uint32_t>(total));
    instance_matrices_.resize(total);
    std::size_t cursor = 0;
    for (InstanceGroup& group : instance_groups_) {
        group.start_ = cursor;
        for (const std::size_t item_index : group.items_) {
            instance_matrices_[cursor++] = opaque_items_[item_index].model_;
            item_in_batch_[item_index] = true;
        }
    }
    instance_buffers_[device_.frameSlot()]->updateRange(
        std::as_bytes(std::span(instance_matrices_)), 0);
}

void Renderer::drawInstancedBatches(rhi::CommandList& commands, RendererStats& stats) {
    if (instance_groups_.empty()) {
        return;
    }
    rhi::Buffer& instance_buffer = *instance_buffers_[device_.frameSlot()];
    bool pipeline_bound = false;
    ShadingModel bound_model = ShadingModel::Lambert;
    bool bound_double_sided = false;
    for (const InstanceGroup& group : instance_groups_) {
        if (group.items_.empty()) {
            continue;
        }
        const DrawItem& first = opaque_items_[group.items_.front()];
        const Material& material = *first.material_;
        if (!pipeline_bound || material.shading_ != bound_model ||
            material.double_sided_ != bound_double_sided) {
            const auto& set = instanced_pipelines_[static_cast<std::size_t>(material.shading_)];
            commands.bindPipeline(material.double_sided_ ? *set.double_ : *set.single_);
            bound_model = material.shading_;
            bound_double_sided = material.double_sided_;
            pipeline_bound = true;
        }
        commands.bindUniformBuffer(*frame_uniforms_[device_.frameSlot()]);
        commands.bindVertexBuffer(first.mesh_->vertexBuffer());
        commands.bindIndexBuffer(first.mesh_->indexBuffer());
        commands.bindInstanceBuffer(
            instance_buffer,
            static_cast<std::uint32_t>(group.start_ * sizeof(glm::mat4)));
        const PushConstants push = makePushConstants(material, glm::mat4(1.0f));
        commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
        bindMaterialTextures(commands, material);
        commands.drawIndexedInstanced(first.mesh_->indexCount(),
                                      static_cast<std::uint32_t>(group.items_.size()));
        ++stats.draw_calls_;
        stats.opaque_ += static_cast<std::uint32_t>(group.items_.size());
    }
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

Renderer::PushConstants Renderer::makePushConstants(const Material& material,
                                                    const glm::mat4& model) const {
    PushConstants push{};
    push.model_ = model;
    push.base_color_ = glm::vec4(material.base_color_, material.alpha_);
    push.params0_ = glm::vec4(material.specular_, material.shininess_, material.uv_scale_.x,
                              material.uv_scale_.y);
    // params1 的 z 槽按模型复用：PBR 存 ao，Toon 存边缘光强度
    push.params1_ = glm::vec4(
        material.metallic_, material.roughness_,
        material.shading_ == ShadingModel::Toon ? material.rim_ : material.ao_,
        material.toon_steps_);
    push.params2_ = glm::vec4(material.alpha_cutoff_, 0.0f, 0.0f, 0.0f);
    return push;
}

void Renderer::bindMaterialTextures(rhi::CommandList& commands, const Material& material) {
    // 材质纹理槽位：缺失时用 1x1 默认纹理（白/法线/白 ORM），着色器无需分支
    const auto bindTexture = [&](const std::shared_ptr<Texture>& texture,
                                 const std::shared_ptr<Texture>& fallback,
                                 rhi::TextureSlot slot) {
        Texture* selected = texture != nullptr ? texture.get() : fallback.get();
        commands.bindTexture(selected->rhiTexture(), slot);
    };
    bindTexture(material.albedo_, white_texture_, rhi::TextureSlot::Albedo);
    bindTexture(material.normal_, normal_texture_, rhi::TextureSlot::Normal);
    bindTexture(material.metallic_roughness_, orm_texture_, rhi::TextureSlot::MetallicRoughness);
    commands.bindTexture(environment_texture_->rhiTexture(), rhi::TextureSlot::Environment);
    commands.bindTexture(irradiance_texture_->rhiTexture(), rhi::TextureSlot::Irradiance);
    if (shadow_ready_ && shadow_target_ != nullptr) {
        commands.bindTexture(*shadow_target_, rhi::TextureSlot::Shadow);
    } else {
        // 本帧未渲染阴影：绑定白色纹理（布局可采样），shader 由 shadow_params 跳过采样
        commands.bindTexture(white_texture_->rhiTexture(), rhi::TextureSlot::Shadow);
    }
}

void Renderer::prepareSkinnedJoints() {
    if (skinned_items_.empty()) {
        return;
    }
    std::uint32_t slot = 0;
    for (SkinnedDrawItem& item : skinned_items_) {
        item.ready_ = false;
        if (slot >= kSkinnedSlots) {
            static bool warned = false;
            if (!warned) {
                OW_LOG_WARN("蒙皮实例超过 {} 个，超出部分本帧不绘制", kSkinnedSlots);
                warned = true;
            }
            break;
        }
        std::uint32_t offset = 0;
        if (!prepareSkinnedSlot(item, slot, offset)) {
            continue;
        }
        item.slot_ = slot;
        item.ready_ = true;
        ++slot;
    }
}

bool Renderer::prepareSkinnedSlot(const SkinnedDrawItem& item, std::uint32_t slot,
                                  std::uint32_t& offset) {
    const SkinnedMeshComponent& component = *item.component_;
    if (component.model_->skeleton_.boneCount() > kMaxJoints) {
        static bool warned = false;
        if (!warned) {
            OW_LOG_WARN("骨骼数超过 {}，蒙皮实例被跳过", kMaxJoints);
            warned = true;
        }
        return false;
    }

    const anim::Pose* pose = nullptr;
    if (component.animator_ != nullptr) {
        pose = &component.animator_->pose();
    } else {
        // 无动画：按骨骼 rest TRS 构造一次静止姿态并缓存
        const anim::Skeleton& skeleton = component.model_->skeleton_;
        if (component.rest_pose_.boneCount() != skeleton.boneCount()) {
            component.rest_pose_.resize(skeleton.boneCount());
            for (std::size_t i = 0; i < skeleton.boneCount(); ++i) {
                const anim::Bone& bone = skeleton.bone(i);
                component.rest_pose_.translation(i) = bone.rest_translation_;
                component.rest_pose_.rotation(i) = bone.rest_rotation_;
                component.rest_pose_.scale(i) = bone.rest_scale_;
            }
        }
        pose = &component.rest_pose_;
    }
    if (!anim::computeSkinningMatrices(component.model_->skeleton_, *pose, joint_scratch_)) {
        return false;
    }
    offset = slot * kJointSlotBytes;
    skinned_joint_buffers_[device_.frameSlot()]->updateRange(
        std::as_bytes(std::span(joint_scratch_)), offset);
    return true;
}

void Renderer::drawSkinnedItems(rhi::CommandList& commands, RendererStats& stats) {
    bool pipeline_bound = false;
    bool bound_double_sided = false;
    for (const SkinnedDrawItem& item : skinned_items_) {
        if (!item.ready_ || item.transparent_) {
            continue;
        }
        const Material& material = item.component_->material_ != nullptr
                                       ? *item.component_->material_
                                       : default_material_;
        const bool double_sided = material.double_sided_;
        if (!pipeline_bound || double_sided != bound_double_sided) {
            commands.bindPipeline(double_sided ? *skinned_pipeline_double_ : *skinned_pipeline_);
            pipeline_bound = true;
            bound_double_sided = double_sided;
        }
        commands.bindUniformBuffer(*frame_uniforms_[device_.frameSlot()]);
        commands.bindVertexBuffer(item.component_->mesh_->vertexBuffer());
        commands.bindIndexBuffer(item.component_->mesh_->indexBuffer());
        commands.bindJointBuffer(*skinned_joint_buffers_[device_.frameSlot()],
                                 item.slot_ * kJointSlotBytes);
        const PushConstants push = makePushConstants(material, item.model_);
        commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
        bindMaterialTextures(commands, material);
        commands.drawIndexed(item.component_->mesh_->indexCount());
        ++stats.draw_calls_;
        ++stats.opaque_;
    }
}

void Renderer::drawTransparentSkinnedItems(rhi::CommandList& commands, RendererStats& stats) {
    transparent_skinned_.clear();
    for (const SkinnedDrawItem& item : skinned_items_) {
        if (item.ready_ && item.transparent_) {
            transparent_skinned_.push_back(&item);
        }
    }
    if (transparent_skinned_.empty()) {
        return;
    }
    std::sort(transparent_skinned_.begin(), transparent_skinned_.end(),
              [](const SkinnedDrawItem* a, const SkinnedDrawItem* b) {
                  return a->distance_ > b->distance_;
              });
    bool pipeline_bound = false;
    bool bound_double_sided = true;
    for (const SkinnedDrawItem* item : transparent_skinned_) {
        const Material& material = item->component_->material_ != nullptr
                                       ? *item->component_->material_
                                       : default_material_;
        const bool double_sided = material.double_sided_;
        if (!pipeline_bound || double_sided != bound_double_sided) {
            commands.bindPipeline(double_sided ? *skinned_transparent_
                                               : *skinned_transparent_culled_);
            pipeline_bound = true;
            bound_double_sided = double_sided;
        }
        commands.bindUniformBuffer(*frame_uniforms_[device_.frameSlot()]);
        commands.bindVertexBuffer(item->component_->mesh_->vertexBuffer());
        commands.bindIndexBuffer(item->component_->mesh_->indexBuffer());
        commands.bindJointBuffer(*skinned_joint_buffers_[device_.frameSlot()],
                                 item->slot_ * kJointSlotBytes);
        const PushConstants push = makePushConstants(material, item->model_);
        commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
        bindMaterialTextures(commands, material);
        commands.drawIndexed(item->component_->mesh_->indexCount());
        ++stats.draw_calls_;
        ++stats.transparent_;
    }
}

void Renderer::drawItem(rhi::CommandList& commands, const DrawItem& item) {
    const PushConstants push = makePushConstants(*item.material_, item.model_);
    commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
    bindMaterialTextures(commands, *item.material_);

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

        // GPU 蒙皮阴影：同一深度 pass，顶点经关节矩阵变换（只取位置/关节/权重属性）
        const std::vector<std::byte> skinned_shadow_shader =
            readBinaryFile(std::format("{}/skinned_shadow.vert.spv", shader_dir));
        const rhi::VertexAttribute skinned_shadow_attributes[] = {
            {.location_ = 0,
             .offset_ = static_cast<std::uint32_t>(offsetof(SkinnedVertex, position_)),
             .componentCount_ = 3},
            {.location_ = 4,
             .offset_ = static_cast<std::uint32_t>(offsetof(SkinnedVertex, joints_)),
             .componentCount_ = 4,
             .format_ = rhi::VertexFormat::Uint},
            {.location_ = 5,
             .offset_ = static_cast<std::uint32_t>(offsetof(SkinnedVertex, weights_)),
             .componentCount_ = 4},
        };
        rhi::PipelineDesc skinned_desc{};
        skinned_desc.vertexShader_ = skinned_shadow_shader;
        skinned_desc.fragmentShader_ = fragment_shader;
        skinned_desc.vertexLayout_ = {
            .stride_ = static_cast<std::uint32_t>(sizeof(SkinnedVertex)),
            .attributes_ = skinned_shadow_attributes};
        skinned_desc.depthTest_ = true;
        skinned_desc.depthWrite_ = true;
        skinned_desc.cullBack_ = true;
        skinned_desc.pushConstantSize_ = static_cast<std::uint32_t>(sizeof(ShadowPushConstants));
        skinned_desc.uniformBuffer_ = true;
        skinned_desc.texture_ = false;
        skinned_desc.blend_ = false;
        skinned_desc.color_attachment_ = false;
        skinned_desc.sample_count_ = 1;
        skinned_shadow_pipeline_ = device.createPipeline(skinned_desc);
        OW_LOG_INFO("阴影贴图就绪：2048x2048（定向光 PCF 3x3 + 蒙皮投影）");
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
    // 蒙皮阴影需要 set0 binding1；本帧首次绑定必须发生在任何 set0 绑定之前
    device_.setJointBuffer(*skinned_joint_buffers_[device_.frameSlot()]);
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
    std::uint32_t skinned_slot = 0;
    bool bound_skinned_pipeline = false;
    scene.forEachEntity([&](life::Handle<scene::Entity>, const scene::Entity& entity) {
        if (!entity.visible()) {
            return;
        }
        // 蒙皮实例：关节矩阵走 set0 binding1，透明蒙皮不投影
        if (const auto* skinned = entity.get<SkinnedMeshComponent>()) {
            if (skinned_shadow_pipeline_ == nullptr || skinned->mesh_ == nullptr ||
                skinned->model_ == nullptr) {
                return;
            }
            const auto& material = skinned->material_;
            if (material != nullptr && material->alpha_ < 1.0f) {
                return;
            }
            if (skinned_slot >= kSkinnedSlots) {
                return;
            }
            SkinnedDrawItem item{};
            item.component_ = skinned;
            item.model_ = entity.transform().matrix();
            std::uint32_t offset = 0;
            if (!prepareSkinnedSlot(item, skinned_slot, offset)) {
                return;
            }
            if (!bound_skinned_pipeline) {
                commands.bindPipeline(*skinned_shadow_pipeline_);
                bound_skinned_pipeline = true;
            }
            commands.bindUniformBuffer(*frame_uniforms_[device_.frameSlot()]);
            commands.bindVertexBuffer(skinned->mesh_->vertexBuffer());
            commands.bindIndexBuffer(skinned->mesh_->indexBuffer());
            commands.bindJointBuffer(*skinned_joint_buffers_[device_.frameSlot()], offset);
            const ShadowPushConstants push{light_view_projection_, item.model_};
            commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
            commands.drawIndexed(skinned->mesh_->indexCount());
            ++skinned_slot;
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
        if (bound_skinned_pipeline) {
            commands.bindPipeline(*shadow_pipeline_);
            bound_skinned_pipeline = false;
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

    // GPU 蒙皮：skinned.vert + 默认 Lambert 片元（关节矩阵走 set0 binding1 动态 UBO）
    {
        const std::vector<std::byte> skinned_vertex =
            readBinaryFile(std::format("{}/skinned.vert.spv", shader_dir));
        const std::vector<std::byte> skinned_fragment =
            readBinaryFile(std::format("{}/object.frag.spv", shader_dir));
        const rhi::VertexAttribute skinned_attributes[] = {
            {.location_ = 0, .offset_ = static_cast<std::uint32_t>(offsetof(SkinnedVertex, position_)),
             .componentCount_ = 3},
            {.location_ = 1, .offset_ = static_cast<std::uint32_t>(offsetof(SkinnedVertex, normal_)),
             .componentCount_ = 3},
            {.location_ = 2, .offset_ = static_cast<std::uint32_t>(offsetof(SkinnedVertex, uv_)),
             .componentCount_ = 2},
            {.location_ = 3, .offset_ = static_cast<std::uint32_t>(offsetof(SkinnedVertex, color_)),
             .componentCount_ = 3},
            {.location_ = 4, .offset_ = static_cast<std::uint32_t>(offsetof(SkinnedVertex, joints_)),
             .componentCount_ = 4, .format_ = rhi::VertexFormat::Uint},
            {.location_ = 5, .offset_ = static_cast<std::uint32_t>(offsetof(SkinnedVertex, weights_)),
             .componentCount_ = 4},
        };
        const auto make_skinned_desc = [&](bool cull_back, bool transparent) {
            rhi::PipelineDesc desc{};
            desc.vertexShader_ = skinned_vertex;
            desc.fragmentShader_ = skinned_fragment;
            desc.vertexLayout_ = {.stride_ = static_cast<std::uint32_t>(sizeof(SkinnedVertex)),
                                  .attributes_ = skinned_attributes};
            desc.depthTest_ = true;
            desc.depthWrite_ = !transparent;
            desc.cullBack_ = cull_back;
            desc.pushConstantSize_ = static_cast<std::uint32_t>(sizeof(PushConstants));
            desc.pushConstantsToFragment_ = true;
            desc.uniformBuffer_ = true;
            desc.texture_ = true;
            desc.blend_ = transparent;
            if (scene_format_.has_value()) {
                desc.color_format_ = *scene_format_;
            }
            return desc;
        };
        skinned_pipeline_ = device.createPipeline(make_skinned_desc(true, false));
        skinned_pipeline_double_ = device.createPipeline(make_skinned_desc(false, false));
        skinned_transparent_ = device.createPipeline(make_skinned_desc(false, true));
        skinned_transparent_culled_ = device.createPipeline(make_skinned_desc(true, true));
    }

    // 实例化：顶点属性 binding 0，实例模型矩阵 4 列走 binding 1（PER_INSTANCE）
    {
        const std::vector<std::byte> instanced_vertex =
            readBinaryFile(std::format("{}/instanced.vert.spv", shader_dir));
        const std::vector<std::byte> instanced_fragment =
            readBinaryFile(std::format("{}/object.frag.spv", shader_dir));
        const rhi::VertexAttribute instanced_attributes[] = {
            {.location_ = 0,
             .offset_ = static_cast<std::uint32_t>(offsetof(Vertex, position_)),
             .componentCount_ = 3},
            {.location_ = 1,
             .offset_ = static_cast<std::uint32_t>(offsetof(Vertex, normal_)),
             .componentCount_ = 3},
            {.location_ = 2,
             .offset_ = static_cast<std::uint32_t>(offsetof(Vertex, uv_)),
             .componentCount_ = 2},
            {.location_ = 3,
             .offset_ = static_cast<std::uint32_t>(offsetof(Vertex, color_)),
             .componentCount_ = 3},
            {.location_ = 4, .offset_ = 0, .componentCount_ = 4, .binding_ = 1},
            {.location_ = 5, .offset_ = 16, .componentCount_ = 4, .binding_ = 1},
            {.location_ = 6, .offset_ = 32, .componentCount_ = 4, .binding_ = 1},
            {.location_ = 7, .offset_ = 48, .componentCount_ = 4, .binding_ = 1},
        };
        const auto make_instanced_desc = [&](bool cull_back) {
            rhi::PipelineDesc desc{};
            desc.vertexShader_ = instanced_vertex;
            desc.fragmentShader_ = instanced_fragment;
            desc.vertexLayout_ = {.stride_ = static_cast<std::uint32_t>(sizeof(Vertex)),
                                  .attributes_ = instanced_attributes,
                                  .instance_stride_ =
                                      static_cast<std::uint32_t>(sizeof(glm::mat4))};
            desc.depthTest_ = true;
            desc.depthWrite_ = true;
            desc.cullBack_ = cull_back;
            desc.pushConstantSize_ = static_cast<std::uint32_t>(sizeof(PushConstants));
            desc.pushConstantsToFragment_ = true;
            desc.uniformBuffer_ = true;
            desc.texture_ = true;
            if (scene_format_.has_value()) {
                desc.color_format_ = *scene_format_;
            }
            return desc;
        };
        for (InstancedPipelineSet& set : instanced_pipelines_) {
            set.single_ = device.createPipeline(make_instanced_desc(true));
            set.double_ = device.createPipeline(make_instanced_desc(false));
        }
    }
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
