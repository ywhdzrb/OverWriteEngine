// 硬件光追太阳阴影实现。

#include "ow/gfx/rt_shadow.hpp"

#include "ow/gfx/camera.hpp"
#include "ow/gfx/material.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/gfx/mesh_component.hpp"
#include "ow/log.hpp"
#include "ow/scene/scene.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace ow::gfx {
namespace {

std::vector<std::byte> readShaderFile(const std::string& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input.is_open()) {
        throw std::runtime_error("无法打开 SPIR-V：" + path);
    }
    const auto size = static_cast<std::size_t>(input.tellg());
    input.seekg(0);
    std::vector<std::byte> data(size);
    input.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(size));
    return data;
}

struct PushConstants {
    glm::mat4 inverse_view_projection_{1.0f};
    glm::vec4 camera_position_{0.0f};
    glm::vec4 sun_direction_{0.0f};
    glm::vec4 viewport_{0.0f};
};

static_assert(sizeof(PushConstants) == 112, "光追阴影推送常量布局与着色器一致");

bool materialIsOpaque(const std::shared_ptr<Material>& material) {
    if (material == nullptr) {
        return true;
    }
    return material->alpha_ >= 0.999f && material->alpha_cutoff_ <= 0.0f;
}

} // namespace

RtShadowPass::RtShadowPass(rhi::Device& device, std::string_view shader_dir,
                           std::uint32_t width, std::uint32_t height)
    : device_(&device), width_(std::max(width, 1U)), height_(std::max(height, 1U)) {
    supported_ = device.rayTracingSupported();

    // 输出纹理：RGBA8 storage（compute 写、材质采样），初始全白（无阴影）
    const auto createMaskTexture = [&] {
        rhi::TextureDesc desc{};
        desc.size_ = {width_, height_};
        desc.format_ = rhi::TextureFormat::Rgba8Unorm;
        desc.generateMipmaps_ = false;
        desc.storage_ = true;
        desc.address_u_ = rhi::SamplerAddressMode::ClampToEdge;
        desc.address_v_ = rhi::SamplerAddressMode::ClampToEdge;
        desc.anisotropy_ = 1.0f;
        std::vector<std::byte> white(static_cast<std::size_t>(width_) * height_ * 4U,
                                     std::byte{0xFF});
        desc.pixels_ = white;
        return device.createTexture(desc);
    };
    front_ = createMaskTexture();
    back_ = createMaskTexture();

    if (!supported_) {
        OW_LOG_WARN("硬件光追不可用：光追阴影保持关闭");
        return;
    }
    const std::string dir(shader_dir);
    const std::vector<std::byte> spirv = readShaderFile(dir + "/rt_shadow.comp.spv");
    rhi::ComputePipelineDesc pipeline_desc{};
    pipeline_desc.computeShader_ = spirv;
    pipeline_desc.storage_buffer_count_ = 0;
    pipeline_desc.storage_image_count_ = 1;
    pipeline_desc.sampled_texture_ = true;
    pipeline_desc.ray_tracing_scene_ = true;
    pipeline_desc.pushConstantSize_ = static_cast<std::uint32_t>(sizeof(PushConstants));
    pipeline_desc.max_descriptor_sets_ = 1;
    pipeline_ = device.createComputePipeline(pipeline_desc);
}

RtShadowPass::~RtShadowPass() = default;

void RtShadowPass::collectMesh(const Mesh& mesh, const glm::mat4& world) {
    const std::span<const Vertex> vertices = mesh.cpuVertices();
    const std::span<const std::uint32_t> indices = mesh.cpuIndices();
    if (vertices.empty() || indices.empty()) {
        return;
    }
    auto geometry = std::make_unique<Geometry>();
    geometry->vertices_.resize(vertices.size() * 3U);
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        const glm::vec3 position = glm::vec3(world * glm::vec4(vertices[i].position_, 1.0f));
        geometry->vertices_[i * 3U] = position.x;
        geometry->vertices_[i * 3U + 1U] = position.y;
        geometry->vertices_[i * 3U + 2U] = position.z;
    }
    geometry->indices_.assign(indices.begin(), indices.end());
    triangle_count_ += static_cast<std::uint32_t>(indices.size() / 3U);
    geometries_.push_back(std::move(geometry));
}

void RtShadowPass::build(const scene::Scene& scene) {
    geometries_.clear();
    triangle_count_ = 0;
    tlas_.reset();
    if (!supported_) {
        return;
    }
    scene.forEachEntity(
        [&](life::Handle<scene::Entity> handle, const scene::Entity& entity) {
        if (!entity.visible()) {
            return;
        }
        const MeshComponent* component = entity.get<MeshComponent>();
        if (component == nullptr) {
            return;
        }
        const glm::mat4 world = scene.worldMatrix(handle);
        if (!component->submeshes_.empty()) {
            for (const MeshComponent::SubMesh& submesh : component->submeshes_) {
                if (submesh.mesh_ != nullptr && materialIsOpaque(submesh.material_)) {
                    collectMesh(*submesh.mesh_, world);
                }
            }
            return;
        }
        if (component->mesh_ != nullptr && materialIsOpaque(component->material_)) {
            collectMesh(*component->mesh_, world);
        }
    });
    if (geometries_.empty()) {
        return;
    }
    std::vector<rhi::RayTracingInstanceDesc> instances;
    instances.reserve(geometries_.size());
    for (std::unique_ptr<Geometry>& geometry : geometries_) {
        rhi::RayTracingGeometryDesc geometry_desc{};
        geometry_desc.vertices_ = geometry->vertices_;
        geometry_desc.indices_ = geometry->indices_;
        geometry_desc.opaque_ = true;
        geometry->geometry_ = device_->createRayTracingGeometry(geometry_desc);
        rhi::RayTracingInstanceDesc instance{};
        instance.geometry_ = geometry->geometry_.get();
        instances.push_back(instance);
    }
    tlas_ = device_->createRayTracingScene();
    tlas_->update(instances);
    OW_LOG_INFO("光追阴影场景已构建：{} 个网格，{} 三角形", geometries_.size(),
                triangle_count_);
}

void RtShadowPass::render(rhi::CommandList& commands, rhi::Texture& depth,
                          const Camera& camera, const glm::vec3& sun_direction) {
    if (!supported_ || pipeline_ == nullptr || tlas_ == nullptr || back_ == nullptr) {
        return;
    }
    PushConstants push;
    const glm::mat4 view_projection = camera.projectionMatrix() * camera.viewMatrix();
    push.inverse_view_projection_ = glm::inverse(view_projection);
    push.camera_position_ = glm::vec4(camera.position(), 1.0f);
    push.sun_direction_ = glm::vec4(glm::normalize(sun_direction), 1.0f);
    push.viewport_ = glm::vec4(static_cast<float>(width_), static_cast<float>(height_),
                               0.0f, 0.0f);

    commands.bindComputePipeline(*pipeline_);
    // binding 0 = storage image，binding 1 = TLAS（storage buffer 之后），set1 = 深度
    commands.bindComputeStorageImage(*back_, 0);
    commands.bindComputeRayTracingScene(*tlas_, 1);
    commands.bindComputeTexture(depth, 1);
    commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
    commands.dispatch((width_ + 7U) / 8U, (height_ + 7U) / 8U, 1);
    commands.computeBarrier();
    std::swap(front_, back_);
}

} // namespace ow::gfx
