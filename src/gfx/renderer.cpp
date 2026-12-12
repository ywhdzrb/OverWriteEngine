// 渲染器实现：着色器加载、RHI 管线创建、帧 uniform 上传与逐实体绘制。

#include "ow/gfx/renderer.hpp"

#include "ow/gfx/shadow_cascade.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <limits>
#include <numeric>
#include <fstream>
#include <map>
#include <tuple>
#include <span>
#include <stdexcept>
#include <vector>

#include "ow/gfx/camera.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/gfx/mesh_component.hpp"
#include "ow/gfx/texture.hpp"
#include "ow/gfx/particles.hpp"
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

// 蒙皮矩阵 4x4 → 3x4 压缩（48B/骨骼）：丢弃恒定的最后一行，
// 上传后 shader 用三个 vec4 行重组 mat4。这样 64KB 关节槽能放 1365 骨骼。
void packJointMatrices(std::span<const glm::mat4> matrices,
                       std::vector<glm::vec4>& out) {
    out.resize(matrices.size() * 3U);
    for (std::size_t i = 0; i < matrices.size(); ++i) {
        const glm::mat4& m = matrices[i];
        out[i * 3U + 0U] = glm::vec4(m[0][0], m[1][0], m[2][0], m[3][0]);
        out[i * 3U + 1U] = glm::vec4(m[0][1], m[1][1], m[2][1], m[3][1]);
        out[i * 3U + 2U] = glm::vec4(m[0][2], m[1][2], m[2][2], m[3][2]);
    }
}

} // namespace

namespace {

Mesh* selectSubmeshLod(const MeshComponent::SubMesh& submesh, float distance) {
    if (!submesh.lod_meshes_.empty() &&
        submesh.lod_meshes_.size() == submesh.lod_max_distances_.size()) {
        for (std::size_t i = 0; i < submesh.lod_meshes_.size(); ++i) {
            if (distance <= submesh.lod_max_distances_[i]) {
                return submesh.lod_meshes_[i].get();
            }
        }
        return submesh.lod_meshes_.back().get();
    }
    return submesh.mesh_.get();
}

// 阴影 pass 的 LOD 选择与主 pass 一致：按主相机距离选级，避免用源高模投 4 级 CSM
Mesh* selectComponentLod(const MeshComponent& component, float distance) {
    if (!component.lod_meshes_.empty() &&
        component.lod_meshes_.size() == component.lod_max_distances_.size()) {
        const std::size_t lod = selectLod(component.lod_max_distances_, distance);
        if (lod < component.lod_meshes_.size() && component.lod_meshes_[lod] != nullptr) {
            return component.lod_meshes_[lod].get();
        }
    }
    return component.mesh_.get();
}

// alpha cutoff 材质的 albedo（阴影 fragment 用其 alpha 裁剪）；nullptr = 不透明
rhi::Texture* shadowAlphaTexture(const Material* material) {
    if (material == nullptr || material->alpha_cutoff_ <= 0.0f ||
        material->albedo_ == nullptr) {
        return nullptr;
    }
    return &material->albedo_->rhiTexture();
}

} // namespace

Renderer::Renderer(rhi::Device& device, std::string_view shader_dir,
                   std::optional<rhi::RenderTargetFormat> scene_format)
    : device_(device), shader_dir_(shader_dir), scene_format_(scene_format) {
    // 帧槽资源数量必须与交换链图像数一致（每槽独立 UBO/实例缓冲）
    const std::uint32_t frame_slots = device_.frameSlotCount();
    frame_uniforms_.resize(frame_slots);
    skinned_joint_buffers_.resize(frame_slots);
    instance_buffers_.resize(frame_slots);
    particle_instance_buffers_.resize(frame_slots);
    transparent_sorted_index_buffers_.resize(frame_slots);
    transparent_instance_buffers_.resize(frame_slots);
    skinned_instance_buffers_.resize(frame_slots);
    shadow_instance_buffers_.resize(frame_slots);
    createPipelines(device, shader_dir);
    createShadowResources(device, shader_dir);
    // impostor billboard 单位 quad：位置在 XY 平面，顶点色白
    {
        const std::array<Vertex, 4> vertices = {{
            {{-0.5f, -0.5f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 1.0f}, {1.0f, 1.0f, 1.0f}},
            {{0.5f, -0.5f, 0.0f}, {0.0f, 0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 1.0f, 1.0f}},
            {{0.5f, 0.5f, 0.0f}, {0.0f, 0.0f, 1.0f}, {1.0f, 0.0f}, {1.0f, 1.0f, 1.0f}},
            {{-0.5f, 0.5f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}},
        }};
        const std::array<std::uint32_t, 6> indices = {0, 1, 2, 0, 2, 3};
        impostor_quad_ = std::make_shared<Mesh>(device_, vertices, indices);
    }
    // 粒子 billboard：单位 quad + 索引（实例缓冲提供中心/尺寸/颜色）
    {
        const std::array<ParticleVertex, 4> vertices = {{
            {{-0.5f, -0.5f}, {0.0f, 1.0f}},
            {{0.5f, -0.5f}, {1.0f, 1.0f}},
            {{0.5f, 0.5f}, {1.0f, 0.0f}},
            {{-0.5f, 0.5f}, {0.0f, 0.0f}},
        }};
        const std::array<std::uint32_t, 6> indices = {0, 1, 2, 0, 2, 3};
        rhi::BufferDesc vertex_desc{};
        vertex_desc.usage_ = rhi::BufferUsage::Vertex;
        vertex_desc.data_ = std::as_bytes(std::span(vertices));
        particle_quad_buffer_ = device_.createBuffer(vertex_desc);
        rhi::BufferDesc index_desc{};
        index_desc.usage_ = rhi::BufferUsage::Index;
        index_desc.data_ = std::as_bytes(std::span(indices));
        particle_index_buffer_ = device_.createBuffer(index_desc);
    }
    white_texture_ = Texture::createSolid(device, glm::vec4{1.0f}, /*srgb=*/false);
    normal_texture_ = Texture::createSolid(device, {0.5f, 0.5f, 1.0f, 1.0f}, /*srgb=*/false);
    orm_texture_ = Texture::createSolid(device, glm::vec4{1.0f}, /*srgb=*/false);
    black_texture_ = Texture::createSolid(device, glm::vec4{0.0f, 0.0f, 0.0f, 1.0f},
                                         /*srgb=*/false);
    // SSR 缺失时的 1x1 透明纹理（alpha=0 表示没有反射命中）
    ssr_fallback_ = Texture::createSolid(device, glm::vec4{0.0f, 0.0f, 0.0f, 0.0f},
                                         /*srgb=*/false);
    {
        // 无世界 GI 缓存时的 1x1x1 零体积
        const std::array<float, 4> zero{0.0f, 0.0f, 0.0f, 1.0f};
        rhi::TextureDesc desc{};
        desc.size_ = {1, 1};
        desc.format_ = rhi::TextureFormat::Rgba32Float;
        desc.pixels_ = std::as_bytes(std::span(zero));
        desc.volume_ = true;
        desc.depth_ = 1;
        desc.generateMipmaps_ = false;
        world_gi_fallback_ = std::make_shared<Texture>(device.createTexture(desc));
        world_gi_texture_ = world_gi_fallback_;
    }
    environment_texture_ = Texture::createSolid(device, {0.5f, 0.55f, 0.65f, 1.0f},
                                                /*srgb=*/false);
    irradiance_texture_ = Texture::createSolid(device, {0.25f, 0.28f, 0.32f, 1.0f},
                                               /*srgb=*/false);
    {
        // 默认场景 SDF：1x1x1 3D 纹理，距离 1000（AO 恒为 1，无遮蔽）
        const std::array<float, 4> far_distance{1000.0f, 1000.0f, 1000.0f, 1000.0f};
        rhi::TextureDesc desc{};
        desc.size_ = {1, 1};
        desc.format_ = rhi::TextureFormat::Rgba32Float;
        desc.pixels_ = std::as_bytes(std::span(far_distance));
        desc.volume_ = true;
        desc.depth_ = 1;
        desc.generateMipmaps_ = false;
        default_sdf_texture_ = std::make_shared<Texture>(device_.createTexture(desc));
        sdf_texture_ = default_sdf_texture_;
    }
    {
        // 默认 SDF 层索引：1x1x1 Rgba8，R=0（无纹理，回退单色 albedo）
        rhi::TextureDesc desc{};
        desc.size_ = {1, 1};
        desc.format_ = rhi::TextureFormat::Rgba8Unorm;
        const std::array<std::byte, 4> zero{std::byte{0}, std::byte{0}, std::byte{0},
                                            std::byte{0xFF}};
        desc.pixels_ = std::as_bytes(std::span(zero));
        desc.volume_ = true;
        desc.depth_ = 1;
        desc.generateMipmaps_ = false;
        default_sdf_layer_texture_ =
            std::make_shared<Texture>(device_.createTexture(desc));
        sdf_layer_texture_ = default_sdf_layer_texture_;
        // 默认 albedo 数组：1x1 两层黑（layers=2 才能创建 2D array view）
        rhi::TextureDesc array_desc{};
        array_desc.size_ = {1, 1};
        array_desc.format_ = rhi::TextureFormat::Rgba8Unorm;
        const std::array<std::byte, 8> black{std::byte{0}, std::byte{0}, std::byte{0},
                                             std::byte{0xFF}, std::byte{0}, std::byte{0},
                                             std::byte{0}, std::byte{0xFF}};
        array_desc.pixels_ = std::as_bytes(std::span(black));
        array_desc.layers_ = 2;
        array_desc.generateMipmaps_ = false;
        default_sdf_albedo_array_ =
            std::make_shared<Texture>(device_.createTexture(array_desc));
        sdf_albedo_array_ = default_sdf_albedo_array_;
        // 默认法线数组：1x1 两层平坦法线（切线空间 (0,0,1)）
        rhi::TextureDesc normal_desc{};
        normal_desc.size_ = {1, 1};
        normal_desc.format_ = rhi::TextureFormat::Rgba8Unorm;
        const std::array<std::byte, 8> flat{std::byte{128}, std::byte{128},
                                            std::byte{255}, std::byte{0xFF},
                                            std::byte{128}, std::byte{128},
                                            std::byte{255}, std::byte{0xFF}};
        normal_desc.pixels_ = std::as_bytes(std::span(flat));
        normal_desc.layers_ = 2;
        normal_desc.generateMipmaps_ = false;
        default_sdf_normal_array_ =
            std::make_shared<Texture>(device_.createTexture(normal_desc));
        sdf_normal_array_ = default_sdf_normal_array_;
    }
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
    ensureTransparentInstanceCapacity(1024);
    // GPU 剔除：compute 管线（set0 = cluster/planes/commands/count）+ 每帧槽视锥平面
    try {
        const std::vector<std::byte> code =
            readBinaryFile(std::format("{}/cluster_cull.comp.spv", shader_dir));
        rhi::ComputePipelineDesc desc{};
        desc.computeShader_ = code;
        desc.storage_buffer_count_ = 5;  // cluster/planes/commands/count/hzb
        desc.max_descriptor_sets_ = kMaxGpuClusterEntities;
        desc.pushConstantSize_ = static_cast<std::uint32_t>(sizeof(glm::mat4) * 2);
        cluster_cull_pipeline_ = device_.createComputePipeline(desc);
    } catch (...) {
        cluster_cull_pipeline_ = nullptr;  // 缺少计算着色器时回退 CPU 剔除
    }
    // cluster 遮挡剔除 HZB 生成管线（深度 → 32x32 缩减深度）
    try {
        const std::vector<std::byte> hzb_code =
            readBinaryFile(std::format("{}/hzb.comp.spv", shader_dir));
        rhi::ComputePipelineDesc hzb_desc{};
        hzb_desc.computeShader_ = hzb_code;
        hzb_desc.storage_buffer_count_ = 1;
        hzb_desc.sampled_texture_ = true;
        hzb_desc.pushConstantSize_ = static_cast<std::uint32_t>(sizeof(glm::uvec2) * 2);
        cluster_hzb_pipeline_ = device_.createComputePipeline(hzb_desc);
        std::vector<float> ones(kClusterHzbSize * kClusterHzbSize, 1.0f);
        rhi::BufferDesc hzb_buffer_desc{};
        hzb_buffer_desc.usage_ = rhi::BufferUsage::Storage;
        hzb_buffer_desc.data_ = std::as_bytes(std::span(ones));
        hzb_buffer_desc.dynamic_ = true;  // 主机初始化 1.0（无遮挡）
        cluster_hzb_buffer_ = device_.createBuffer(hzb_buffer_desc);
    } catch (...) {
        cluster_hzb_pipeline_ = nullptr;
    }
    {
        std::array<glm::vec4, 8> zero_planes{};
        cluster_planes_buffers_.resize(device_.frameSlotCount());
        for (auto& buffer : cluster_planes_buffers_) {
            rhi::BufferDesc desc{};
            desc.usage_ = rhi::BufferUsage::StorageIndirect;
            desc.data_ = std::as_bytes(std::span(zero_planes));
            desc.dynamic_ = true;
            buffer = device_.createBuffer(desc);
        }
    }
    // 探针 fallback cube：全白 1x1（无 cube 探针时绑定 set7，避免未绑定采样）
    {
        std::vector<std::byte> white_cube(6 * 4, std::byte{255});
        rhi::TextureDesc desc{};
        desc.size_ = {1, 1};
        desc.format_ = rhi::TextureFormat::Rgba8Unorm;
        desc.pixels_ = white_cube;
        desc.cube_ = true;
        desc.generateMipmaps_ = false;
        probe_fallback_cube_ = std::make_shared<Texture>(device_.createTexture(desc));
    }
    opaque_items_.reserve(256);
    transparent_items_.reserve(64);
    skinned_items_.reserve(64);
    transparent_skinned_.reserve(64);
    joint_scratch_.reserve(kMaxJoints);
    instance_keys_.reserve(256);
    instance_groups_.reserve(64);
    instance_transforms_.reserve(kInstanceCapacityInitial);
    OW_LOG_INFO("渲染器就绪：{} 后端（Lambert / PBR / Toon + 透明 pass + GPU 蒙皮）",
                device.backendName());
}

Renderer::~Renderer() = default;

bool Renderer::ensureCollectCache(const scene::Scene& scene) {
    const std::size_t scene_entity_count = scene.entityCount();
    if (scene_entity_count < kLargeSceneThreshold) {
        scene.clearChanges();  // 小场景不维护缓存，丢弃变更日志避免堆积
        collect_cache_.clear();
        collect_cache_index_.clear();
        skinned_entities_.clear();
        collect_cache_valid_ = false;
        return false;
    }
    if (collect_cache_valid_ && collect_cache_revision_ == scene.revision() &&
        collect_cache_entity_count_ == scene_entity_count) {
        scene.clearChanges();
        return true;
    }
    // 首次/清空后全量重建；其余场景按变更日志增量增删（流送挂载 5000 实体
    // 只构建 5000 项，避免百万场景每帧全量重建的 1.2-1.7s 尖峰）
    bool need_full_rebuild = !collect_cache_valid_;
    if (!need_full_rebuild) {
        for (const scene::SceneChange& change : scene.changes()) {
            if (change.type_ == scene::SceneChangeType::Cleared) {
                need_full_rebuild = true;
                break;
            }
        }
        // 变更日志缺失但修订号变化（异常路径）：保守全量重建
        if (!need_full_rebuild && scene.changes().empty()) {
            need_full_rebuild = true;
        }
    }
    if (need_full_rebuild) {
        rebuildCollectCache(scene);
    } else {
        for (const scene::SceneChange& change : scene.changes()) {
            if (change.type_ == scene::SceneChangeType::Created) {
                const scene::Entity* entity = scene.getEntity(change.handle_);
                if (entity != nullptr) {
                    appendCachedItem(*entity, change.handle_);
                }
            } else if (change.type_ == scene::SceneChangeType::Destroyed) {
                removeCachedItem(change.handle_);
            }
        }
    }
    scene.clearChanges();
    collect_cache_entity_count_ = scene_entity_count;
    collect_cache_revision_ = scene.revision();
    collect_cache_valid_ = true;
    return true;
}

glm::mat4 Renderer::worldMatrixOf(const scene::Entity& entity,
                                  life::Handle<scene::Entity> handle) const {
    return active_scene_ != nullptr ? active_scene_->worldMatrix(handle)
                                    : entity.transform().matrix();
}

void Renderer::appendCachedItem(const scene::Entity& entity,
                                life::Handle<scene::Entity> handle) {
    if (entity.get<SkinnedMeshComponent>() != nullptr) {
        skinned_entities_.push_back(handle);  // 蒙皮实体走独立路径，单独登记
        return;
    }
    const auto* mesh_component = entity.get<MeshComponent>();
    if (mesh_component == nullptr || mesh_component->mesh_ == nullptr) {
        return;
    }
    const Material* material = mesh_component->material_ != nullptr
                                   ? mesh_component->material_.get()
                                   : &default_material_;
    const glm::mat4 model = worldMatrixOf(entity, handle);
    const glm::vec3 local_center = mesh_component->mesh_->boundsCenter();
    const float local_radius = mesh_component->mesh_->boundsRadius();
    const glm::vec3 world_center = glm::vec3(model * glm::vec4(local_center, 1.0f));
    const float world_scale =
        std::max({glm::length(glm::vec3(model[0])), glm::length(glm::vec3(model[1])),
                  glm::length(glm::vec3(model[2]))});
    // 粗剔除球：以实体原点为心，半径含局部包围球中心偏移（旋转不改变距离原点的长度）
    const float coarse_radius = (local_radius + glm::length(local_center)) * world_scale;
    const scene::Transform& transform = entity.transform();
    collect_cache_index_[handle] = collect_cache_.size();
    collect_cache_.push_back(CachedItem{
        handle, &entity, mesh_component, mesh_component->mesh_.get(), material,
        transform.position_, transform.rotation_, transform.scale_,
        model, world_center, local_radius * world_scale, coarse_radius});
    // 层级实体不进入空间网格：世界位置随父级变化，簇中每帧单独用 worldMatrix 处理。
    // 根实体仍按本地位置分桶（本地 = 世界）。
    const bool has_parent =
        active_scene_ != nullptr && active_scene_->parentOf(handle).has_value();
    CachedItem& item = collect_cache_.back();
    if (!has_parent) {
        const GridKey key = cellKeyFor(transform.position_);
        GridCell& cell = static_grid_[key];
        cell.center_ = (glm::vec3(static_cast<float>(key.x_), static_cast<float>(key.y_),
                                  static_cast<float>(key.z_)) +
                        0.5f) * grid_cell_size_;
        cell.handles_.push_back(handle);
        cell.max_radius_ = std::max(cell.max_radius_, coarse_radius);
        item.cell_x_ = key.x_;
        item.cell_y_ = key.y_;
        item.cell_z_ = key.z_;
        item.gridded_ = true;
        if (!entity.isStatic()) {
            dynamic_entities_.push_back(handle);  // 每帧检查是否跨单元
        }
    } else {
        item.gridded_ = false;
        hierarchy_cached_entities_.push_back(handle);
    }
}

void Renderer::removeFromStaticGrid(const glm::vec3& position,
                                    life::Handle<scene::Entity> handle) {
    const GridKey key = cellKeyFor(position);
    const auto cell_it = static_grid_.find(key);
    if (cell_it == static_grid_.end()) {
        return;
    }
    auto& handles = cell_it->second.handles_;
    for (auto it = handles.begin(); it != handles.end(); ++it) {
        if (*it == handle) {
            *it = handles.back();
            handles.pop_back();
            break;
        }
    }
    // 重建单元扩张半径（删除低频，直接扫描剩余实体）
    float max_radius = 0.0f;
    for (const life::Handle<scene::Entity> remaining : handles) {
        const auto index_it = collect_cache_index_.find(remaining);
        if (index_it != collect_cache_index_.end()) {
            max_radius = std::max(max_radius, collect_cache_[index_it->second].coarse_radius_);
        }
    }
    cell_it->second.max_radius_ = max_radius;
}

void Renderer::removeCachedItem(life::Handle<scene::Entity> handle) {
    eraseClusterResources(handle);
    std::erase(hierarchy_cached_entities_, handle);
    for (auto it = skinned_entities_.begin(); it != skinned_entities_.end(); ++it) {
        if (*it == handle) {
            *it = skinned_entities_.back();
            skinned_entities_.pop_back();
            break;
        }
    }
    const auto it = collect_cache_index_.find(handle);
    if (it == collect_cache_index_.end()) {
        return;  // 未缓存（蒙皮/无网格实体）
    }
    const std::size_t index = it->second;
    if (collect_cache_[index].gridded_) {
        const CachedItem& removed = collect_cache_[index];
        removeFromStaticGrid(
            (glm::vec3(static_cast<float>(removed.cell_x_), static_cast<float>(removed.cell_y_),
                       static_cast<float>(removed.cell_z_)) +
             0.5f) * grid_cell_size_,
            handle);
    }
    for (auto dyn_it = dynamic_entities_.begin(); dyn_it != dynamic_entities_.end();
         ++dyn_it) {
        if (*dyn_it == handle) {
            *dyn_it = dynamic_entities_.back();
            dynamic_entities_.pop_back();
            break;
        }
    }
    collect_cache_index_.erase(it);
    const std::size_t last = collect_cache_.size() - 1;
    if (index != last) {
        collect_cache_[index] = collect_cache_[last];
        collect_cache_index_[collect_cache_[index].handle_] = index;
    }
    collect_cache_.pop_back();
}

void Renderer::updateDynamicGrid() {
    for (const life::Handle<scene::Entity> handle : dynamic_entities_) {
        const auto index_it = collect_cache_index_.find(handle);
        if (index_it == collect_cache_index_.end()) {
            continue;
        }
        CachedItem& item = collect_cache_[index_it->second];
        if (item.entity_ == nullptr) {
            continue;
        }
        const glm::vec3 position = item.entity_->transform().position_;
        const GridKey key = cellKeyFor(position);
        if (key.x_ == item.cell_x_ && key.y_ == item.cell_y_ && key.z_ == item.cell_z_) {
            continue;
        }
        // 跨单元：从旧单元迁移到新单元
        removeFromStaticGrid(
            (glm::vec3(static_cast<float>(item.cell_x_), static_cast<float>(item.cell_y_),
                       static_cast<float>(item.cell_z_)) +
             0.5f) * grid_cell_size_,
            handle);
        GridCell& cell = static_grid_[key];
        cell.center_ = (glm::vec3(static_cast<float>(key.x_), static_cast<float>(key.y_),
                                  static_cast<float>(key.z_)) +
                        0.5f) * grid_cell_size_;
        cell.handles_.push_back(handle);
        cell.max_radius_ = std::max(cell.max_radius_, item.coarse_radius_);
        item.cell_x_ = key.x_;
        item.cell_y_ = key.y_;
        item.cell_z_ = key.z_;
    }
}

void Renderer::rebuildCollectCache(const scene::Scene& scene) {
    collect_cache_.clear();
    collect_cache_index_.clear();
    hierarchy_cached_entities_.clear();
    skinned_entities_.clear();
    cluster_resources_.clear();
    static_grid_.clear();
    dynamic_entities_.clear();
    scene.forEachEntity([&](life::Handle<scene::Entity> handle, const scene::Entity& entity) {
        appendCachedItem(entity, handle);
    });
}

bool Renderer::refreshCachedItem(CachedItem& item) {
    if (item.entity_ == nullptr) {
        return false;
    }
    const MeshComponent* mesh_component = item.entity_->get<MeshComponent>();
    if (mesh_component == nullptr || mesh_component->mesh_ == nullptr) {
        return false;
    }
    const Material* material = mesh_component->material_ != nullptr
                                   ? mesh_component->material_.get()
                                   : &default_material_;
    // 快路径：组件/网格/材质均未替换
    if (mesh_component == item.mesh_component_ && mesh_component->mesh_.get() == item.mesh_ &&
        material == item.material_) {
        return true;
    }
    // 运行时替换（低频）：就地重算该实体快照，避免整表重建
    item.mesh_component_ = mesh_component;
    item.mesh_ = mesh_component->mesh_.get();
    item.material_ = material;
    const scene::Transform& transform = item.entity_->transform();
    item.position_ = transform.position_;
    item.rotation_ = transform.rotation_;
    item.scale_ = transform.scale_;
    item.model_ = worldMatrixOf(*item.entity_, item.handle_);
    const glm::vec3 local_center = mesh_component->mesh_->boundsCenter();
    const float local_radius = mesh_component->mesh_->boundsRadius();
    item.world_center_ = glm::vec3(item.model_ * glm::vec4(local_center, 1.0f));
    const float world_scale =
        std::max({glm::length(glm::vec3(item.model_[0])),
                  glm::length(glm::vec3(item.model_[1])),
                  glm::length(glm::vec3(item.model_[2]))});
    item.world_radius_ = local_radius * world_scale;
    item.coarse_radius_ = (local_radius + glm::length(local_center)) * world_scale;
    // 网格替换后单元扩张半径要跟上（只增不减，保守处理）
    if (item.gridded_) {
        const GridKey key{item.cell_x_, item.cell_y_, item.cell_z_};
        const auto cell_it = static_grid_.find(key);
        if (cell_it != static_grid_.end()) {
            cell_it->second.max_radius_ =
                std::max(cell_it->second.max_radius_, item.coarse_radius_);
        }
    }
    return true;
}

RendererStats Renderer::render(rhi::CommandList& commands, rhi::Extent2D extent,
                               const scene::Scene& scene, const Camera& camera) {
    active_scene_ = &scene;
    RendererStats stats{};
    if (extent.width_ == 0 || extent.height_ == 0) {
        // 提前返回也要清掉本帧粒子指针，避免调用方随后销毁系统留下悬垂
        particle_system_ = nullptr;
        particle_texture_ = nullptr;
        return stats;
    }

    uploadFrameUniforms(camera);
    device_.setJointBuffer(*skinned_joint_buffers_[device_.frameSlot()]);

    opaque_items_.clear();
    transparent_items_.clear();
    next_lod_tag_ = 1;
    skinned_items_.clear();
    stats.culled_ = 0;
    const glm::vec3 camera_position = camera.position();
    const Frustum view_frustum =
        Frustum::fromMatrix(camera.projectionMatrix() * camera.viewMatrix());

    // 大场景收集缓存：实体数 >= 阈值时复用实体/组件快照（场景增删后重建），
    // 每帧只做 Transform 未变检测、视锥测试与绘制项组装
    const bool large_scene = ensureCollectCache(scene);
    if (large_scene) {
        updateDynamicGrid();  // 动态实体跨单元迁移（静态实体不更新）
        // 蒙皮实体：只遍历登记列表（大场景中通常很少，避免每帧百万级全场景扫描）
        for (const life::Handle<scene::Entity> handle : skinned_entities_) {
            const scene::Entity* entity = scene.getEntity(handle);
            if (entity == nullptr || !entity->visible()) {
                continue;
            }
            const auto* skinned = entity->get<SkinnedMeshComponent>();
            if (skinned == nullptr || skinned->mesh_ == nullptr || skinned->model_ == nullptr) {
                continue;
            }
            SkinnedDrawItem item{};
            item.component_ = skinned;
            item.model_ = scene.worldMatrix(handle);
            item.distance_ = glm::length(glm::vec3(item.model_[3]) - camera_position);
            const Material* material = skinned->material_ != nullptr
                                           ? skinned->material_.get()
                                           : &default_material_;
            item.transparent_ = material->transparent();
            skinned_items_.push_back(item);
        }
        const auto process_cached_item = [&](CachedItem& cached) {
            if (!refreshCachedItem(cached)) {
                return;
            }
            if (!cached.entity_->visible()) {
                return;
            }
            const Mesh& cached_mesh = *cached.mesh_component_->mesh_;
            const scene::Transform& transform = cached.entity_->transform();
            const bool unchanged = transform.position_ == cached.position_ &&
                                   transform.rotation_ == cached.rotation_ &&
                                   transform.scale_ == cached.scale_;
            // 层级实体（!gridded_）：父级可能每帧变化或销毁，始终重算世界矩阵与
            // 剔除球并写回缓存；unchanged 快路径只适用于根实体。
            const bool hierarchical = !cached.gridded_;
            const glm::mat4 model =
                hierarchical ? scene.worldMatrix(cached.handle_)
                             : (unchanged ? cached.model_ : transform.matrix());
            const glm::vec3 world_center =
                hierarchical
                    ? glm::vec3(model * glm::vec4(cached_mesh.boundsCenter(), 1.0f))
                    : (unchanged ? cached.world_center_
                                 : glm::vec3(model * glm::vec4(cached_mesh.boundsCenter(), 1.0f)));
            const float world_scale =
                std::max({glm::length(glm::vec3(model[0])),
                          glm::length(glm::vec3(model[1])),
                          glm::length(glm::vec3(model[2]))});
            const float world_radius =
                hierarchical ? cached_mesh.boundsRadius() * world_scale : cached.world_radius_;
            const float coarse_radius =
                hierarchical
                    ? (cached_mesh.boundsRadius() +
                       glm::length(cached_mesh.boundsCenter())) * world_scale
                    : cached.coarse_radius_;
            const glm::vec3 cull_center = hierarchical ? glm::vec3(model[3])
                                                       : transform.position_;
            if (hierarchical) {
                cached.model_ = model;
                cached.world_center_ = world_center;
                cached.world_radius_ = world_radius;
                cached.coarse_radius_ = coarse_radius;
            }
            // 粗剔除：实体原点球（旋转无关），不可见实体不构造模型矩阵。
            // 静态场景尤其受益：未变检测直接复用缓存矩阵。
            if (!view_frustum.intersectsSphere(cull_center, coarse_radius)) {
                ++stats.culled_;
                return;
            }
            const float distance = glm::length(glm::vec3(model[3]) - camera_position);
            if (!view_frustum.intersectsSphere(world_center, world_radius)) {
                ++stats.culled_;
                return;
            }
            const MeshComponent* mesh_component = cached.mesh_component_;
            if (mesh_component->impostor_texture_ != nullptr &&
                distance > mesh_component->impostor_distance_) {
                DrawItem impostor{};
                impostor.handle_ = cached.handle_;
                impostor.mesh_ = impostor_quad_.get();
                impostor.material_ = cached.material_ != nullptr ? cached.material_
                                                                 : &default_material_;
                impostor.model_ = model;
                impostor.distance_ = distance;
                impostor.impostor_texture_ = mesh_component->impostor_texture_.get();
                impostor.impostor_size_ = mesh_component->impostor_size_;
                impostor.lod_tag_ =
                    reinterpret_cast<std::uintptr_t>(mesh_component) | 1U;
                opaque_items_.push_back(impostor);
                return;
            }
            if (!mesh_component->submeshes_.empty()) {
                const float sub_scale =
                    std::max({glm::length(glm::vec3(model[0])),
                              glm::length(glm::vec3(model[1])),
                              glm::length(glm::vec3(model[2]))});
                for (const MeshComponent::SubMesh& sub : mesh_component->submeshes_) {
                    Mesh* sub_mesh = selectSubmeshLod(sub, distance);
                    if (sub_mesh == nullptr) {
                        continue;
                    }
                    const glm::vec3 sub_center =
                        glm::vec3(model * glm::vec4(sub_mesh->boundsCenter(), 1.0f));
                    if (!view_frustum.intersectsSphere(
                            sub_center, sub_mesh->boundsRadius() * sub_scale)) {
                        ++stats.culled_;
                        continue;
                    }
                    if (!sub.clusters_.empty() &&
                        (sub.material_ == nullptr || !sub.material_->transparent())) {
                        DrawItem cluster_item{};
                        cluster_item.handle_ = cached.handle_;
                        cluster_item.mesh_ = sub_mesh;
                        cluster_item.material_ = sub.material_ != nullptr
                                                     ? sub.material_.get()
                                                     : &default_material_;
                        cluster_item.model_ = model;
                        cluster_item.distance_ = distance;
                        cluster_item.cluster_component_ = mesh_component;
                        cluster_item.cluster_submesh_ = &sub;
                        opaque_items_.push_back(cluster_item);
                        continue;
                    }
                    DrawItem sub_item{};
                    sub_item.handle_ = cached.handle_;
                    sub_item.mesh_ = sub_mesh;
                    sub_item.material_ =
                        sub.material_ != nullptr ? sub.material_.get() : &default_material_;
                    sub_item.model_ = model;
                    sub_item.distance_ = distance;
                    (sub_item.material_->transparent() ? transparent_items_ : opaque_items_)
                        .push_back(sub_item);
                }
                return;
            }
            DrawItem item{};
            item.handle_ = cached.handle_;
            item.mesh_ = mesh_component->mesh_.get();
            item.material_ = cached.material_;
            item.model_ = model;
            item.distance_ = distance;
            if (!mesh_component->clusters_.empty()) {
                item.cluster_component_ = mesh_component;  // 虚拟几何路径（优先于 LOD）
            }
            Mesh* second_mesh = nullptr;
            if (mesh_component->clusters_.empty() && !mesh_component->lod_meshes_.empty()) {
                const std::size_t lod =
                    selectLod(mesh_component->lod_max_distances_, item.distance_);
                if (lod < mesh_component->lod_meshes_.size() &&
                    mesh_component->lod_meshes_[lod] != nullptr) {
                    item.mesh_ = mesh_component->lod_meshes_[lod].get();
                }
                if (lod + 1 < mesh_component->lod_meshes_.size() &&
                    mesh_component->lod_meshes_[lod + 1] != nullptr &&
                    lod < mesh_component->lod_max_distances_.size() &&
                    mesh_component->lod_max_distances_[lod] > 0.0f) {
                    const float limit = mesh_component->lod_max_distances_[lod];
                    const float band = std::max(limit * 0.15f, 0.01f);
                    if (item.distance_ > limit - band) {
                        item.lod_fade_ = std::clamp(
                            (item.distance_ - (limit - band)) / band, 0.0f, 1.0f);
                        item.lod_tag_ = next_lod_tag_++;
                        second_mesh = mesh_component->lod_meshes_[lod + 1].get();
                    }
                }
            }
            if (cached.material_->transparent()) {
                transparent_items_.push_back(item);
                if (second_mesh != nullptr) {
                    DrawItem second = item;
                    second.mesh_ = second_mesh;
                    second.lod_second_ = true;
                    transparent_items_.push_back(second);
                }
            } else {
                opaque_items_.push_back(item);
                if (second_mesh != nullptr) {
                    DrawItem second = item;
                    second.mesh_ = second_mesh;
                    second.lod_second_ = true;
                    opaque_items_.push_back(second);
                }
            }
            };
    // 静态实体：只遍历相机视锥覆盖的空间网格单元
    for (auto& [grid_key, cell] : static_grid_) {
        if (!view_frustum.intersectsSphere(cell.center_, grid_cell_size_ * 0.8660254f)) {
            continue;
        }
        for (const life::Handle<scene::Entity> handle : cell.handles_) {
            const auto index_it = collect_cache_index_.find(handle);
            if (index_it != collect_cache_index_.end()) {
                process_cached_item(collect_cache_[index_it->second]);
            }
        }
    }
    // 层级实体：不进空间网格，每帧用世界矩阵处理
    for (const life::Handle<scene::Entity> handle : hierarchy_cached_entities_) {
        const auto index_it = collect_cache_index_.find(handle);
        if (index_it != collect_cache_index_.end()) {
            process_cached_item(collect_cache_[index_it->second]);
        }
    }

    } else {
        scene.forEachEntity([&](life::Handle<scene::Entity> handle, const scene::Entity& entity) {
        if (!entity.visible()) {
            return;
        }
        // 蒙皮实例：网格/骨架/动画状态由组件自带，Renderer 只读
        if (const auto* skinned = entity.get<SkinnedMeshComponent>()) {
            if (skinned->mesh_ != nullptr && skinned->model_ != nullptr) {
                SkinnedDrawItem item{};
                item.component_ = skinned;
                item.model_ = scene.worldMatrix(handle);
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
        item.handle_ = handle;
        item.mesh_ = mesh_component->mesh_.get();
        item.material_ = material;
        item.model_ = scene.worldMatrix(handle);
        // LOD/impostor 用模型原点距离；透明排序在收集后改用包围盒中心
        item.distance_ = glm::length(glm::vec3(item.model_[3]) - camera_position);
        if (mesh_component->impostor_texture_ != nullptr &&
            item.distance_ > mesh_component->impostor_distance_) {
            item.mesh_ = impostor_quad_.get();
            item.impostor_texture_ = mesh_component->impostor_texture_.get();
            item.impostor_size_ = mesh_component->impostor_size_;
            item.lod_tag_ = reinterpret_cast<std::uintptr_t>(mesh_component) | 1U;
            opaque_items_.push_back(item);
            return;
        }
        if (!mesh_component->clusters_.empty()) {
            item.cluster_component_ = mesh_component;  // 虚拟几何路径（优先于 LOD）
        }
        // LOD：按距离选择网格（有 LOD 链时忽略基础网格）。
        // 当前级上限前 15% 距离为过渡带：两级 dither 混合（近级淡出/远级淡入），
        // 过渡 item 带唯一 tag，无法参与实例化合批（实例化无法逐实例 dither）
        Mesh* second_mesh = nullptr;
        if (mesh_component->clusters_.empty() && !mesh_component->lod_meshes_.empty()) {
            const std::size_t lod = selectLod(mesh_component->lod_max_distances_, item.distance_);
            if (lod < mesh_component->lod_meshes_.size() &&
                mesh_component->lod_meshes_[lod] != nullptr) {
                item.mesh_ = mesh_component->lod_meshes_[lod].get();
            }
            if (lod + 1 < mesh_component->lod_meshes_.size() &&
                mesh_component->lod_meshes_[lod + 1] != nullptr &&
                lod < mesh_component->lod_max_distances_.size() &&
                mesh_component->lod_max_distances_[lod] > 0.0f) {
                const float limit = mesh_component->lod_max_distances_[lod];
                const float band = std::max(limit * 0.15f, 0.01f);
                if (item.distance_ > limit - band) {
                    item.lod_fade_ = std::clamp(
                        (item.distance_ - (limit - band)) / band, 0.0f, 1.0f);
                    item.lod_tag_ = next_lod_tag_++;
                    second_mesh = mesh_component->lod_meshes_[lod + 1].get();
                }
            }
        }
        // 视锥剔除：世界空间包围球（用基础网格，LOD 级形状接近，保证两级一致）
        const glm::vec3 world_center = glm::vec3(
            item.model_ * glm::vec4(mesh_component->mesh_->boundsCenter(), 1.0f));
        const float world_scale =
            std::max({glm::length(glm::vec3(item.model_[0])),
                      glm::length(glm::vec3(item.model_[1])),
                      glm::length(glm::vec3(item.model_[2]))});
        if (!view_frustum.intersectsSphere(
                world_center, mesh_component->mesh_->boundsRadius() * world_scale)) {
            ++stats.culled_;
            return;
        }
        if (!mesh_component->submeshes_.empty()) {
            const float sub_scale =
                std::max({glm::length(glm::vec3(item.model_[0])),
                          glm::length(glm::vec3(item.model_[1])),
                          glm::length(glm::vec3(item.model_[2]))});
            for (const MeshComponent::SubMesh& sub : mesh_component->submeshes_) {
                Mesh* sub_mesh = selectSubmeshLod(sub, item.distance_);
                if (sub_mesh == nullptr) {
                    continue;
                }
                const glm::vec3 sub_center = glm::vec3(
                    item.model_ * glm::vec4(sub_mesh->boundsCenter(), 1.0f));
                if (!view_frustum.intersectsSphere(sub_center,
                                                   sub_mesh->boundsRadius() * sub_scale)) {
                    ++stats.culled_;
                    continue;
                }
                if (!sub.clusters_.empty() &&
                    (sub.material_ == nullptr || !sub.material_->transparent())) {
                    DrawItem cluster_item{};
                    cluster_item.handle_ = handle;
                    cluster_item.mesh_ = sub_mesh;
                    cluster_item.material_ = sub.material_ != nullptr
                                                 ? sub.material_.get()
                                                 : &default_material_;
                    cluster_item.model_ = item.model_;
                    cluster_item.distance_ = item.distance_;
                    cluster_item.cluster_component_ = mesh_component;
                    cluster_item.cluster_submesh_ = &sub;
                    opaque_items_.push_back(cluster_item);
                    continue;
                }
                DrawItem sub_item{};
                sub_item.handle_ = handle;
                sub_item.mesh_ = sub_mesh;
                sub_item.material_ =
                    sub.material_ != nullptr ? sub.material_.get() : &default_material_;
                sub_item.model_ = item.model_;
                sub_item.distance_ = item.distance_;
                (sub_item.material_->transparent() ? transparent_items_ : opaque_items_)
                    .push_back(sub_item);
            }
            return;
        }
        if (material->transparent()) {
            transparent_items_.push_back(item);
            if (second_mesh != nullptr) {
                DrawItem second = item;
                second.mesh_ = second_mesh;
                second.lod_second_ = true;
                transparent_items_.push_back(second);
            }
        } else {
            opaque_items_.push_back(item);
            if (second_mesh != nullptr) {
                DrawItem second = item;
                second.mesh_ = second_mesh;
                second.lod_second_ = true;
                opaque_items_.push_back(second);
            }
        }
        });
    }

    // 蒙皮实例：统一分配关节槽位并上传矩阵（renderShadow 独立准备，写入相同槽位）
    // 透明排序：用包围盒中心而不是模型原点，避免几何体偏移较大的物体顺序错乱。
    for (DrawItem& item : transparent_items_) {
        if (item.mesh_ != nullptr) {
            const glm::vec3 center =
                glm::vec3(item.model_ * glm::vec4(item.mesh_->boundsCenter(), 1.0f));
            item.sort_distance_ = glm::length(center - camera_position);
        } else {
            item.sort_distance_ = item.distance_;
        }
    }
    std::sort(transparent_items_.begin(), transparent_items_.end(),
              [](const DrawItem& a, const DrawItem& b) {
                  return a.sort_distance_ > b.sort_distance_;
              });
    for (SkinnedDrawItem& item : skinned_items_) {
        const SkinnedMesh* mesh =
            item.component_ != nullptr ? item.component_->mesh_.get() : nullptr;
        if (mesh != nullptr) {
            const glm::vec3 center =
                glm::vec3(item.model_ * glm::vec4(mesh->boundsCenter(), 1.0f));
            item.sort_distance_ = glm::length(center - camera_position);
        } else {
            item.sort_distance_ = item.distance_;
        }
    }
    prepareSkinnedJoints();

    // 实例化批次：共享网格+材质的不透明物体合并（逐实例矩阵走 binding 1）
    buildInstanceBatches();

    // Toon 几何描边：先画挤出外壳（双面、不写深度），随后所有不透明本体
    // （实例化 + 逐物体）覆盖内部，只在轮廓处保留深色外壳
    if (toon_outline_pipeline_ != nullptr) {
        // 实例化 Toon 组：复用 128B 实例变换（含法线矩阵）一次绘制
        if (toon_outline_instanced_pipeline_ != nullptr) {
            for (const InstanceGroup& group : instance_groups_) {
                if (group.items_.empty()) {
                    continue;
                }
                const DrawItem& first = opaque_items_[group.items_.front()];
                if (first.material_->shading_ != ShadingModel::Toon) {
                    continue;
                }
                commands.bindPipeline(*toon_outline_instanced_pipeline_);
                commands.bindUniformBuffer(*frame_uniforms_[device_.frameSlot()]);
                commands.bindVertexBuffer(first.mesh_->vertexBuffer());
                commands.bindIndexBuffer(first.mesh_->indexBuffer());
                commands.bindInstanceBuffer(
                    *instance_buffers_[device_.frameSlot()],
                    group.start_ * static_cast<std::uint32_t>(sizeof(InstanceTransform)));
                PushConstants push = makePushConstants(*first.material_, glm::mat4(1.0f));
                push.params2_.z = first.material_->outline_width_;
                commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
                commands.drawIndexedInstanced(first.mesh_->indexCount(),
                                              static_cast<std::uint32_t>(group.items_.size()));
                ++stats.draw_calls_;
            }
        }
        // 非实例化 Toon 物品（已实例化的跳过，避免重复描边）
        bool outline_bound = false;
        for (std::size_t item_index = 0; item_index < opaque_items_.size(); ++item_index) {
            if (item_index < item_in_batch_.size() && item_in_batch_[item_index]) {
                continue;
            }
            const DrawItem& item = opaque_items_[item_index];
            if (item.cluster_component_ != nullptr) {
                continue;  // 虚拟几何阶段 1 不参与 Toon 描边
            }
            if (item.material_->shading_ != ShadingModel::Toon) {
                continue;
            }
            if (!outline_bound) {
                commands.bindPipeline(*toon_outline_pipeline_);
                commands.bindUniformBuffer(*frame_uniforms_[device_.frameSlot()]);
                outline_bound = true;
            }
            PushConstants push = makePushConstants(*item.material_, item.model_);
            push.params2_.z = item.material_->outline_width_;  // 世界单位描边宽度
            commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
            commands.bindVertexBuffer(item.mesh_->vertexBuffer());
            commands.bindIndexBuffer(item.mesh_->indexBuffer());
            commands.drawIndexed(item.mesh_->indexCount());
            ++stats.draw_calls_;
            ++stats.opaque_;
        }
    }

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
        if (item.cluster_component_ != nullptr) {
            continue;  // 虚拟几何项走 drawClusterItems
        }
        if (item.impostor_texture_ != nullptr) {
            commands.bindPipeline(*impostor_pipeline_);
            commands.bindUniformBuffer(*frame_uniforms_[device_.frameSlot()]);
            drawItem(commands, item);
            ++stats.draw_calls_;
            ++stats.opaque_;
            opaque_bound = false;
            continue;
        }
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

    // 虚拟几何：逐 cluster 视锥/遮挡剔除 + 间接绘制（不透明）
    drawClusterItems(commands, view_frustum,
                     camera.projectionMatrix() * camera.viewMatrix(), stats);

    // 蒙皮不透明：GPU 蒙皮顶点着色，关节矩阵按帧槽上传
    drawSkinnedItems(commands, stats);

    // 透明 Toon 描边：在透明混合之前画不透明黑色外壳（不写深度），
    // 透明本体随后混合覆盖内部，轮廓处保留外壳。外壳先于透明实例化批次与逐物体。
    if (toon_outline_pipeline_ != nullptr) {
        bool transparent_outline_bound = false;
        for (const DrawItem& item : transparent_items_) {
            if (item.material_->shading_ != ShadingModel::Toon) {
                continue;
            }
            if (!transparent_outline_bound) {
                commands.bindPipeline(*toon_outline_pipeline_);
                commands.bindUniformBuffer(*frame_uniforms_[device_.frameSlot()]);
                transparent_outline_bound = true;
            }
            PushConstants push = makePushConstants(*item.material_, item.model_);
            push.params2_.z = item.material_->outline_width_;
            commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
            commands.bindVertexBuffer(item.mesh_->vertexBuffer());
            commands.bindIndexBuffer(item.mesh_->indexBuffer());
            commands.drawIndexed(item.mesh_->indexCount());
            ++stats.draw_calls_;
        }
    }

    // 透明 pass：普通网格（含实例化组）与透明蒙皮统一按距离从远到近绘制，
    // 避免跨类别顺序错误；粒子仍在之后单独绘制。
    // 实例化组作为整体参与排序（组内已降序），组内项与其它项不再交错。
    collectTransparentSkinned();
    if (!transparent_items_.empty() || !transparent_skinned_.empty()) {
        transparent_sorted_index_offset_ = 0;
        // 预统计本帧排序索引总量并一次性扩容：绘制中扩容会 waitIdle 后销毁
        // 正在录制的命令缓冲已绑定的旧索引缓冲（UB/首帧黑块）。
        {
            std::uint32_t required = 0;
            for (const DrawItem& item : transparent_items_) {
                if (item.mesh_ == nullptr || item.impostor_texture_ != nullptr ||
                    item.lod_fade_ >= 0.0f || item.lod_second_ ||
                    item.mesh_->indexCount() < 6U ||
                    item.mesh_->cpuIndices().size() != item.mesh_->indexCount() ||
                    item.mesh_->cpuVertices().size() < 3U) {
                    continue;
                }
                required += item.mesh_->indexCount();
            }
            if (required > 0U) {
                ensureTransparentSortedIndexCapacity(required);
            }
        }
        transparent_units_.clear();
        std::size_t item_index = 0;
        std::size_t group_cursor = 0;
        while (item_index < transparent_items_.size()) {
            const InstanceGroup* group = nullptr;
            if (item_index < transparent_item_in_batch_.size() &&
                transparent_item_in_batch_[item_index]) {
                while (group_cursor < transparent_instance_groups_.size() &&
                       transparent_instance_groups_[group_cursor].items_.front() < item_index) {
                    ++group_cursor;
                }
                if (group_cursor < transparent_instance_groups_.size() &&
                    transparent_instance_groups_[group_cursor].items_.front() == item_index) {
                    group = &transparent_instance_groups_[group_cursor++];
                    TransparentUnit unit;
                    unit.kind_ = TransparentUnit::Kind::InstancedGroup;
                    unit.index_ = static_cast<std::size_t>(
                        group - transparent_instance_groups_.data());
                    unit.distance_ = transparent_items_[item_index].sort_distance_;
                    transparent_units_.push_back(unit);
                    item_index += group->items_.size();
                    continue;
                }
            }
            TransparentUnit unit;
            unit.kind_ = TransparentUnit::Kind::Item;
            unit.index_ = item_index;
            unit.distance_ = transparent_items_[item_index].sort_distance_;
            transparent_units_.push_back(unit);
            ++item_index;
        }
        for (std::size_t skinned_index = 0; skinned_index < transparent_skinned_.size();
             ++skinned_index) {
            TransparentUnit unit;
            unit.kind_ = TransparentUnit::Kind::Skinned;
            unit.index_ = skinned_index;
            unit.distance_ = transparent_skinned_[skinned_index]->sort_distance_;
            transparent_units_.push_back(unit);
        }
        bool sorted_by_service = false;
        if (transparent_sorter_ != nullptr && transparent_units_.size() > 1) {
            const std::size_t count = transparent_units_.size();
            transparent_sort_depths_.resize(count);
            for (std::size_t index = 0; index < count; ++index) {
                transparent_sort_depths_[index] = transparent_units_[index].distance_;
            }
            transparent_sort_order_.resize(count);
            std::iota(transparent_sort_order_.begin(), transparent_sort_order_.end(),
                      std::uint32_t{0});
            if (transparent_sorter_->sort(transparent_sort_depths_,
                                          transparent_sort_order_)) {
                // 服务返回的必须是 0..count-1 的排列；非法顺序回退 CPU，避免坏绘制
                transparent_sort_marks_.assign(count, 0);
                bool valid = true;
                for (const std::uint32_t index : transparent_sort_order_) {
                    if (index >= count || transparent_sort_marks_[index] != 0) {
                        valid = false;
                        break;
                    }
                    transparent_sort_marks_[index] = 1;
                }
                if (valid) {
                    transparent_units_reordered_.resize(count);
                    for (std::size_t index = 0; index < count; ++index) {
                        transparent_units_reordered_[index] =
                            transparent_units_[transparent_sort_order_[index]];
                    }
                    transparent_units_.swap(transparent_units_reordered_);
                    sorted_by_service = true;
                }
            }
        }
        if (!sorted_by_service) {
            std::stable_sort(
                transparent_units_.begin(), transparent_units_.end(),
                [](const TransparentUnit& left, const TransparentUnit& right) {
                    return left.distance_ > right.distance_;
                });
        }
        ShadingModel transparent_model = ShadingModel::Lambert;
        bool transparent_double_sided = true;
        bool transparent_bound = false;
        for (const TransparentUnit& unit : transparent_units_) {
            switch (unit.kind_) {
            case TransparentUnit::Kind::InstancedGroup: {
                drawTransparentInstanceGroup(commands, transparent_instance_groups_[unit.index_],
                                             stats);
                transparent_bound = false;
                break;
            }
            case TransparentUnit::Kind::Skinned: {
                drawTransparentSkinnedItem(commands, *transparent_skinned_[unit.index_], stats);
                transparent_bound = false;
                break;
            }
            case TransparentUnit::Kind::Item: {
                const DrawItem& item = transparent_items_[unit.index_];
                if (!transparent_bound || item.material_->shading_ != transparent_model ||
                    item.material_->double_sided_ != transparent_double_sided) {
                    transparent_model = item.material_->shading_;
                    transparent_double_sided = item.material_->double_sided_;
                    bindPipeline(commands, transparent_model, /*transparent=*/true,
                                 transparent_double_sided);
                    transparent_bound = true;
                }
                DrawItem sorted_item = item;
                // 逐三角形排序：只处理普通透明网格（有 CPU 索引、非 LOD 过渡/impostor）。
                // 成本随三角形数增长，超大网格建议在应用层拆分
                const bool sortable =
                    item.mesh_ != nullptr && item.impostor_texture_ == nullptr &&
                    item.lod_fade_ < 0.0f && !item.lod_second_ &&
                    item.mesh_->indexCount() >= 6U &&
                    item.mesh_->cpuIndices().size() == item.mesh_->indexCount() &&
                    item.mesh_->cpuVertices().size() >= 3U;
                if (sortable) {
                    const std::span<const Vertex> vertices = item.mesh_->cpuVertices();
                    const std::span<const std::uint32_t> indices = item.mesh_->cpuIndices();
                    const std::size_t tri_count = indices.size() / 3U;
                    const glm::vec3 eye = camera.position();
                    transparent_sort_triangles_.clear();
                    transparent_sort_triangles_.reserve(tri_count);
                    for (std::size_t tri = 0; tri < tri_count; ++tri) {
                        const glm::vec3 world0 =
                            glm::vec3(item.model_ * glm::vec4(vertices[indices[tri * 3U]].position_, 1.0f));
                        const glm::vec3 world1 =
                            glm::vec3(item.model_ * glm::vec4(vertices[indices[tri * 3U + 1U]].position_, 1.0f));
                        const glm::vec3 world2 =
                            glm::vec3(item.model_ * glm::vec4(vertices[indices[tri * 3U + 2U]].position_, 1.0f));
                        const glm::vec3 center = (world0 + world1 + world2) / 3.0f;
                        transparent_sort_triangles_.push_back(
                            {glm::length(center - eye), static_cast<std::uint32_t>(tri)});
                    }
                    stats.transparent_sorted_triangles_ +=
                        static_cast<std::uint32_t>(tri_count);
                    std::sort(transparent_sort_triangles_.begin(),
                              transparent_sort_triangles_.end(),
                              [](const auto& left, const auto& right) {
                                  return left.first > right.first;
                              });
                    transparent_sort_indices_.resize(indices.size());
                    std::size_t cursor = 0;
                    for (const auto& [distance, tri] : transparent_sort_triangles_) {
                        transparent_sort_indices_[cursor++] = indices[tri * 3U];
                        transparent_sort_indices_[cursor++] = indices[tri * 3U + 1U];
                        transparent_sort_indices_[cursor++] = indices[tri * 3U + 2U];
                    }
                    ensureTransparentSortedIndexCapacity(
                        transparent_sorted_index_offset_ +
                        static_cast<std::uint32_t>(transparent_sort_indices_.size()));
                    rhi::Buffer& sorted_buffer =
                        *transparent_sorted_index_buffers_[device_.frameSlot()];
                    sorted_buffer.updateRange(
                        std::as_bytes(std::span(transparent_sort_indices_)),
                        transparent_sorted_index_offset_ * sizeof(std::uint32_t));
                    sorted_item.index_override_ = &sorted_buffer;
                    sorted_item.index_first_ = transparent_sorted_index_offset_;
                    transparent_sorted_index_offset_ +=
                        static_cast<std::uint32_t>(transparent_sort_indices_.size());
                }
                drawItem(commands, sorted_item);
                ++stats.draw_calls_;
                ++stats.transparent_;
                break;
            }
            }
        }
    }

    // 粒子：透明之后绘制；系统由调用方每帧 update，指针只在本次 render 内有效
    if (particle_system_ != nullptr) {
        drawParticles(commands, camera, stats);
    }
    particle_system_ = nullptr;
    particle_texture_ = nullptr;
    ssr_texture_ = nullptr;

    // 记录本帧 VP 供下一帧速度缓冲/运动矢量
    previous_view_projection_ = camera.projectionMatrix() * camera.viewMatrix();
    has_previous_view_projection_ = true;
    last_stats_ = stats;
    return stats;
}

void Renderer::setParticles(const ParticleSystem& system, Texture* texture) {
    particle_system_ = &system;
    particle_texture_ = texture;
}

void Renderer::setSsrTexture(rhi::Texture* texture) {
    ssr_texture_ = texture;
}

void Renderer::setInstancingEnabled(bool enabled) noexcept {
    instancing_enabled_ = enabled;
}

bool Renderer::instancingEnabled() const noexcept {
    return instancing_enabled_;
}

Renderer::InstanceTransform Renderer::makeInstanceTransform(const glm::mat4& model) {
    InstanceTransform transform;
    transform.model_ = model;
    transform.normal_ = glm::transpose(glm::inverse(model));
    return transform;
}

void Renderer::ensureTransparentSortedIndexCapacity(std::uint32_t index_count) {
    if (index_count <= transparent_sorted_index_capacity_) {
        return;
    }
    std::uint32_t capacity = std::max(transparent_sorted_index_capacity_, 262144U);
    while (capacity < index_count) {
        capacity *= 2;
    }
    device_.waitIdle();
    const std::vector<std::byte> placeholder(
        static_cast<std::size_t>(capacity) * sizeof(std::uint32_t));
    for (auto& buffer : transparent_sorted_index_buffers_) {
        rhi::BufferDesc desc{};
        desc.usage_ = rhi::BufferUsage::Index;
        desc.data_ = placeholder;
        desc.dynamic_ = true;
        buffer = device_.createBuffer(desc);
    }
    transparent_sorted_index_capacity_ = capacity;
    OW_LOG_INFO("透明排序索引缓冲扩容：{} 个索引（{} KB）", capacity,
                (capacity * sizeof(std::uint32_t)) / 1024);
}

void Renderer::ensureParticleInstanceCapacity(std::uint32_t instance_count) {
    if (instance_count <= particle_instance_capacity_) {
        return;
    }
    std::uint32_t capacity = std::max(particle_instance_capacity_, kParticleCapacityInitial);
    while (capacity < instance_count) {
        capacity *= 2;
    }
    device_.waitIdle();
    const std::vector<std::byte> placeholder(static_cast<std::size_t>(capacity) *
                                             sizeof(ParticleInstance));
    for (auto& buffer : particle_instance_buffers_) {
        rhi::BufferDesc desc{};
        desc.usage_ = rhi::BufferUsage::Vertex;
        desc.data_ = placeholder;
        desc.dynamic_ = true;
        buffer = device_.createBuffer(desc);
    }
    particle_instance_capacity_ = capacity;
}

void Renderer::renderVelocity(rhi::CommandList& commands, rhi::RenderTarget& target,
                              const scene::Scene& scene, const Camera& camera,
                              rhi::RenderTarget* previous_depth) {
    active_scene_ = &scene;
    if (velocity_pipeline_ == nullptr) {
        return;
    }
    // 帧描述符 set0 在 renderVelocity 中首次绑定；关节 UBO 的 binding1 必须在
    // 绑定前更新，否则 render() 更新已绑定的描述符会触发验证层错误/UB。
    device_.setJointBuffer(*skinned_joint_buffers_[device_.frameSlot()]);
    if (!has_previous_view_projection_) {
        // 首帧视为相机不动：上一帧 VP = 当前 VP，速度只来自物体移动
        previous_view_projection_ = camera.projectionMatrix() * camera.viewMatrix();
        has_previous_view_projection_ = true;
    }
    // 帧 UBO 需要当前与上一帧 VP；场景 pass 会再次上传相同值
    uploadFrameUniforms(camera);

    const bool depth_test =
        previous_depth != nullptr && velocity_pipeline_depth_ != nullptr;
    rhi::RenderPassDesc pass{};
    rhi::RenderTarget* targets[] = {&target};
    pass.color_targets_ = targets;
    pass.clear_color_enabled_ = true;
    pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 0.0f};
    if (depth_test) {
        pass.depth_target_ = previous_depth;
        pass.clear_depth_ = false;  // 保留上一帧深度作为遮挡关系
    }
    commands.beginPass(pass);
    commands.bindPipeline(depth_test ? *velocity_pipeline_depth_ : *velocity_pipeline_);
    commands.bindUniformBuffer(*frame_uniforms_[device_.frameSlot()]);

    std::unordered_map<std::uint64_t, glm::mat4> current_models;
    current_models.reserve(previous_models_.size());
    scene.forEachEntity([&](life::Handle<scene::Entity> handle, const scene::Entity& entity) {
        if (!entity.visible()) {
            return;
        }
        const auto* component = entity.get<MeshComponent>();
        if (component == nullptr || component->mesh_ == nullptr) {
            return;
        }
        const Material* material = component->material_ != nullptr
                                       ? component->material_.get()
                                       : &default_material_;
        if (material->transparent()) {
            return;
        }
        const glm::mat4 model = scene.worldMatrix(handle);
        const std::uint64_t key =
            (static_cast<std::uint64_t>(handle.generation) << 32U) |
            static_cast<std::uint64_t>(handle.index);
        const auto found = previous_models_.find(key);
        const glm::mat4 previous_model =
            found != previous_models_.end() ? found->second : model;
        struct VelocityPush {
            glm::mat4 current_;
            glm::mat4 previous_;
        };
        const VelocityPush push{model, previous_model};
        commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
        commands.bindVertexBuffer(component->mesh_->vertexBuffer());
        commands.bindIndexBuffer(component->mesh_->indexBuffer());
        commands.drawIndexed(component->mesh_->indexCount());
        current_models.insert_or_assign(key, model);
    });
    // 蒙皮速度：用当前骨架近似（无骨骼历史），模型/相机运动可正确重投影。
    // bindJointBuffer 固定绑定场景关节缓冲，速度蒙皮使用其高槽位区（32..63），
    // 与场景 pass 的槽位（0..31）隔离，避免帧内互相覆盖。
    if (velocity_skinned_pipeline_ != nullptr) {
        std::uint32_t skinned_slot = kSkinnedSlots / 2U;
        scene.forEachEntity([&](life::Handle<scene::Entity> handle,
                                const scene::Entity& entity) {
            if (!entity.visible()) {
                return;
            }
            const auto* skinned = entity.get<SkinnedMeshComponent>();
            if (skinned == nullptr || skinned->mesh_ == nullptr ||
                skinned->model_ == nullptr) {
                return;
            }
            const Material* material = skinned->material_ != nullptr
                                           ? skinned->material_.get()
                                           : &default_material_;
            if (material->transparent()) {
                return;
            }
            if (skinned_slot >= kSkinnedSlots) {
                return;
            }
            const std::vector<SkeletalSkin>& skins = skinned->model_->skins_;
            const anim::Skeleton& skeleton =
                skins.empty()
                    ? skinned->model_->skeleton_
                    : skins[std::min<std::size_t>(skinned->skin_index_,
                                                  skins.size() - 1U)]
                          .skeleton_;
            if (skeleton.boneCount() > kMaxJoints) {
                return;
            }
            const anim::Pose* pose = nullptr;
            if (skinned->pose_override_ != nullptr) {
                pose = skinned->pose_override_;
            } else if (skinned->animator_ != nullptr) {
                pose = &skinned->animator_->pose();
            } else {
                if (skinned->rest_pose_.boneCount() != skeleton.boneCount() ||
                    skinned->rest_pose_skin_ != skinned->skin_index_) {
                    skinned->rest_pose_.resize(skeleton.boneCount());
                    for (std::size_t bone = 0; bone < skeleton.boneCount(); ++bone) {
                        const anim::Bone& rest = skeleton.bone(bone);
                        skinned->rest_pose_.translation(bone) = rest.rest_translation_;
                        skinned->rest_pose_.rotation(bone) = rest.rest_rotation_;
                        skinned->rest_pose_.scale(bone) = rest.rest_scale_;
                    }
                    skinned->rest_pose_skin_ = skinned->skin_index_;
                }
                pose = &skinned->rest_pose_;
            }
            if (!anim::computeSkinningMatrices(skeleton, *pose, joint_scratch_)) {
                return;
            }
            packJointMatrices(joint_scratch_, joint_upload_);
            skinned_joint_buffers_[device_.frameSlot()]->updateRange(
                std::as_bytes(std::span(joint_upload_)), skinned_slot * kJointSlotBytes);
            const glm::mat4 model = scene.worldMatrix(handle);
            const std::uint64_t key =
                (static_cast<std::uint64_t>(handle.generation) << 32U) |
                static_cast<std::uint64_t>(handle.index);
            const auto found = previous_models_.find(key);
            const glm::mat4 previous =
                found != previous_models_.end() ? found->second : model;
            struct VelocityPush {
                glm::mat4 current_;
                glm::mat4 previous_;
            };
            const VelocityPush push{model, previous};
            const bool skinned_depth_test = depth_test &&
                                            velocity_skinned_pipeline_depth_ != nullptr;
            commands.bindPipeline(skinned_depth_test ? *velocity_skinned_pipeline_depth_
                                                     : *velocity_skinned_pipeline_);
            commands.bindUniformBuffer(*frame_uniforms_[device_.frameSlot()]);
            commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
            commands.bindVertexBuffer(skinned->mesh_->vertexBuffer());
            commands.bindIndexBuffer(skinned->mesh_->indexBuffer());
            commands.bindJointBuffer(*skinned_joint_buffers_[device_.frameSlot()],
                                     skinned_slot * kJointSlotBytes);
            commands.drawIndexed(skinned->mesh_->indexCount());
            current_models.insert_or_assign(key, model);
            ++skinned_slot;
        });
    }

    commands.endPass();
    // 只保留本帧仍在绘制的组件，销毁/隐藏的实体不留下陈旧速度
    previous_models_ = std::move(current_models);
    previous_view_projection_ = camera.projectionMatrix() * camera.viewMatrix();
}

void Renderer::drawParticles(rhi::CommandList& commands, const Camera& camera,
                             RendererStats& stats) {
    if (particle_pipeline_ == nullptr || particle_system_ == nullptr) {
        return;
    }
    const auto particles = particle_system_->particles();
    if (particles.empty()) {
        return;
    }
    // 粒子实例数组复用成员缓冲，避免每帧堆分配
    auto& instances = particle_instances_scratch_;
    instances.clear();
    instances.reserve(particles.size());
    for (const Particle& particle : particles) {
        const float t =
            std::clamp(particle.age_ / std::max(particle.lifetime_, 1e-4f), 0.0f, 1.0f);
        ParticleInstance instance{};
        instance.center_ = particle.position_;
        instance.size_ = glm::mix(particle.size_start_, particle.size_end_, t);
        instance.color_ = glm::mix(particle.color_start_, particle.color_end_, t);
        instances.push_back(instance);
    }
    // 从远到近排序，保证 alpha 混合顺序一致（单个 draw call 内实例顺序即混合顺序）
    const glm::vec3 camera_position = camera.position();
    std::stable_sort(
        instances.begin(), instances.end(),
        [&camera_position](const ParticleInstance& left, const ParticleInstance& right) {
            const glm::vec3 left_offset = left.center_ - camera_position;
            const glm::vec3 right_offset = right.center_ - camera_position;
            return glm::dot(left_offset, left_offset) >
                   glm::dot(right_offset, right_offset);
        });
    ensureParticleInstanceCapacity(static_cast<std::uint32_t>(instances.size()));
    auto& instance_buffer = particle_instance_buffers_[device_.frameSlot()];
    instance_buffer->update(std::as_bytes(std::span(instances)));

    const glm::mat4 inverse_view = glm::inverse(camera.viewMatrix());
    ParticlePushConstants push{};
    push.camera_right_ = glm::vec4(glm::normalize(glm::vec3(inverse_view[0])), 0.0f);
    push.camera_up_ = glm::vec4(glm::normalize(glm::vec3(inverse_view[1])), 0.0f);
    // SDF 软粒子：只有真实场景 SDF 才启用（1x1 占位纹理距离恒为正，不淡出）
    push.sdf_bounds_min_ = glm::vec4(sdf_bounds_min_, 0.0f);
    push.sdf_bounds_size_ = glm::vec4(sdf_bounds_size_, 0.0f);
    if (sdf_texture_ != nullptr && sdf_texture_ != default_sdf_texture_) {
        push.sdf_params_ = glm::vec4(0.35f, 1.0f, 0.0f, 0.0f);
    }
    // 深度缓冲软粒子：0.5m 淡出距离；无深度纹理时 z=0 关闭
    if (particle_depth_texture_ != nullptr) {
        push.sdf_params_.z = 0.5f;
    }

    commands.bindPipeline(*particle_pipeline_);
    commands.bindUniformBuffer(*frame_uniforms_[device_.frameSlot()]);
    commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
    commands.bindTexture(particle_texture_ != nullptr ? particle_texture_->rhiTexture()
                                                      : white_texture_->rhiTexture(),
                         rhi::TextureSlot::Albedo);
    commands.bindTexture(sdf_texture_ != nullptr ? sdf_texture_->rhiTexture()
                                                 : default_sdf_texture_->rhiTexture(),
                         rhi::TextureSlot::Sdf);
    commands.bindTexture(particle_depth_texture_ != nullptr
                             ? *particle_depth_texture_
                             : white_texture_->rhiTexture(),
                         rhi::TextureSlot::SceneDepth);
    commands.bindVertexBuffer(*particle_quad_buffer_);
    commands.bindInstanceBuffer(*instance_buffer, 0);
    commands.bindIndexBuffer(*particle_index_buffer_);
    commands.drawIndexedInstanced(6, static_cast<std::uint32_t>(instances.size()));
    ++stats.draw_calls_;
    ++stats.transparent_;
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
                                             sizeof(InstanceTransform));
    for (auto& buffer : instance_buffers_) {
        rhi::BufferDesc desc{};
        desc.usage_ = rhi::BufferUsage::Vertex;
        desc.data_ = placeholder;
        desc.dynamic_ = true;
        buffer = device_.createBuffer(desc);
    }
    instance_capacity_ = capacity;
    OW_LOG_INFO("实例缓冲扩容：{} 个实例（{} KB）", capacity,
                (capacity * sizeof(InstanceTransform)) / 1024);
}

void Renderer::ensureSkinnedInstanceCapacity(std::uint32_t instance_count) {
    if (instance_count <= skinned_instance_capacity_) {
        return;
    }
    std::uint32_t capacity = std::max(skinned_instance_capacity_, kInstanceCapacityInitial);
    while (capacity < instance_count) {
        capacity *= 2;
    }
    device_.waitIdle();
    const std::vector<std::byte> placeholder(static_cast<std::size_t>(capacity) *
                                             sizeof(glm::mat4));
    for (auto& buffer : skinned_instance_buffers_) {
        rhi::BufferDesc desc{};
        desc.usage_ = rhi::BufferUsage::Vertex;
        desc.data_ = placeholder;
        desc.dynamic_ = true;
        buffer = device_.createBuffer(desc);
    }
    skinned_instance_capacity_ = capacity;
}

void Renderer::ensureTransparentInstanceCapacity(std::uint32_t instance_count) {
    if (instance_count <= transparent_instance_capacity_) {
        return;
    }
    std::uint32_t capacity = std::max(transparent_instance_capacity_, 1024U);
    while (capacity < instance_count) {
        capacity *= 2;
    }
    device_.waitIdle();
    const std::vector<std::byte> placeholder(static_cast<std::size_t>(capacity) *
                                             sizeof(InstanceTransform));
    for (auto& buffer : transparent_instance_buffers_) {
        rhi::BufferDesc desc{};
        desc.usage_ = rhi::BufferUsage::Vertex;
        desc.data_ = placeholder;
        desc.dynamic_ = true;
        buffer = device_.createBuffer(desc);
    }
    transparent_instance_capacity_ = capacity;
}

void Renderer::ensureShadowInstanceCapacity(std::uint32_t instance_count) {
    if (instance_count <= shadow_instance_capacity_) {
        return;
    }
    std::uint32_t capacity = std::max(shadow_instance_capacity_, kInstanceCapacityInitial);
    while (capacity < instance_count) {
        capacity *= 2;
    }
    device_.waitIdle();
    const std::vector<std::byte> placeholder(static_cast<std::size_t>(capacity) *
                                             sizeof(glm::mat4));
    for (auto& buffer : shadow_instance_buffers_) {
        rhi::BufferDesc desc{};
        desc.usage_ = rhi::BufferUsage::Vertex;
        desc.data_ = placeholder;
        desc.dynamic_ = true;
        buffer = device_.createBuffer(desc);
    }
    shadow_instance_capacity_ = capacity;
    OW_LOG_INFO("阴影实例缓冲扩容：{} 个实例（{} KB）", capacity,
                (capacity * sizeof(glm::mat4)) / 1024);
}

void Renderer::buildInstanceBatches() {
    // 透明实例：已按包围盒中心从远到近排序；只合并相邻同 key 项，
    // 避免跨过中间单物体造成批次整体提前/延后绘制。
    transparent_instance_groups_.clear();
    transparent_item_in_batch_.assign(transparent_items_.size(), false);
    if (instancing_enabled_ && transparent_items_.size() >= 2) {
        transparent_instance_keys_.clear();
        for (const DrawItem& item : transparent_items_) {
            transparent_instance_keys_.push_back(
                {reinterpret_cast<std::uintptr_t>(item.mesh_),
                 reinterpret_cast<std::uintptr_t>(item.material_), item.lod_tag_});
        }
        for (std::size_t i = 0; i < transparent_instance_keys_.size(); ++i) {
            const InstanceKey& key = transparent_instance_keys_[i];
            if (!transparent_instance_groups_.empty() &&
                transparent_instance_groups_.back().key_ == key) {
                transparent_instance_groups_.back().items_.push_back(i);
            } else {
                InstanceGroup group;
                group.key_ = key;
                group.items_.push_back(i);
                transparent_instance_groups_.push_back(std::move(group));
            }
        }
        // 只保留真正成批的连续段，其余回退单物体路径（原地过滤，避免每帧分配）
        transparent_instance_groups_.erase(
            std::remove_if(transparent_instance_groups_.begin(),
                           transparent_instance_groups_.end(),
                           [](const InstanceGroup& group) {
                               return group.items_.size() < 2;
                           }),
            transparent_instance_groups_.end());
        std::size_t transparent_total = 0;
        for (const InstanceGroup& group : transparent_instance_groups_) {
            transparent_total += group.items_.size();
        }
        if (transparent_total > 0) {
            ensureTransparentInstanceCapacity(
                static_cast<std::uint32_t>(transparent_total));
            transparent_instance_transforms_.resize(transparent_total);
            std::size_t cursor = 0;
            for (InstanceGroup& group : transparent_instance_groups_) {
                group.start_ = cursor;
                for (const std::size_t item_index : group.items_) {
                    transparent_instance_transforms_[cursor++] =
                        makeInstanceTransform(transparent_items_[item_index].model_);
                    transparent_item_in_batch_[item_index] = true;
                }
            }
            transparent_instance_buffers_[device_.frameSlot()]->updateRange(
                std::as_bytes(std::span(transparent_instance_transforms_)), 0);
        }
    }

    instance_groups_.clear();
    item_in_batch_.assign(opaque_items_.size(), false);
    if (!instancing_enabled_ || opaque_items_.size() < 2) {
        return;
    }

    instance_keys_.clear();
    for (const DrawItem& item : opaque_items_) {
        if (item.cluster_component_ != nullptr) {
            // 虚拟几何项不参与实例化合批（需逐 cluster 剔除），用唯一 key 占位
            instance_keys_.push_back(
                {0, reinterpret_cast<std::uintptr_t>(item.cluster_component_)});
            continue;
        }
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
    instance_transforms_.resize(total);
    std::size_t cursor = 0;
    for (InstanceGroup& group : instance_groups_) {
        group.start_ = cursor;
        for (const std::size_t item_index : group.items_) {
            instance_transforms_[cursor++] = makeInstanceTransform(opaque_items_[item_index].model_);
            item_in_batch_[item_index] = true;
        }
    }
    instance_buffers_[device_.frameSlot()]->updateRange(
        std::as_bytes(std::span(instance_transforms_)), 0);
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
            static_cast<std::uint32_t>(group.start_ * sizeof(InstanceTransform)));
        PushConstants push = makePushConstants(material, glm::mat4(1.0f));
        Texture* probe_cube = nullptr;
        if (material.shading_ == ShadingModel::Pbr) {
            probe_cube = selectProbeCube(glm::vec3(first.model_[3]));
            // w 编码：>=0 为风摆强度；-1 表示采样探针 cube（pbr.frag 以此区分）
            push.params2_.w = probe_cube != nullptr ? -1.0f : push.params2_.w;
        }
        commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
        bindMaterialTextures(commands, material);
        if (material.shading_ == ShadingModel::Pbr) {
            commands.bindTexture(probe_cube != nullptr ? probe_cube->rhiTexture()
                                                       : probe_fallback_cube_->rhiTexture(),
                                 rhi::TextureSlot::Probe);
        }
        if (!environment_probes_.empty()) {
            const auto [radiance, irradiance] =
                selectEnvironment(glm::vec3(first.model_[3]));
            if (radiance != nullptr) {
                commands.bindTexture(radiance->rhiTexture(), rhi::TextureSlot::Environment);
            }
            if (irradiance != nullptr) {
                commands.bindTexture(irradiance->rhiTexture(), rhi::TextureSlot::Irradiance);
            }
        }
        commands.drawIndexedInstanced(first.mesh_->indexCount(),
                                      static_cast<std::uint32_t>(group.items_.size()));
        ++stats.draw_calls_;
        stats.opaque_ += static_cast<std::uint32_t>(group.items_.size());
    }
}

void Renderer::drawTransparentInstanceGroup(rhi::CommandList& commands,
                                            const InstanceGroup& group,
                                            RendererStats& stats) {
    if (group.items_.empty()) {
        return;
    }
    rhi::Buffer& instance_buffer = *transparent_instance_buffers_[device_.frameSlot()];
    const DrawItem& first = transparent_items_[group.items_.front()];
    const Material& material = *first.material_;
    const auto& set = instanced_pipelines_[static_cast<std::size_t>(material.shading_)];
    commands.bindPipeline(material.double_sided_ ? *set.transparent_
                                                 : *set.transparent_culled_);
    commands.bindUniformBuffer(*frame_uniforms_[device_.frameSlot()]);
    commands.bindVertexBuffer(first.mesh_->vertexBuffer());
    commands.bindIndexBuffer(first.mesh_->indexBuffer());
    commands.bindInstanceBuffer(
        instance_buffer,
        static_cast<std::uint32_t>(group.start_ * sizeof(InstanceTransform)));
    PushConstants push = makePushConstants(material, glm::mat4(1.0f));
    Texture* probe_cube = nullptr;
    if (material.shading_ == ShadingModel::Pbr) {
        probe_cube = selectProbeCube(glm::vec3(first.model_[3]));
        // w 编码：>=0 为风摆强度；-1 表示采样探针 cube（pbr.frag 以此区分）
        push.params2_.w = probe_cube != nullptr ? -1.0f : push.params2_.w;
    }
    commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
    bindMaterialTextures(commands, material);
    if (material.shading_ == ShadingModel::Pbr) {
        commands.bindTexture(probe_cube != nullptr ? probe_cube->rhiTexture()
                                                   : probe_fallback_cube_->rhiTexture(),
                             rhi::TextureSlot::Probe);
    }
    if (!environment_probes_.empty()) {
        const auto [radiance, irradiance] = selectEnvironment(glm::vec3(first.model_[3]));
        if (radiance != nullptr) {
            commands.bindTexture(radiance->rhiTexture(), rhi::TextureSlot::Environment);
        }
        if (irradiance != nullptr) {
            commands.bindTexture(irradiance->rhiTexture(), rhi::TextureSlot::Irradiance);
        }
    }
    commands.drawIndexedInstanced(first.mesh_->indexCount(),
                                  static_cast<std::uint32_t>(group.items_.size()));
    ++stats.draw_calls_;
    stats.transparent_ += static_cast<std::uint32_t>(group.items_.size());
}

void Renderer::setSunDirection(const glm::vec3& direction) noexcept {
    const float length = glm::length(direction);
    sun_direction_ = length > 1e-6f ? direction / length : glm::vec3{0.0f, 1.0f, 0.0f};
}

void Renderer::setTime(float seconds) noexcept {
    time_seconds_ = seconds;
}

void Renderer::setFog(const glm::vec3& color, float density, float height_falloff,
                      float start) noexcept {
    fog_color_ = color;
    fog_density_ = std::max(density, 0.0f);
    fog_height_falloff_ = std::max(height_falloff, 0.0f);
    fog_start_ = std::max(start, 0.0f);
}

float Renderer::time() const noexcept {
    return time_seconds_;
}

void Renderer::setShadowDistance(float distance) {
    shadow_distance_ = std::max(distance, 1.0f);
}

float Renderer::shadowDistance() const noexcept {
    return shadow_distance_;
}

void Renderer::setShadowResolution(std::uint32_t cascade_resolution) {
    cascade_resolution = std::clamp(cascade_resolution, 512U, 4096U);
    cascade_resolution = (cascade_resolution + 1U) & ~1U;
    if (cascade_resolution == shadow_cascade_resolution_) {
        return;
    }
    device_.waitIdle();
    shadow_cascade_resolution_ = cascade_resolution;
    shadow_atlas_size_ = cascade_resolution * 2U;
    shadow_ready_ = false;
    if (shadow_resources_ready_) {
        createShadowResources(device_, shader_dir_);
    }
}

glm::vec4 Renderer::cascadeSplits() const noexcept {
    return cascade_splits_;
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

void Renderer::setPointLights(std::span<const PointLight> lights) {
    point_light_count_ = std::min(lights.size(), kMaxPointLights);
    for (std::size_t i = 0; i < point_light_count_; ++i) {
        point_lights_[i] = lights[i];
    }
}

void Renderer::clearPointLights() noexcept {
    point_light_count_ = 0;
}

std::span<const Renderer::PointLight> Renderer::pointLights() const noexcept {
    return std::span(point_lights_.data(), point_light_count_);
}

void Renderer::setEnvironment(std::shared_ptr<Texture> radiance,
                              std::shared_ptr<Texture> irradiance,
                              std::shared_ptr<Texture> prefiltered) {
    if (radiance != nullptr) {
        environment_texture_ = std::move(radiance);
        environment_set_ = true;
    }
    if (irradiance != nullptr) {
        irradiance_texture_ = std::move(irradiance);
    }
    prefiltered_environment_texture_ = std::move(prefiltered);
}

void Renderer::addEnvironmentProbe(EnvironmentProbe probe) {
    if (probe.radiance_ == nullptr) {
        return;
    }
    environment_probes_.push_back(std::move(probe));
}

void Renderer::clearEnvironmentProbes() {
    environment_probes_.clear();
}

std::size_t Renderer::environmentProbeCount() const noexcept {
    return environment_probes_.size();
}

std::pair<Texture*, Texture*> Renderer::selectEnvironment(
    const glm::vec3& world_position) const noexcept {
    Texture* radiance = environment_texture_.get();
    Texture* irradiance = irradiance_texture_.get();
    float best_distance = std::numeric_limits<float>::max();
    for (const EnvironmentProbe& probe : environment_probes_) {
        if (probe.cube_) {
            continue;  // cube 探针走 set7，不覆盖 equirect 槽位
        }
        const float distance = glm::length(probe.position_ - world_position);
        if (distance > probe.radius_ || distance >= best_distance) {
            continue;
        }
        best_distance = distance;
        radiance = probe.radiance_.get();
        irradiance = probe.irradiance_ != nullptr ? probe.irradiance_.get()
                                                  : probe.radiance_.get();
    }
    return {radiance, irradiance};
}

Texture* Renderer::selectProbeCube(const glm::vec3& world_position) const noexcept {
    float best_distance = std::numeric_limits<float>::max();
    Texture* result = nullptr;
    for (const EnvironmentProbe& probe : environment_probes_) {
        if (!probe.cube_ || probe.radiance_ == nullptr) {
            continue;
        }
        const float distance = glm::length(probe.position_ - world_position);
        if (distance > probe.radius_ || distance >= best_distance) {
            continue;
        }
        best_distance = distance;
        result = probe.radiance_.get();
    }
    return result;
}

std::shared_ptr<Texture> Renderer::captureEnvironmentProbe(
    const scene::Scene& capture_scene, const glm::vec3& position,
    rhi::RenderTarget& color_target, rhi::RenderTarget& depth_target,
    std::uint32_t face_size) {
    (void)color_target;  // 面目标直接渲染到 cube（color 参数保留以兼容调用方接口）
    // cube 格式与场景管线一致（面渲染附件必须匹配管线 color_format_）
    rhi::TextureFormat capture_format = rhi::TextureFormat::Rgba8Srgb;
    if (scene_format_.has_value()) {
        switch (*scene_format_) {
        case rhi::RenderTargetFormat::Bgra8Srgb:
        case rhi::RenderTargetFormat::Bgra8Unorm:
            capture_format = rhi::TextureFormat::Bgra8Srgb;
            break;
        default:
            break;
        }
    }
    rhi::TextureDesc cube_desc{};
    cube_desc.size_ = {face_size, face_size};
    cube_desc.format_ = capture_format;
    cube_desc.generateMipmaps_ = true;  // 粗糙度预过滤用完整 mip 链
    cube_desc.cube_ = true;
    auto cube = device_.createTexture(cube_desc);

    const glm::vec3 forwards[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0},
                                   {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    const glm::vec3 ups[6] = {{0, 1, 0}, {0, 1, 0}, {0, 0, 1},
                              {0, 0, -1}, {0, 1, 0}, {0, 1, 0}};
    for (int face = 0; face < 6; ++face) {
        Camera camera;
        camera.setPerspective(90.0f, 0.1f, 1000.0f);
        camera.setAspectRatio(1.0f);
        camera.setPosition(position);
        camera.setTarget(position + forwards[face]);
        camera.setUp(ups[face]);
        device_.beginFrame();
        const auto face_target = device_.createCubeRenderTargetFace(*cube, face);
        rhi::RenderTarget* targets[] = {face_target.get()};
        rhi::RenderPassDesc pass{};
        pass.color_targets_ = targets;
        pass.depth_target_ = &depth_target;
        pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
        device_.commandList().beginPass(pass);
        (void)render(device_.commandList(), {face_size, face_size}, capture_scene, camera);
        device_.commandList().endPass();
        device_.endFrame();
        device_.waitIdle();
    }
    auto source_cube = std::make_shared<Texture>(std::move(cube));
    // 先把源 cube 的全部 mip 变成 SHADER_READ（采样 LOD0；同时作为管线缺失时的回退）
    device_.generateMipmaps(source_cube->rhiTexture());
    device_.waitIdle();
    rhi::Pipeline* prefilter_pipeline =
        capture_format == rhi::TextureFormat::Bgra8Srgb
            ? probe_prefilter_bgra_pipeline_.get()
            : probe_prefilter_rgba_pipeline_.get();
    if (prefilter_pipeline == nullptr) {
        return source_cube;
    }

    // 目标 cube：mip 由 GGX 预过滤逐面渲染，不再调用 generateMipmaps
    rhi::TextureDesc filtered_desc = cube_desc;
    auto filtered_cube = device_.createTexture(filtered_desc);
    const std::uint32_t mip_levels =
        static_cast<std::uint32_t>(std::floor(std::log2(
            static_cast<float>(std::max(face_size, 1U))))) + 1U;
    struct PrefilterPush {
        float roughness_;
        std::uint32_t face_;
        float padding_[2];
    };
    device_.beginFrame();
    for (std::uint32_t level = 0; level < mip_levels; ++level) {
        const std::uint32_t extent = std::max(face_size >> level, 1U);
        const float roughness =
            mip_levels > 1 ? static_cast<float>(level) / static_cast<float>(mip_levels - 1)
                           : 0.0f;
        for (std::uint32_t face = 0; face < 6; ++face) {
            const auto target =
                device_.createCubeRenderTargetFaceMip(*filtered_cube, face, level,
                                                      {extent, extent});
            rhi::RenderTarget* targets[] = {target.get()};
            rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f,
                                 .alpha_ = 1.0f};
            device_.commandList().beginPass(pass);
            device_.commandList().bindPipeline(*prefilter_pipeline);
            device_.commandList().bindTexture(source_cube->rhiTexture(),
                                              rhi::TextureSlot::Albedo);
            const PrefilterPush push{roughness, face, {0.0f, 0.0f}};
            device_.commandList().pushConstants(&push, sizeof(push));
            device_.commandList().draw(3);
            device_.commandList().endPass();
        }
    }
    device_.endFrame();
    device_.waitIdle();
    return std::make_shared<Texture>(std::move(filtered_cube));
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
    // sun_color.w 复用为时间（秒），供顶点风摆采样（sun_color.rgb 不受影响）
    uniforms.sun_color_ = glm::vec4(sun_color_, time_seconds_);
    uniforms.ambient_color_ = glm::vec4(ambient_, 0.0f);
    uniforms.light_view_projections_ = cascade_matrices_;
    uniforms.shadow_params_ = glm::vec4(shadow_ready_ ? 1.0f : 0.0f, 0.0015f,
                                       1.0f / static_cast<float>(shadow_atlas_size_),
                                       static_cast<float>(kCascadeCount));
    uniforms.cascade_splits_ = cascade_splits_;
    uniforms.sdf_bounds_min_ = glm::vec4(sdf_bounds_min_, 0.0f);
    uniforms.sdf_bounds_size_ = glm::vec4(sdf_bounds_size_, 0.0f);
    // 有累积 GI 纹理时关闭每像素 SDF 间接光，避免与屏幕空间 GI 重复计能；
    // y = 场景 SDF 是否可用（供 PBR 的 SDF 镜面反射使用，1x1 回退纹理时为 0）
    uniforms.gi_params_ = glm::vec4(gi_texture_ != nullptr ? 0.0f : 1.0f,
                                    sdf_texture_ != default_sdf_texture_ ? 1.0f : 0.0f,
                                    0.0f, 0.0f);
    uniforms.world_gi_bounds_min_ = glm::vec4(world_gi_bounds_min_, 0.0f);
    uniforms.world_gi_bounds_size_ = glm::vec4(world_gi_bounds_size_, 0.0f);
    uniforms.point_light_count_ = glm::vec4(static_cast<float>(point_light_count_), 0.0f, 0.0f,
                                           0.0f);
    for (std::size_t i = 0; i < point_light_count_; ++i) {
        const PointLight& light = point_lights_[i];
        uniforms.point_lights_[i * 4] =
            glm::vec4(light.position_, std::max(light.radius_, 0.01f));
        uniforms.point_lights_[i * 4 + 1] =
            glm::vec4(light.color_, std::max(light.intensity_, 0.0f));
        const float length = glm::length(light.direction_);
        const glm::vec3 direction =
            length > 1e-6f ? light.direction_ / length : glm::vec3(0.0f, -1.0f, 0.0f);
        const float cos_outer =
            light.spot_angle_degrees_ > 0.0f
                ? std::cos(glm::radians(std::min(light.spot_angle_degrees_, 179.0f)))
                : -1.0f;
        uniforms.point_lights_[i * 4 + 2] = glm::vec4(direction, cos_outer);
        uniforms.point_lights_[i * 4 + 3] =
            glm::vec4(light.cast_shadow_ ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
    }
    uniforms.environment_params_ =
        glm::vec4(prefiltered_environment_texture_ != nullptr ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
    uniforms.fog_color_ = glm::vec4(fog_color_, 1.0f);
    uniforms.fog_params_ =
        glm::vec4(fog_density_, 0.0f, fog_height_falloff_, fog_start_);
    uniforms.previous_view_projection_ = previous_view_projection_;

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
    // w 槽：Toon 用 toon_steps；Lambert 地形用 splat 开关（1 = 三层混合）
    const float params1_w = material.shading_ == ShadingModel::Toon
                                ? material.toon_steps_
                                : (material.terrain_splat_ ? 1.0f : 0.0f);
    push.params1_ = glm::vec4(
        material.metallic_, material.roughness_,
        material.shading_ == ShadingModel::Toon ? material.rim_ : material.ao_, params1_w);
    // y = PBR 反射强度（reflectivity，pbr.frag 使用）；z = LOD 过渡进度（<0 禁用，
    // 远级用 -1-fade 编码）；w = 顶点风摆强度（>=0）。
    // 探针采样在绘制时把 w 覆盖为 -1：pbr.frag 用负值区分探针，避免挤占风摆参数。
    push.params2_ = glm::vec4(material.alpha_cutoff_, material.reflectivity_, -3.0f,
                              glm::max(material.wind_strength_, 0.0f));
    return push;
}

Texture* Renderer::emissionTextureFor(const glm::vec3& emission) {
    for (EmissionTextureEntry& entry : emission_textures_) {
        if (entry.color_ == emission) {
            return entry.texture_.get();
        }
    }
    const std::array<float, 4> pixels = {emission.r, emission.g, emission.b, 1.0f};
    rhi::TextureDesc desc{};
    desc.size_ = {1, 1};
    desc.format_ = rhi::TextureFormat::Rgba32Float;
    desc.pixels_ = std::as_bytes(std::span(pixels));
    auto texture = std::make_shared<Texture>(device_.createTexture(desc));
    emission_textures_.push_back({emission, texture});
    return texture.get();
}

void Renderer::setWorldGi(std::shared_ptr<Texture> texture, const glm::vec3& bounds_min,
                          const glm::vec3& bounds_size) {
    world_gi_texture_ = texture != nullptr ? std::move(texture) : world_gi_fallback_;
    world_gi_bounds_min_ = bounds_min;
    world_gi_bounds_size_ = bounds_size;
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
    // 地形 splat 层（未启用时绑定白纹理，保持槽位有效）
    bindTexture(material.layer1_, white_texture_, rhi::TextureSlot::Layer1);
    bindTexture(material.layer2_, white_texture_, rhi::TextureSlot::Layer2);
    bindTexture(material.splat_map_, white_texture_, rhi::TextureSlot::SplatMap);
    // 自发光：贴图优先；无贴图时用 Material::emission_ 生成 1×1 HDR 纹理
    commands.bindTexture(
        shadow_mask_texture_ != nullptr ? *shadow_mask_texture_ : white_texture_->rhiTexture(),
        rhi::TextureSlot::ShadowMask);
    commands.bindTexture(sdf_layer_texture_->rhiTexture(), rhi::TextureSlot::SdfLayer);
    commands.bindTexture(sdf_albedo_array_->rhiTexture(),
                         rhi::TextureSlot::SdfAlbedoArray);
    commands.bindTexture(sdf_normal_array_->rhiTexture(),
                         rhi::TextureSlot::SdfNormalArray);
    if (material.emissive_ != nullptr) {
        commands.bindTexture(material.emissive_->rhiTexture(), rhi::TextureSlot::Emissive);
    } else if (material.emission_ != glm::vec3(0.0f)) {
        commands.bindTexture(emissionTextureFor(material.emission_)->rhiTexture(),
                             rhi::TextureSlot::Emissive);
    } else {
        commands.bindTexture(black_texture_->rhiTexture(), rhi::TextureSlot::Emissive);
    }
    // 自发光颜色因子（glTF emissiveFactor × KHR_materials_emissive_strength）
    if (material.emissive_factor_ != glm::vec3(1.0f)) {
        commands.bindTexture(emissionTextureFor(material.emissive_factor_)->rhiTexture(),
                             rhi::TextureSlot::EmissiveFactor);
    } else {
        commands.bindTexture(white_texture_->rhiTexture(), rhi::TextureSlot::EmissiveFactor);
    }
    // 环境光遮蔽：缺省白纹理（白色 = 无遮蔽）
    bindTexture(material.occlusion_, white_texture_, rhi::TextureSlot::Occlusion);
    // 场景 SDF（采样器 3D；默认远距离纹理 → AO 为 1）
    commands.bindTexture(sdf_texture_->rhiTexture(), rhi::TextureSlot::Sdf);
    // 累积 GI（背景：默认黑纹理 = 0，不影响材质结果）
    commands.bindTexture(gi_texture_ != nullptr ? *gi_texture_ : black_texture_->rhiTexture(),
                         rhi::TextureSlot::Gi);
    commands.bindTexture(world_gi_texture_->rhiTexture(), rhi::TextureSlot::WorldGi);
    commands.bindTexture(environment_texture_->rhiTexture(), rhi::TextureSlot::Environment);
    commands.bindTexture(irradiance_texture_->rhiTexture(), rhi::TextureSlot::Irradiance);
    commands.bindTexture(
        prefiltered_environment_texture_ != nullptr
            ? prefiltered_environment_texture_->rhiTexture()
            : black_texture_->rhiTexture(),
        rhi::TextureSlot::PrefilteredEnvironment);
    // 屏幕空间反射（上一帧，RGB + alpha 命中掩码）；无 SSR 时透明纹理
    commands.bindTexture(ssr_texture_ != nullptr ? *ssr_texture_
                                                 : ssr_fallback_->rhiTexture(),
                         rhi::TextureSlot::Ssr);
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
    // 槽位共享键：同一骨架 + 相同的可复现动画状态。
    // 稳定播放时按 (clip, 量化到 1/60s 的时间) 共享——不同 Animator 对象只要
    // 采样结果相同就复用骨骼矩阵；交叉淡化中/停止/显式 pose 覆盖按对象独立。
    struct SlotKey {
        const void* model_ = nullptr;
        std::uint32_t skin_ = 0;         // 多 skin：同一模型的不同骨架不能共享槽位
        const void* source_ = nullptr;   // pose_override / 淡化中的 animator / 静止姿态
        const void* clip_ = nullptr;     // 稳定播放的剪辑
        std::uint64_t time_key_ = 0;     // animator->time() * 60 四舍五入

        [[nodiscard]] bool operator<(const SlotKey& other) const noexcept {
            return std::tie(model_, skin_, source_, clip_, time_key_) <
                   std::tie(other.model_, other.skin_, other.source_, other.clip_,
                            other.time_key_);
        }
    };
    std::map<SlotKey, std::uint32_t> shared_slots;
    for (SkinnedDrawItem& item : skinned_items_) {
        item.ready_ = false;
        SlotKey key;
        key.model_ = item.component_->model_.get();
        // 用夹取后的 skin 下标做键：越界 skin 与实际渲染骨架一致，避免浪费槽位
        const std::size_t skin_count = item.component_->model_->skins_.size();
        key.skin_ = skin_count == 0U
                        ? 0U
                        : std::min<std::uint32_t>(
                              item.component_->skin_index_,
                              static_cast<std::uint32_t>(skin_count - 1U));
        if (item.component_->pose_override_ != nullptr) {
            key.source_ = item.component_->pose_override_;
        } else if (item.component_->animator_ != nullptr) {
            const anim::Animator& animator = *item.component_->animator_;
            if (animator.blending() || animator.clip() == nullptr) {
                key.source_ = &animator;  // 过渡/停止：姿态逐帧变化，独立槽位
            } else {
                key.clip_ = animator.clip();
                key.time_key_ = static_cast<std::uint64_t>(
                    static_cast<double>(animator.time()) * 60.0 + 0.5);
            }
        } else {
            key.source_ = item.component_->model_.get();  // 静止姿态按骨架共享
        }
        const auto it = shared_slots.find(key);
        if (it != shared_slots.end()) {
            item.slot_ = it->second;
            item.ready_ = true;
            continue;
        }
        if (slot >= kSceneSkinnedSlots) {
            static bool warned = false;
            if (!warned) {
                OW_LOG_WARN("蒙皮实例超过 {} 个，超出部分本帧不绘制", kSceneSkinnedSlots);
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
        shared_slots.emplace(key, slot);
        ++slot;
    }
}

bool Renderer::prepareSkinnedSlot(const SkinnedDrawItem& item, std::uint32_t slot,
                                  std::uint32_t& offset) {
    const SkinnedMeshComponent& component = *item.component_;
    // 多 skin：组件选定 skins_ 中的一套骨架；单 skin 模型 fallback 到主骨架
    const std::vector<SkeletalSkin>& skins = component.model_->skins_;
    const anim::Skeleton& skeleton =
        skins.empty() ? component.model_->skeleton_
                      : skins[std::min<std::size_t>(component.skin_index_,
                                                    skins.size() - 1U)]
                            .skeleton_;
    if (skeleton.boneCount() > kMaxJoints) {
        static bool warned = false;
        if (!warned) {
            OW_LOG_WARN("骨骼数超过 {}，蒙皮实例被跳过", kMaxJoints);
            warned = true;
        }
        return false;
    }

    const anim::Pose* pose = nullptr;
    if (component.pose_override_ != nullptr) {
        pose = component.pose_override_;
    } else if (component.animator_ != nullptr) {
        pose = &component.animator_->pose();
    } else {
        // 无动画：按骨骼 rest TRS 构造一次静止姿态并缓存；skin 变化时重算
        if (component.rest_pose_.boneCount() != skeleton.boneCount() ||
            component.rest_pose_skin_ != component.skin_index_) {
            component.rest_pose_.resize(skeleton.boneCount());
            for (std::size_t i = 0; i < skeleton.boneCount(); ++i) {
                const anim::Bone& bone = skeleton.bone(i);
                component.rest_pose_.translation(i) = bone.rest_translation_;
                component.rest_pose_.rotation(i) = bone.rest_rotation_;
                component.rest_pose_.scale(i) = bone.rest_scale_;
            }
            component.rest_pose_skin_ = component.skin_index_;
        }
        pose = &component.rest_pose_;
    }
    if (!anim::computeSkinningMatrices(skeleton, *pose, joint_scratch_)) {
        return false;
    }
    offset = slot * kJointSlotBytes;
    packJointMatrices(joint_scratch_, joint_upload_);
    skinned_joint_buffers_[device_.frameSlot()]->updateRange(
        std::as_bytes(std::span(joint_upload_)), offset);
    return true;
}

void Renderer::drawSkinnedItems(rhi::CommandList& commands, RendererStats& stats) {
    struct Group {
        SkinnedMesh* mesh_ = nullptr;
        const Material* material_ = nullptr;
        std::uint32_t slot_ = 0;
        std::vector<const SkinnedDrawItem*> items_;
    };
    // Toon 蒙皮描边：先画挤出外壳（双面、不写深度），蒙皮本体随后覆盖内部
    if (skinned_toon_outline_pipeline_ != nullptr) {
        bool outline_bound = false;
        for (const SkinnedDrawItem& item : skinned_items_) {
            if (!item.ready_ || item.transparent_) {
                continue;
            }
            const Material& material = item.component_->material_ != nullptr
                                           ? *item.component_->material_
                                           : default_material_;
            if (material.shading_ != ShadingModel::Toon) {
                continue;
            }
            if (!outline_bound) {
                commands.bindPipeline(*skinned_toon_outline_pipeline_);
                commands.bindUniformBuffer(*frame_uniforms_[device_.frameSlot()]);
                outline_bound = true;
            }
            commands.bindVertexBuffer(item.component_->mesh_->vertexBuffer());
            commands.bindIndexBuffer(item.component_->mesh_->indexBuffer());
            commands.bindJointBuffer(*skinned_joint_buffers_[device_.frameSlot()],
                                     item.slot_ * kJointSlotBytes);
            PushConstants push = makePushConstants(material, item.model_);
            push.params2_.z = material.outline_width_;  // 世界单位描边宽度
            commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
            commands.drawIndexed(item.component_->mesh_->indexCount());
            ++stats.draw_calls_;
        }
    }

    std::vector<Group> groups;
    for (const SkinnedDrawItem& item : skinned_items_) {
        if (!item.ready_ || item.transparent_) {
            continue;
        }
        const Material* material = item.component_->material_ != nullptr
                                       ? item.component_->material_.get()
                                       : &default_material_;
        bool found = false;
        for (Group& group : groups) {
            if (group.mesh_ == item.component_->mesh_.get() && group.material_ == material &&
                group.slot_ == item.slot_) {
                group.items_.push_back(&item);
                found = true;
                break;
            }
        }
        if (!found) {
            Group group;
            group.mesh_ = item.component_->mesh_.get();
            group.material_ = material;
            group.slot_ = item.slot_;
            group.items_.push_back(&item);
            groups.push_back(std::move(group));
        }
    }
    if (groups.empty()) {
        return;
    }

    // 为多实例组准备实例矩阵（组内连续）
    std::size_t total_instances = 0;
    for (const Group& group : groups) {
        if (instancing_enabled_ && group.items_.size() >= 2) {
            total_instances += group.items_.size();
        }
    }
    std::vector<std::uint32_t> group_starts(groups.size(), 0);
    if (total_instances > 0) {
        ensureSkinnedInstanceCapacity(static_cast<std::uint32_t>(total_instances));
        skinned_instance_matrices_.resize(total_instances);
        std::size_t cursor = 0;
        for (std::size_t group_index = 0; group_index < groups.size(); ++group_index) {
            const Group& group = groups[group_index];
            if (!instancing_enabled_ || group.items_.size() < 2) {
                continue;
            }
            group_starts[group_index] = static_cast<std::uint32_t>(cursor);
            for (const SkinnedDrawItem* item : group.items_) {
                skinned_instance_matrices_[cursor++] = item->model_;
            }
        }
        skinned_instance_buffers_[device_.frameSlot()]->updateRange(
            std::as_bytes(std::span(skinned_instance_matrices_)), 0);
    }

    bool pipeline_bound = false;
    bool bound_double_sided = false;
    bool bound_instanced = false;
    bool bound_pbr = false;
    bool bound_toon = false;
    for (std::size_t group_index = 0; group_index < groups.size(); ++group_index) {
        const Group& group = groups[group_index];
        const Material& material = *group.material_;
        const bool double_sided = material.double_sided_;
        const bool instantiate = instancing_enabled_ && group.items_.size() >= 2;
        const bool pbr = material.shading_ == ShadingModel::Pbr;
        const bool toon = material.shading_ == ShadingModel::Toon;
        if (!pipeline_bound || double_sided != bound_double_sided ||
            instantiate != bound_instanced || pbr != bound_pbr || toon != bound_toon) {
            if (instantiate) {
                commands.bindPipeline(toon ? (double_sided
                                                  ? *skinned_instanced_toon_double_
                                                  : *skinned_instanced_toon_)
                                           : (double_sided ? *skinned_instanced_double_
                                                           : *skinned_instanced_));
            } else if (pbr) {
                commands.bindPipeline(double_sided ? *skinned_pbr_double_ : *skinned_pbr_);
            } else if (toon) {
                commands.bindPipeline(double_sided ? *skinned_toon_double_
                                                   : *skinned_toon_);
            } else {
                commands.bindPipeline(double_sided ? *skinned_pipeline_double_
                                                   : *skinned_pipeline_);
            }
            pipeline_bound = true;
            bound_double_sided = double_sided;
            bound_instanced = instantiate;
            bound_pbr = pbr;
            bound_toon = toon;
        }
        commands.bindUniformBuffer(*frame_uniforms_[device_.frameSlot()]);
        commands.bindVertexBuffer(group.mesh_->vertexBuffer());
        commands.bindIndexBuffer(group.mesh_->indexBuffer());
        if (instantiate) {
            commands.bindInstanceBuffer(
                *skinned_instance_buffers_[device_.frameSlot()],
                group_starts[group_index] * static_cast<std::uint32_t>(sizeof(glm::mat4)));
        }
        commands.bindJointBuffer(*skinned_joint_buffers_[device_.frameSlot()],
                                 group.slot_ * kJointSlotBytes);
        bindMaterialTextures(commands, material);
        if (instantiate) {
            // 实例化：模型矩阵由实例缓冲提供，push 的 model 保持单位阵
            const PushConstants push = makePushConstants(material, glm::mat4(1.0f));
            commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
            commands.drawIndexedInstanced(group.mesh_->indexCount(),
                                          static_cast<std::uint32_t>(group.items_.size()));
            ++stats.draw_calls_;
            stats.opaque_ += static_cast<std::uint32_t>(group.items_.size());
        } else {
            // 非实例化：每个实体推送自己的模型矩阵（此前误用单位阵，单实例蒙皮全部画在原点）
            for (const SkinnedDrawItem* item : group.items_) {
                PushConstants push = makePushConstants(material, item->model_);
                Texture* probe_cube = nullptr;
                if (pbr) {
                    // pbr.frag 静态采样 set7；未绑定会造成 VUID-08600
                    probe_cube = selectProbeCube(glm::vec3(item->model_[3]));
                    push.params2_.w = probe_cube != nullptr ? -1.0f : push.params2_.w;
                }
                commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
                if (pbr) {
                    commands.bindTexture(
                        probe_cube != nullptr ? probe_cube->rhiTexture()
                                              : probe_fallback_cube_->rhiTexture(),
                        rhi::TextureSlot::Probe);
                }
                if (!environment_probes_.empty()) {
                    const auto [radiance, irradiance] =
                        selectEnvironment(glm::vec3(item->model_[3]));
                    if (radiance != nullptr) {
                        commands.bindTexture(radiance->rhiTexture(),
                                             rhi::TextureSlot::Environment);
                    }
                    if (irradiance != nullptr) {
                        commands.bindTexture(irradiance->rhiTexture(),
                                             rhi::TextureSlot::Irradiance);
                    }
                }
                commands.drawIndexed(group.mesh_->indexCount());
                ++stats.draw_calls_;
                ++stats.opaque_;
            }
        }
    }
}

void Renderer::collectTransparentSkinned() {
    transparent_skinned_.clear();
    for (const SkinnedDrawItem& item : skinned_items_) {
        if (item.ready_ && item.transparent_) {
            transparent_skinned_.push_back(&item);
        }
    }
    // 从远到近；与普通透明项的统一排序在 render() 的透明单元里完成
    std::sort(transparent_skinned_.begin(), transparent_skinned_.end(),
              [](const SkinnedDrawItem* a, const SkinnedDrawItem* b) {
                  return a->sort_distance_ > b->sort_distance_;
              });
}

void Renderer::drawTransparentSkinnedItem(rhi::CommandList& commands,
                                          const SkinnedDrawItem& item,
                                          RendererStats& stats) {
    const Material& material = item.component_->material_ != nullptr
                                   ? *item.component_->material_
                                   : default_material_;
    if (material.shading_ == ShadingModel::Toon) {
        commands.bindPipeline(material.double_sided_ ? *skinned_toon_transparent_
                                                     : *skinned_toon_transparent_culled_);
    } else {
        commands.bindPipeline(material.double_sided_ ? *skinned_transparent_
                                                     : *skinned_transparent_culled_);
    }
    commands.bindUniformBuffer(*frame_uniforms_[device_.frameSlot()]);
    commands.bindVertexBuffer(item.component_->mesh_->vertexBuffer());
    commands.bindIndexBuffer(item.component_->mesh_->indexBuffer());
    commands.bindJointBuffer(*skinned_joint_buffers_[device_.frameSlot()],
                             item.slot_ * kJointSlotBytes);
    bindMaterialTextures(commands, material);
    const PushConstants push = makePushConstants(material, item.model_);
    commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
    commands.drawIndexed(item.component_->mesh_->indexCount());
    ++stats.draw_calls_;
    ++stats.transparent_;
}

void Renderer::drawItem(rhi::CommandList& commands, const DrawItem& item) {
    if (item.impostor_texture_ != nullptr) {
        PushConstants push = makePushConstants(*item.material_, item.model_);
        push.params1_.x = item.impostor_size_.x;
        push.params1_.y = item.impostor_size_.y;
        push.params2_.z = -3.0f;  // 关闭 LOD dither
        push.params2_.w = 0.0f;   // 关闭风摆
        commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
        bindMaterialTextures(commands, *item.material_);
        commands.bindTexture(item.impostor_texture_->rhiTexture(),
                             rhi::TextureSlot::Albedo);
        commands.bindTexture(normal_texture_->rhiTexture(), rhi::TextureSlot::Normal);
        commands.bindVertexBuffer(item.mesh_->vertexBuffer());
        commands.bindIndexBuffer(item.mesh_->indexBuffer());
        commands.drawIndexed(item.mesh_->indexCount());
        return;
    }
    PushConstants push = makePushConstants(*item.material_, item.model_);
    // LOD 过渡：近级 z=fade、远级 z=-1-fade（互补 dither 丢弃）
    if (item.lod_fade_ >= 0.0f) {
        push.params2_.z = item.lod_second_ ? (-1.0f - item.lod_fade_) : item.lod_fade_;
    }
    Texture* probe_cube = nullptr;
    if (item.material_->shading_ == ShadingModel::Pbr) {
        probe_cube = selectProbeCube(glm::vec3(item.model_[3]));
        // w 编码：>=0 为风摆强度；-1 表示采样探针 cube（pbr.frag 以此区分）
        push.params2_.w = probe_cube != nullptr ? -1.0f : push.params2_.w;
    }
    commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
    bindMaterialTextures(commands, *item.material_);
    if (item.material_->shading_ == ShadingModel::Pbr) {
        commands.bindTexture(probe_cube != nullptr ? probe_cube->rhiTexture()
                                                   : probe_fallback_cube_->rhiTexture(),
                             rhi::TextureSlot::Probe);
    }
    // 探针：按绘制项位置选择最近环境（覆盖全局环境）
    if (!environment_probes_.empty()) {
        const auto [radiance, irradiance] = selectEnvironment(glm::vec3(item.model_[3]));
        if (radiance != nullptr) {
            commands.bindTexture(radiance->rhiTexture(), rhi::TextureSlot::Environment);
        }
        if (irradiance != nullptr) {
            commands.bindTexture(irradiance->rhiTexture(), rhi::TextureSlot::Irradiance);
        }
    }

    commands.bindVertexBuffer(item.mesh_->vertexBuffer());
    if (item.index_override_ != nullptr) {
        commands.bindIndexBuffer(*item.index_override_);
        commands.drawIndexedRange(item.mesh_->indexCount(), item.index_first_);
    } else {
        commands.bindIndexBuffer(item.mesh_->indexBuffer());
        commands.drawIndexed(item.mesh_->indexCount());
    }
}

namespace {
struct ShadowPushConstants {
    glm::mat4 light_view_projection_;
    glm::mat4 model_;
};
static_assert(sizeof(ShadowPushConstants) == 128, "阴影推送常量必须为 128 字节");

} // namespace

void Renderer::drawClusterItems(rhi::CommandList& commands, const Frustum& view_frustum,
                                const glm::mat4& view_projection, RendererStats& stats) {
    if (gpu_cluster_culling_ && cluster_cull_pipeline_ != nullptr && clusters_prepared_) {
        drawClusterItemsGpu(commands, view_frustum, view_projection, stats);
        return;
    }
    // 未在 pass 前预计算（或未启用 GPU 剔除）：CPU 路径，避免 pass 内 compute dispatch
    clusters_prepared_ = false;
    const std::size_t frame_slot = device_.frameSlot();
    bool bound = false;
    ShadingModel bound_model = ShadingModel::Lambert;
    bool bound_double = false;
    for (const DrawItem& item : opaque_items_) {
        if (item.cluster_component_ == nullptr) {
            continue;
        }
        const std::vector<MeshCluster>& clusters = clusterListOf(item);
        if (clusters.empty()) {
            continue;
        }
        // 世界空间缩放（非均匀缩放下取最大轴，包围球保守）
        const float world_scale =
            std::max({glm::length(glm::vec3(item.model_[0])),
                      glm::length(glm::vec3(item.model_[1])),
                      glm::length(glm::vec3(item.model_[2]))});
        cluster_commands_.clear();
        std::vector<ClusterIndirectCommand> lod_commands;
        for (const MeshCluster& cluster : clusters) {
            ++stats.cluster_total_;
            const glm::vec3 center =
                glm::vec3(item.model_ * glm::vec4(cluster.bounds_center_, 1.0f));
            if (!view_frustum.intersectsSphere(center, cluster.bounds_radius_ * world_scale)) {
                continue;
            }
            const bool use_lod = cluster_lod_distance_ > 0.0f &&
                                 cluster.lod_index_count_ > 0 &&
                                 glm::length(center - camera_position_) >
                                     cluster_lod_distance_;
            if (use_lod) {
                lod_commands.push_back(ClusterIndirectCommand{
                    cluster.lod_index_count_, 1U, cluster.lod_first_index_, 0, 0});
            } else {
                cluster_commands_.push_back(ClusterIndirectCommand{
                    cluster.index_count_, 1U, cluster.first_index_, 0, 0});
            }
        }
        stats.cluster_visible_ += static_cast<std::uint32_t>(
            cluster_commands_.size() + lod_commands.size());
        if (cluster_commands_.empty() && lod_commands.empty()) {
            continue;
        }
        // 材质状态切换（与逐物体路径一致）：按着色模型 + 单/双面
        if (!bound || item.material_->shading_ != bound_model ||
            item.material_->double_sided_ != bound_double) {
            bound_model = item.material_->shading_;
            bound_double = item.material_->double_sided_;
            bindPipeline(commands, bound_model, /*transparent=*/false, bound_double);
            bound = true;
        }
        PushConstants push = makePushConstants(*item.material_, item.model_);
        Texture* probe_cube = nullptr;
        if (item.material_->shading_ == ShadingModel::Pbr) {
            probe_cube = selectProbeCube(glm::vec3(item.model_[3]));
            // w 编码：>=0 为风摆强度；-1 表示采样探针 cube（pbr.frag 以此区分）
            push.params2_.w = probe_cube != nullptr ? -1.0f : push.params2_.w;
        }
        commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
        bindMaterialTextures(commands, *item.material_);
        if (item.material_->shading_ == ShadingModel::Pbr) {
            commands.bindTexture(probe_cube != nullptr ? probe_cube->rhiTexture()
                                                       : probe_fallback_cube_->rhiTexture(),
                                 rhi::TextureSlot::Probe);
        }
        if (!environment_probes_.empty()) {
            const auto [radiance, irradiance] = selectEnvironment(glm::vec3(item.model_[3]));
            if (radiance != nullptr) {
                commands.bindTexture(radiance->rhiTexture(), rhi::TextureSlot::Environment);
            }
            if (irradiance != nullptr) {
                commands.bindTexture(irradiance->rhiTexture(), rhi::TextureSlot::Irradiance);
            }
        }
        // 每个 cluster 项独立的间接命令缓冲：CPU 录制下一项时不能覆盖
        // 仍在同一 command buffer 中待执行的上一项命令（否则 GPU 读到同一份数据）
        ClusterGpuResources& resources = ensureClusterResources(
            clusterKey(item), clusterMeshOf(item), clusters, clusterLodListOf(item));
        rhi::Buffer& resource_commands = *resources.commands_[frame_slot];
        commands.bindVertexBuffer(item.mesh_->vertexBuffer());
        if (!cluster_commands_.empty()) {
            resource_commands.updateRange(std::as_bytes(std::span(cluster_commands_)), 0);
            commands.bindIndexBuffer(item.mesh_->indexBuffer());
            commands.drawIndexedIndirect(
                resource_commands, 0,
                static_cast<std::uint32_t>(cluster_commands_.size()),
                static_cast<std::uint32_t>(sizeof(ClusterIndirectCommand)));
            ++stats.draw_calls_;
            ++stats.opaque_;
        }
        if (!lod_commands.empty() && resources.lod_indices_ != nullptr) {
            const std::uint32_t lod_offset =
                static_cast<std::uint32_t>(cluster_commands_.size() *
                                           sizeof(ClusterIndirectCommand));
            resource_commands.updateRange(std::as_bytes(std::span(lod_commands)),
                                          lod_offset);
            commands.bindIndexBuffer(*resources.lod_indices_);
            commands.drawIndexedIndirect(
                resource_commands, lod_offset,
                static_cast<std::uint32_t>(lod_commands.size()),
                static_cast<std::uint32_t>(sizeof(ClusterIndirectCommand)));
            ++stats.draw_calls_;
            ++stats.opaque_;
        }
    }
}


const std::vector<MeshCluster>& Renderer::clusterListOf(const DrawItem& item) {
    return item.cluster_submesh_ != nullptr ? item.cluster_submesh_->clusters_
                                           : item.cluster_component_->clusters_;
}

const Mesh* Renderer::clusterMeshOf(const DrawItem& item) {
    return item.cluster_submesh_ != nullptr ? item.cluster_submesh_->mesh_.get()
                                           : item.cluster_component_->mesh_.get();
}

Renderer::ClusterResourceKey Renderer::clusterKey(const DrawItem& item) {
    ClusterResourceKey key;
    key.handle_ = item.handle_;
    if (item.cluster_submesh_ != nullptr && item.cluster_component_ != nullptr) {
        key.submesh_ = static_cast<std::uint32_t>(
            item.cluster_submesh_ - item.cluster_component_->submeshes_.data());
    }
    return key;
}

void Renderer::eraseClusterResources(life::Handle<scene::Entity> handle) {
    for (auto it = cluster_resources_.begin(); it != cluster_resources_.end();) {
        if (it->first.handle_ == handle) {
            it = cluster_resources_.erase(it);
        } else {
            ++it;
        }
    }
}

Renderer::ClusterGpuResources& Renderer::ensureClusterResources(
    const ClusterResourceKey& key, const Mesh* mesh,
    std::span<const MeshCluster> clusters,
    std::span<const std::uint32_t> lod_indices) {
    ClusterGpuResources& resources = cluster_resources_[key];
    const std::size_t cluster_count = clusters.size();
    if (resources.clusters_ != nullptr && resources.cluster_count_ == cluster_count &&
        resources.mesh_ == mesh &&
        resources.lod_index_count_ == lod_indices.size()) {
        return resources;
    }
    // 组合索引缓冲：mesh 索引 + cluster LOD 索引。GPU 剔除命令在同一个
    // 索引缓冲内用 first_index 切段，LOD 偏移 = mesh 索引数。
    const std::span<const std::uint32_t> mesh_indices =
        mesh != nullptr ? mesh->cpuIndices() : std::span<const std::uint32_t>{};
    const bool gpu_lod = !lod_indices.empty() && mesh != nullptr &&
                         mesh_indices.size() == mesh->indexCount();
    const std::uint32_t lod_base =
        gpu_lod ? static_cast<std::uint32_t>(mesh_indices.size()) : 0U;
    std::vector<GpuCluster> gpu_clusters;
    gpu_clusters.reserve(cluster_count);
    for (const MeshCluster& cluster : clusters) {
        gpu_clusters.push_back(GpuCluster{
            glm::vec4(cluster.bounds_center_, cluster.bounds_radius_),
            glm::uvec4(cluster.first_index_, cluster.index_count_,
                       gpu_lod ? lod_base + cluster.lod_first_index_ : 0U,
                       gpu_lod ? cluster.lod_index_count_ : 0U)});
    }
    rhi::BufferDesc cluster_desc{};
    cluster_desc.usage_ = rhi::BufferUsage::Storage;
    cluster_desc.data_ = std::as_bytes(std::span(gpu_clusters));
    resources.clusters_ = device_.createBuffer(cluster_desc);

    // 命令缓冲两段：原索引命令 + LOD 命令
    std::vector<std::uint32_t> commands(cluster_count * 2 * 5, 0);
    rhi::BufferDesc command_desc{};
    command_desc.usage_ = rhi::BufferUsage::StorageIndirect;
    command_desc.data_ = std::as_bytes(std::span(commands));
    command_desc.dynamic_ = true;  // 调试读回/主机可写
    const std::uint32_t zero = 0;
    resources.commands_.clear();
    resources.count_.clear();
    resources.commands_.resize(device_.frameSlotCount());
    resources.count_.resize(device_.frameSlotCount());
    for (std::uint32_t frame_slot = 0; frame_slot < device_.frameSlotCount();
         ++frame_slot) {
        resources.commands_[frame_slot] = device_.createBuffer(command_desc);
        rhi::BufferDesc count_desc{};
        count_desc.usage_ = rhi::BufferUsage::StorageIndirect;
        count_desc.data_ = std::as_bytes(std::span(&zero, 1));
        count_desc.dynamic_ = true;
        resources.count_[frame_slot] = device_.createBuffer(count_desc);
    }

    // cluster LOD 索引缓冲（全局顶点索引；CPU 路径按距离切换）
    if (!lod_indices.empty()) {
        rhi::BufferDesc lod_desc{};
        lod_desc.usage_ = rhi::BufferUsage::Index;
        lod_desc.data_ = std::as_bytes(lod_indices);
        resources.lod_indices_ = device_.createBuffer(lod_desc);
    } else {
        resources.lod_indices_.reset();
    }
    // GPU 剔除路径的组合索引缓冲（mesh 索引 + LOD 索引）
    if (gpu_lod) {
        std::vector<std::uint32_t> combined(mesh_indices.begin(), mesh_indices.end());
        combined.insert(combined.end(), lod_indices.begin(), lod_indices.end());
        rhi::BufferDesc combined_desc{};
        combined_desc.usage_ = rhi::BufferUsage::Index;
        combined_desc.data_ = std::as_bytes(std::span(combined));
        resources.combined_indices_ = device_.createBuffer(combined_desc);
    } else {
        resources.combined_indices_.reset();
    }
    resources.lod_index_count_ = lod_indices.size();
    resources.cluster_count_ = cluster_count;
    resources.mesh_ = mesh;
    return resources;
}

std::span<const std::uint32_t> Renderer::clusterLodListOf(const DrawItem& item) const {
    if (item.cluster_submesh_ != nullptr) {
        return item.cluster_submesh_->cluster_lod_indices_;
    }
    if (item.cluster_component_ != nullptr) {
        return item.cluster_component_->cluster_lod_indices_;
    }
    return {};
}

std::uint32_t Renderer::debugClusterVisibleCount(life::Handle<scene::Entity> handle) {
    return debugClusterVisibleCount(handle, 0xFFFFFFFFu);
}

std::uint32_t Renderer::debugClusterVisibleCount(life::Handle<scene::Entity> handle,
                                                 std::uint32_t submesh) {
    ClusterResourceKey key;
    key.handle_ = handle;
    key.submesh_ = submesh;
    const auto it = cluster_resources_.find(key);
    const std::size_t frame_slot = last_cluster_prepared_slot_;
    if (it == cluster_resources_.end() || it->second.count_.empty() ||
        frame_slot >= it->second.count_.size() ||
        it->second.count_[frame_slot] == nullptr) {
        return 0;
    }
    std::uint32_t count = 0;
    it->second.count_[frame_slot]->readRange(std::as_writable_bytes(std::span(&count, 1)), 0);
    return count;
}

void Renderer::generateClusterHzb(rhi::CommandList& commands, rhi::Texture& depth_texture,
                                  rhi::Extent2D depth_size) {
    if (cluster_hzb_pipeline_ == nullptr || cluster_hzb_buffer_ == nullptr) {
        return;
    }
    commands.bindComputePipeline(*cluster_hzb_pipeline_);
    commands.bindComputeStorageBuffer(*cluster_hzb_buffer_, 0);
    commands.bindComputeTexture(depth_texture, 1);
    const glm::uvec2 sizes[2] = {glm::uvec2(kClusterHzbSize, kClusterHzbSize),
                                 glm::uvec2(depth_size.width_, depth_size.height_)};
    commands.pushConstants(sizes, static_cast<std::uint32_t>(sizeof(sizes)));
    const std::uint32_t groups = (kClusterHzbSize + 7U) / 8U;
    commands.dispatch(groups, groups, 1);
    commands.computeBarrier();
    cluster_hzb_ready_ = true;
}

void Renderer::prepareClusterCulling(rhi::CommandList& commands, const scene::Scene& scene,
                                     const Camera& camera) {
    active_scene_ = &scene;
    if (!gpu_cluster_culling_ || cluster_cull_pipeline_ == nullptr) {
        return;
    }
    last_gpu_cluster_visible_ = 0;
    last_cluster_prepared_slot_ = device_.frameSlot();
    const glm::mat4 projection = camera.projectionMatrix();
    const glm::mat4 view_projection = projection * camera.viewMatrix();
    const Frustum view_frustum = Frustum::fromMatrix(view_projection);
    rhi::Buffer& planes = *cluster_planes_buffers_[device_.frameSlot()];
    // 前 6 个是视锥平面，第 7 个存屏幕半径换算参数：
    // x/y = 投影矩阵对角项绝对值（NDC 半径换算），z = 近平面（深度跨度换算）。
    // 不能用 view_projection 对角项：它随相机旋转变号，负值会让 HZB 采样区域
    // 为空并误判所有簇被遮挡。
    std::array<glm::vec4, 8> plane_data{};
    std::copy(view_frustum.planes_.begin(), view_frustum.planes_.end(),
              plane_data.begin());
    plane_data[6] = glm::vec4(std::abs(projection[0][0]), std::abs(projection[1][1]),
                              projection[3][2] / projection[2][2],
                              cluster_hzb_ready_ ? 1.0f : 0.0f);
    // [7]：xyz = 相机世界位置，w = cluster LOD 切换距离（0 = 关闭）
    plane_data[7] = glm::vec4(camera.position(), cluster_lod_distance_);
    planes.updateRange(std::as_bytes(std::span(plane_data)), 0);

    commands.bindComputePipeline(*cluster_cull_pipeline_);
    std::uint32_t slot = 0;
    scene.forEachEntity([&](life::Handle<scene::Entity> handle, const scene::Entity& entity) {
        if (!entity.visible() || slot >= kMaxGpuClusterEntities) {
            return;
        }
        const auto* component = entity.get<MeshComponent>();
        if (component == nullptr) {
            return;
        }
        const glm::mat4 model = scene.worldMatrix(handle);
        const auto dispatch = [&](const ClusterResourceKey& key, const Mesh* mesh,
                                  const std::vector<MeshCluster>& clusters,
                                  const std::vector<std::uint32_t>& lod_indices) {
            if (clusters.empty() || mesh == nullptr || slot >= kMaxGpuClusterEntities) {
                return;
            }
            // 与 CPU 路径传同一组 LOD 索引：否则两条路径交替时缓存键不匹配，
            // 每帧重建命令/索引缓冲
            ClusterGpuResources& resources =
                ensureClusterResources(key, mesh, clusters, lod_indices);
            const std::size_t frame_slot = device_.frameSlot();
            // 读该帧槽上一次使用的可见计数，再清零给本帧 compute 使用
            std::uint32_t previous_visible = 0;
            resources.count_[frame_slot]->readRange(
                std::as_writable_bytes(std::span(&previous_visible, 1)), 0);
            last_gpu_cluster_visible_ += previous_visible;
            const std::uint32_t zero = 0;
            resources.count_[frame_slot]->updateRange(std::as_bytes(std::span(&zero, 1)), 0);
            commands.bindComputeStorageBuffer(*resources.clusters_, 0, slot);
            commands.bindComputeStorageBuffer(planes, 1, slot);
            commands.bindComputeStorageBuffer(*resources.commands_[frame_slot], 2, slot);
            commands.bindComputeStorageBuffer(*resources.count_[frame_slot], 3, slot);
            if (cluster_hzb_buffer_ != nullptr) {
                commands.bindComputeStorageBuffer(*cluster_hzb_buffer_, 4, slot);
            }
            struct ClusterCullPush {
                glm::mat4 view_projection_;
                glm::mat4 model_;
            };
            const ClusterCullPush cull_push{view_projection, model};
            commands.pushConstants(&cull_push, static_cast<std::uint32_t>(sizeof(cull_push)));
            // 每 64 簇一个工作组：单个实体的簇数可能远超 64（高密度地面/网格）
            const std::uint32_t groups =
                (static_cast<std::uint32_t>(clusters.size()) + 63U) / 64U;
            commands.dispatch(groups, 1, 1);
            ++slot;
        };
        if (!component->submeshes_.empty()) {
            for (std::size_t i = 0; i < component->submeshes_.size(); ++i) {
                const MeshComponent::SubMesh& submesh = component->submeshes_[i];
                if (submesh.clusters_.empty() || submesh.mesh_ == nullptr ||
                    (submesh.material_ != nullptr && submesh.material_->transparent())) {
                    continue;
                }
                ClusterResourceKey key;
                key.handle_ = handle;
                key.submesh_ = static_cast<std::uint32_t>(i);
                dispatch(key, submesh.mesh_.get(), submesh.clusters_,
                         submesh.cluster_lod_indices_);
            }
        } else if (!component->clusters_.empty()) {
            ClusterResourceKey key;
            key.handle_ = handle;
            dispatch(key, component->mesh_.get(), component->clusters_,
                     component->cluster_lod_indices_);
        }
    });
    commands.computeBarrier();
    clusters_prepared_ = true;
}

void Renderer::drawClusterItemsGpu(rhi::CommandList& commands, const Frustum& view_frustum,
                                   const glm::mat4& view_projection, RendererStats& stats) {
    std::vector<const DrawItem*> items;
    for (const DrawItem& item : opaque_items_) {
        if (item.cluster_component_ == nullptr) {
            continue;
        }
        const std::vector<MeshCluster>& clusters = clusterListOf(item);
        if (!clusters.empty()) {
            items.push_back(&item);
            stats.cluster_total_ += static_cast<std::uint32_t>(clusters.size());
        }
    }
    if (items.empty()) {
        return;
    }
    if (items.size() > kMaxGpuClusterEntities) {
        // 超出预分配描述符集槽位：本帧回退 CPU 逐簇剔除
        gpu_cluster_culling_ = false;
        drawClusterItems(commands, view_frustum, view_projection, stats);
        gpu_cluster_culling_ = true;
        return;
    }

    clusters_prepared_ = false;

    // 第二遍：按材质状态绘制（可见数量由 GPU 计数决定）
    bool bound = false;
    ShadingModel bound_model = ShadingModel::Lambert;
    bool bound_double = false;
    for (const DrawItem* item : items) {
        ClusterGpuResources& resources = cluster_resources_[clusterKey(*item)];
        const std::size_t frame_slot = device_.frameSlot();
        if (!bound || item->material_->shading_ != bound_model ||
            item->material_->double_sided_ != bound_double) {
            bound_model = item->material_->shading_;
            bound_double = item->material_->double_sided_;
            bindPipeline(commands, bound_model, /*transparent=*/false, bound_double);
            bound = true;
        }
        PushConstants push = makePushConstants(*item->material_, item->model_);
        Texture* probe_cube = nullptr;
        if (item->material_->shading_ == ShadingModel::Pbr) {
            probe_cube = selectProbeCube(glm::vec3(item->model_[3]));
            // w 编码：>=0 为风摆强度；-1 表示采样探针 cube（pbr.frag 以此区分）
            push.params2_.w = probe_cube != nullptr ? -1.0f : push.params2_.w;
        }
        commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
        bindMaterialTextures(commands, *item->material_);
        if (item->material_->shading_ == ShadingModel::Pbr) {
            commands.bindTexture(probe_cube != nullptr ? probe_cube->rhiTexture()
                                                       : probe_fallback_cube_->rhiTexture(),
                                 rhi::TextureSlot::Probe);
        }
        if (!environment_probes_.empty()) {
            const auto [radiance, irradiance] = selectEnvironment(glm::vec3(item->model_[3]));
            if (radiance != nullptr) {
                commands.bindTexture(radiance->rhiTexture(), rhi::TextureSlot::Environment);
            }
            if (irradiance != nullptr) {
                commands.bindTexture(irradiance->rhiTexture(), rhi::TextureSlot::Irradiance);
            }
        }
        commands.bindVertexBuffer(item->mesh_->vertexBuffer());
        commands.bindIndexBuffer(resources.combined_indices_ != nullptr
                                     ? *resources.combined_indices_
                                     : item->mesh_->indexBuffer());
        commands.drawIndexedIndirectCount(
            *resources.commands_[frame_slot], 0, *resources.count_[frame_slot], 0,
            static_cast<std::uint32_t>(resources.cluster_count_),
            static_cast<std::uint32_t>(sizeof(ClusterIndirectCommand)));
        ++stats.draw_calls_;
        ++stats.opaque_;
    }
    // 可见计数来自 prepare 阶段对上一帧 count 缓冲的回读（滞后一帧）
    stats.cluster_visible_ += last_gpu_cluster_visible_;
}

void Renderer::createShadowPipelines(rhi::Device& device, std::string_view shader_dir) {
        const std::vector<std::byte> vertex_shader =
            readBinaryFile(std::format("{}/shadow.vert.spv", shader_dir));
        const std::vector<std::byte> fragment_shader =
            readBinaryFile(std::format("{}/shadow.frag.spv", shader_dir));
        const rhi::VertexAttribute shadow_attributes[] = {
            {.location_ = 0,
             .offset_ = static_cast<std::uint32_t>(offsetof(Vertex, position_)),
             .componentCount_ = 3},
            {.location_ = 2,
             .offset_ = static_cast<std::uint32_t>(offsetof(Vertex, uv_)),
             .componentCount_ = 2},
        };
        rhi::PipelineDesc desc{};
        desc.vertexShader_ = vertex_shader;
        desc.fragmentShader_ = fragment_shader;
        desc.vertexLayout_ = {.stride_ = static_cast<std::uint32_t>(sizeof(Vertex)),
                              .attributes_ = shadow_attributes};
        desc.depthTest_ = true;
        desc.depthWrite_ = true;
        // 叶片/草是双面卡片，阴影 pass 必须关闭背面剔除，否则一半叶片不投影
        desc.cullBack_ = false;
        desc.pushConstantSize_ = static_cast<std::uint32_t>(sizeof(ShadowPushConstants));
        desc.pushConstantsToFragment_ = false;
        desc.uniformBuffer_ = false;
        desc.texture_ = true;  // set1：alpha 裁剪用的 albedo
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
            {.location_ = 2,
             .offset_ = static_cast<std::uint32_t>(offsetof(SkinnedVertex, uv_)),
             .componentCount_ = 2},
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
        skinned_desc.cullBack_ = false;
        skinned_desc.pushConstantSize_ = static_cast<std::uint32_t>(sizeof(ShadowPushConstants));
        skinned_desc.uniformBuffer_ = true;
        skinned_desc.texture_ = true;
        skinned_desc.blend_ = false;
        skinned_desc.color_attachment_ = false;
        skinned_desc.sample_count_ = 1;
        skinned_shadow_pipeline_ = device.createPipeline(skinned_desc);

        // 实例化阴影：模型矩阵走 binding 1，与主 pass 相同的实例属性布局
        const std::vector<std::byte> shadow_instanced_shader =
            readBinaryFile(std::format("{}/shadow_instanced.vert.spv", shader_dir));
        const rhi::VertexAttribute shadow_instanced_attributes[] = {
            {.location_ = 0,
             .offset_ = static_cast<std::uint32_t>(offsetof(Vertex, position_)),
             .componentCount_ = 3},
            {.location_ = 2,
             .offset_ = static_cast<std::uint32_t>(offsetof(Vertex, uv_)),
             .componentCount_ = 2},
            {.location_ = 4, .offset_ = 0, .componentCount_ = 4, .binding_ = 1},
            {.location_ = 5, .offset_ = 16, .componentCount_ = 4, .binding_ = 1},
            {.location_ = 6, .offset_ = 32, .componentCount_ = 4, .binding_ = 1},
            {.location_ = 7, .offset_ = 48, .componentCount_ = 4, .binding_ = 1},
        };
        rhi::PipelineDesc shadow_instanced_desc{};
        shadow_instanced_desc.vertexShader_ = shadow_instanced_shader;
        shadow_instanced_desc.fragmentShader_ = fragment_shader;
        shadow_instanced_desc.vertexLayout_ = {
            .stride_ = static_cast<std::uint32_t>(sizeof(Vertex)),
            .attributes_ = shadow_instanced_attributes,
            .instance_stride_ = static_cast<std::uint32_t>(sizeof(glm::mat4))};
        shadow_instanced_desc.depthTest_ = true;
        shadow_instanced_desc.depthWrite_ = true;
        shadow_instanced_desc.cullBack_ = false;
        shadow_instanced_desc.pushConstantSize_ =
            static_cast<std::uint32_t>(sizeof(ShadowPushConstants));
        shadow_instanced_desc.uniformBuffer_ = true;
        shadow_instanced_desc.texture_ = true;
        shadow_instanced_desc.blend_ = false;
        shadow_instanced_desc.color_attachment_ = false;
        shadow_instanced_desc.sample_count_ = 1;
        shadow_instanced_pipeline_ = device.createPipeline(shadow_instanced_desc);
}

void Renderer::reloadShaders(std::string_view shader_dir) {
    // 先等 GPU 空闲：旧管线可能仍被在途帧引用
    device_.waitIdle();

    // 备份旧管线：重建失败时整体恢复，保证渲染不中断
    auto old_pipelines = std::move(pipelines_);
    auto old_instanced = std::move(instanced_pipelines_);
    auto old_skinned = std::move(skinned_pipeline_);
    auto old_skinned_double = std::move(skinned_pipeline_double_);
    auto old_skinned_transparent = std::move(skinned_transparent_);
    auto old_skinned_transparent_culled = std::move(skinned_transparent_culled_);
    auto old_skinned_shadow = std::move(skinned_shadow_pipeline_);
    auto old_skinned_toon = std::move(skinned_toon_);
    auto old_skinned_toon_double = std::move(skinned_toon_double_);
    auto old_skinned_toon_transparent = std::move(skinned_toon_transparent_);
    auto old_skinned_toon_transparent_culled = std::move(skinned_toon_transparent_culled_);
    auto old_skinned_instanced_toon = std::move(skinned_instanced_toon_);
    auto old_skinned_instanced_toon_double = std::move(skinned_instanced_toon_double_);
    auto old_shadow = std::move(shadow_pipeline_);
    auto old_shadow_instanced = std::move(shadow_instanced_pipeline_);
    auto old_sky = std::move(sky_pipeline_);
    auto old_prefilter_rgba = std::move(probe_prefilter_rgba_pipeline_);
    auto old_prefilter_bgra = std::move(probe_prefilter_bgra_pipeline_);
    auto old_impostor = std::move(impostor_pipeline_);
    try {
        createPipelines(device_, shader_dir);
        createShadowPipelines(device_, shader_dir);
    } catch (...) {
        pipelines_ = std::move(old_pipelines);
        instanced_pipelines_ = std::move(old_instanced);
        skinned_pipeline_ = std::move(old_skinned);
        skinned_pipeline_double_ = std::move(old_skinned_double);
        skinned_transparent_ = std::move(old_skinned_transparent);
        skinned_transparent_culled_ = std::move(old_skinned_transparent_culled);
        skinned_shadow_pipeline_ = std::move(old_skinned_shadow);
        skinned_toon_ = std::move(old_skinned_toon);
        skinned_toon_double_ = std::move(old_skinned_toon_double);
        skinned_toon_transparent_ = std::move(old_skinned_toon_transparent);
        skinned_toon_transparent_culled_ = std::move(old_skinned_toon_transparent_culled);
        skinned_instanced_toon_ = std::move(old_skinned_instanced_toon);
        skinned_instanced_toon_double_ = std::move(old_skinned_instanced_toon_double);
        shadow_pipeline_ = std::move(old_shadow);
        shadow_instanced_pipeline_ = std::move(old_shadow_instanced);
        sky_pipeline_ = std::move(old_sky);
        probe_prefilter_rgba_pipeline_ = std::move(old_prefilter_rgba);
        probe_prefilter_bgra_pipeline_ = std::move(old_prefilter_bgra);
        impostor_pipeline_ = std::move(old_impostor);
        OW_LOG_ERROR("着色器热重载失败，已恢复旧管线");
        throw;
    }
    OW_LOG_INFO("着色器已热重载（管线全部重建）");
}

void Renderer::createShadowResources(rhi::Device& device, std::string_view shader_dir) {
    try {
        rhi::RenderTargetDesc target_desc{};
        target_desc.size_ = {shadow_atlas_size_, shadow_atlas_size_};
        target_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
        shadow_target_ = device.createRenderTarget(target_desc);

        createShadowPipelines(device, shader_dir);
        ensureShadowInstanceCapacity(kInstanceCapacityInitial);
        OW_LOG_INFO("阴影贴图就绪：{}x{}（CSM 4 级 + 蒙皮投影 + 实例化）", shadow_atlas_size_,
                    shadow_atlas_size_);
        shadow_resources_ready_ = true;
    } catch (const std::exception& error) {
        OW_LOG_WARN("阴影初始化失败（将禁用）：{}", error.what());
        shadow_resources_ready_ = false;
        shadow_target_.reset();
        shadow_pipeline_.reset();
        skinned_shadow_pipeline_.reset();
        shadow_instanced_pipeline_.reset();
    }
}

void Renderer::renderShadow(rhi::CommandList& commands, const scene::Scene& scene,
                            const Camera& camera) {
    active_scene_ = &scene;
    if (shadow_target_ == nullptr || shadow_pipeline_ == nullptr) {
        shadow_ready_ = false;
        return;
    }
    // 蒙皮阴影需要 set0 binding1；本帧首次绑定必须发生在任何 set0 绑定之前
    device_.setJointBuffer(*skinned_joint_buffers_[device_.frameSlot()]);

    // 级联分割与光源正交矩阵：4 级级联映射到 4096 图集的 4 个象限
    const float near_plane = std::max(camera.nearPlane(), 0.05f);
    // CSM 覆盖收敛：与相机 far 解耦，只覆盖 shadow_distance_（远平面外不投影阴影）
    const float far_plane =
        std::min(std::max(camera.farPlane(), near_plane + 1.0f), shadow_distance_);
    std::vector<float> splits =
        computeCascadeSplits(near_plane, far_plane, kCascadeCount, 0.75f);
    // 级联边界按 1 世界单位向上量化：相机微移不改变级联范围，稳定阴影分辨率
    for (float& split : splits) {
        split = std::min(std::ceil(split), far_plane);
    }
    const glm::vec3 forward = glm::normalize(camera.target() - camera.position());
    const glm::vec2 quadrant_offsets[kCascadeCount] = {
        {-0.5f, -0.5f}, {0.5f, -0.5f}, {-0.5f, 0.5f}, {0.5f, 0.5f}};
    float previous_split = near_plane;
    for (std::size_t cascade = 0; cascade < kCascadeCount; ++cascade) {
        const FrustumCorners corners = computeFrustumCorners(
            camera.position(), forward, camera.up(), glm::radians(camera.fovYDegrees()),
            camera.aspectRatio(), previous_split, splits[cascade]);
        // 光空间纹素对齐：相机移动时阴影纹素采样保持稳定（消除抖动）
        const glm::mat4 light_vp = makeLightOrthoSnapped(
            corners, sun_direction_, shadow_cascade_resolution_);
        // 图集象限映射：NDC 缩放 0.5 + 平移；渲染与采样使用同一矩阵
        glm::mat4 atlas(1.0f);
        atlas[0][0] = 0.5f;
        atlas[1][1] = 0.5f;
        atlas[3][0] = quadrant_offsets[cascade].x;
        atlas[3][1] = quadrant_offsets[cascade].y;
        cascade_matrices_[cascade] = atlas * light_vp;
        cascade_splits_[cascade] = splits[cascade];
        previous_split = splits[cascade];
    }
    shadow_ready_ = true;

    // 阴影实例批次：主相机视锥内的不透明网格，按网格分组（材质不影响深度渲染）
    shadow_item_meshes_.clear();
    shadow_item_models_.clear();
    shadow_item_albedos_.clear();
    shadow_item_cutoffs_.clear();
    const Frustum view_frustum =
        Frustum::fromMatrix(camera.projectionMatrix() * camera.viewMatrix());
    if (ensureCollectCache(scene)) {
        // 大场景：直接消费收集缓存（Transform 未变时复用矩阵，粗剔除挡住视锥外实体）
        const auto process_cached_item = [&](CachedItem& cached) {
            if (!refreshCachedItem(cached)) {
                return;
            }
            if (!cached.entity_->visible()) {
                return;
            }
            if (cached.material_->alpha_ < 1.0f) {
                return;
            }
            const scene::Transform& transform = cached.entity_->transform();
            const bool unchanged = transform.position_ == cached.position_ &&
                                   transform.rotation_ == cached.rotation_ &&
                                   transform.scale_ == cached.scale_;
            const bool hierarchical = !cached.gridded_;
            const glm::mat4 model =
                hierarchical ? scene.worldMatrix(cached.handle_)
                             : (unchanged ? cached.model_ : transform.matrix());
            const glm::vec3 center =
                hierarchical
                    ? glm::vec3(model * glm::vec4(
                          cached.mesh_component_->mesh_->boundsCenter(), 1.0f))
                    : (unchanged ? cached.world_center_
                                 : glm::vec3(model * glm::vec4(
                                       cached.mesh_component_->mesh_->boundsCenter(), 1.0f)));
            const float world_scale =
                std::max({glm::length(glm::vec3(model[0])),
                          glm::length(glm::vec3(model[1])),
                          glm::length(glm::vec3(model[2]))});
            const float world_radius =
                hierarchical
                    ? cached.mesh_component_->mesh_->boundsRadius() * world_scale
                    : cached.world_radius_;
            const float coarse_radius =
                hierarchical
                    ? (cached.mesh_component_->mesh_->boundsRadius() +
                       glm::length(cached.mesh_component_->mesh_->boundsCenter())) *
                          world_scale
                    : cached.coarse_radius_;
            const glm::vec3 cull_center = hierarchical ? glm::vec3(model[3]) : cached.position_;
            if (hierarchical) {
                cached.model_ = model;
                cached.world_center_ = center;
                cached.world_radius_ = world_radius;
                cached.coarse_radius_ = coarse_radius;
            }
            if (!view_frustum.intersectsSphere(cull_center, coarse_radius)) {
                return;
            }
            if (!view_frustum.intersectsSphere(center, world_radius)) {
                return;
            }
            if (!cached.mesh_component_->submeshes_.empty()) {
                const float sub_scale =
                    std::max({glm::length(glm::vec3(model[0])),
                              glm::length(glm::vec3(model[1])),
                              glm::length(glm::vec3(model[2]))});
                for (const MeshComponent::SubMesh& sub : cached.mesh_component_->submeshes_) {
                    const glm::vec3 entity_center = glm::vec3(model[3]);
                    Mesh* sub_mesh =
                        selectSubmeshLod(sub, glm::length(camera.position() - entity_center));
                    if (sub_mesh == nullptr ||
                        (sub.material_ != nullptr && sub.material_->alpha_ < 1.0f)) {
                        continue;
                    }
                    const glm::vec3 sub_center =
                        glm::vec3(model * glm::vec4(sub_mesh->boundsCenter(), 1.0f));
                    if (!view_frustum.intersectsSphere(
                            sub_center, sub_mesh->boundsRadius() * sub_scale)) {
                        continue;
                    }
                    shadow_item_meshes_.push_back(sub_mesh);
                    shadow_item_models_.push_back(model);
                    shadow_item_albedos_.push_back(shadowAlphaTexture(sub.material_.get()));
                    const float cutoff = sub.material_ != nullptr &&
                                                 sub.material_->alpha_cutoff_ > 0.0f
                                             ? sub.material_->alpha_cutoff_
                                             : 0.5f;
                    shadow_item_cutoffs_.push_back(
                        &emissionTextureFor(glm::vec3(cutoff))->rhiTexture());
                }
                return;
            }
            const glm::vec3 entity_center = glm::vec3(model[3]);
            Mesh* entity_mesh = selectComponentLod(
                *cached.mesh_component_, glm::length(camera.position() - entity_center));
            if (entity_mesh == nullptr) {
                return;
            }
            shadow_item_meshes_.push_back(entity_mesh);
            shadow_item_models_.push_back(model);
            shadow_item_albedos_.push_back(shadowAlphaTexture(cached.material_));
            const float cached_cutoff =
                cached.material_ != nullptr && cached.material_->alpha_cutoff_ > 0.0f
                    ? cached.material_->alpha_cutoff_
                    : 0.5f;
            shadow_item_cutoffs_.push_back(
                &emissionTextureFor(glm::vec3(cached_cutoff))->rhiTexture());
            };
    // 静态实体：只遍历相机视锥覆盖的空间网格单元
    for (auto& [grid_key, cell] : static_grid_) {
        if (!view_frustum.intersectsSphere(cell.center_, grid_cell_size_ * 0.8660254f)) {
            continue;
        }
        for (const life::Handle<scene::Entity> handle : cell.handles_) {
            const auto index_it = collect_cache_index_.find(handle);
            if (index_it != collect_cache_index_.end()) {
                process_cached_item(collect_cache_[index_it->second]);
            }
        }
    }
    // 层级实体：不进空间网格，每帧用世界矩阵处理
    for (const life::Handle<scene::Entity> handle : hierarchy_cached_entities_) {
        const auto index_it = collect_cache_index_.find(handle);
        if (index_it != collect_cache_index_.end()) {
            process_cached_item(collect_cache_[index_it->second]);
        }
    }

    } else {
        scene.forEachEntity([&](life::Handle<scene::Entity> handle,
                                const scene::Entity& entity) {
            if (!entity.visible()) {
                return;
            }
            const auto* mesh_component = entity.get<MeshComponent>();
            if (mesh_component == nullptr || mesh_component->mesh_ == nullptr) {
                return;
            }
            const auto& material = mesh_component->material_;
            if (material != nullptr && material->alpha_ < 1.0f) {
                return;
            }
            const glm::mat4 model = scene.worldMatrix(handle);
            const glm::vec3 center =
                glm::vec3(model * glm::vec4(mesh_component->mesh_->boundsCenter(), 1.0f));
            const float scale =
                std::max({glm::length(glm::vec3(model[0])), glm::length(glm::vec3(model[1])),
                          glm::length(glm::vec3(model[2]))});
            if (!view_frustum.intersectsSphere(center,
                                               mesh_component->mesh_->boundsRadius() * scale)) {
                return;
            }
            if (!mesh_component->submeshes_.empty()) {
                const float sub_scale =
                    std::max({glm::length(glm::vec3(model[0])),
                              glm::length(glm::vec3(model[1])),
                              glm::length(glm::vec3(model[2]))});
                for (const MeshComponent::SubMesh& sub : mesh_component->submeshes_) {
                    const glm::vec3 entity_center = glm::vec3(model[3]);
                    Mesh* sub_mesh =
                        selectSubmeshLod(sub, glm::length(camera.position() - entity_center));
                    if (sub_mesh == nullptr ||
                        (sub.material_ != nullptr && sub.material_->alpha_ < 1.0f)) {
                        continue;
                    }
                    const glm::vec3 sub_center =
                        glm::vec3(model * glm::vec4(sub_mesh->boundsCenter(), 1.0f));
                    if (!view_frustum.intersectsSphere(
                            sub_center, sub_mesh->boundsRadius() * sub_scale)) {
                        continue;
                    }
                    shadow_item_meshes_.push_back(sub_mesh);
                    shadow_item_models_.push_back(model);
                    shadow_item_albedos_.push_back(shadowAlphaTexture(sub.material_.get()));
                    const float cutoff = sub.material_ != nullptr &&
                                                 sub.material_->alpha_cutoff_ > 0.0f
                                             ? sub.material_->alpha_cutoff_
                                             : 0.5f;
                    shadow_item_cutoffs_.push_back(
                        &emissionTextureFor(glm::vec3(cutoff))->rhiTexture());
                }
                return;
            }
            const glm::vec3 entity_center = glm::vec3(model[3]);
            Mesh* entity_mesh = selectComponentLod(
                *mesh_component, glm::length(camera.position() - entity_center));
            if (entity_mesh == nullptr) {
                return;
            }
            shadow_item_meshes_.push_back(entity_mesh);
            shadow_item_models_.push_back(model);
            shadow_item_albedos_.push_back(shadowAlphaTexture(material.get()));
            const float item_cutoff =
                material != nullptr && material->alpha_cutoff_ > 0.0f
                    ? material->alpha_cutoff_
                    : 0.5f;
            shadow_item_cutoffs_.push_back(
                &emissionTextureFor(glm::vec3(item_cutoff))->rhiTexture());
        });
    }
    shadow_instance_keys_.clear();
    for (std::size_t i = 0; i < shadow_item_meshes_.size(); ++i) {
        shadow_instance_keys_.push_back(
            {reinterpret_cast<std::uintptr_t>(shadow_item_meshes_[i]),
             reinterpret_cast<std::uintptr_t>(shadow_item_albedos_[i]),
             reinterpret_cast<std::uintptr_t>(shadow_item_cutoffs_[i])});
    }
    buildInstanceGroups(shadow_instance_keys_, 2, shadow_instance_groups_);
    shadow_instanced_meshes_.clear();
    for (const InstanceGroup& group : shadow_instance_groups_) {
        if (!group.items_.empty()) {
            shadow_instanced_meshes_.insert(shadow_item_meshes_[group.items_.front()]);
        }
    }
    shadow_item_in_batch_.assign(shadow_item_meshes_.size(), false);
    std::size_t shadow_total = 0;
    for (const InstanceGroup& group : shadow_instance_groups_) {
        shadow_total += group.items_.size();
    }
    if (shadow_total > 0) {
        ensureShadowInstanceCapacity(static_cast<std::uint32_t>(shadow_total));
        shadow_instance_matrices_.resize(shadow_total);
        std::size_t shadow_cursor = 0;
        for (InstanceGroup& group : shadow_instance_groups_) {
            group.start_ = shadow_cursor;
            for (const std::size_t item_index : group.items_) {
                shadow_instance_matrices_[shadow_cursor++] = shadow_item_models_[item_index];
                shadow_item_in_batch_[item_index] = true;
            }
        }
        shadow_instance_buffers_[device_.frameSlot()]->updateRange(
            std::as_bytes(std::span(shadow_instance_matrices_)), 0);
    }

    // 蒙皮实体槽位预处理：关节矩阵与级联无关，只上传一次
    shadow_skinned_offsets_.clear();
    shadow_skinned_items_.clear();
    std::uint32_t skinned_slot = 0;
    // 大场景只遍历蒙皮登记列表；小场景走全场景遍历（列表不维护）
    const auto visit_skinned = [&](auto&& visit) {
        if (collect_cache_valid_) {
            for (const life::Handle<scene::Entity> handle : skinned_entities_) {
                const scene::Entity* entity = scene.getEntity(handle);
                if (entity != nullptr) {
                    visit(*entity, handle);
                }
            }
        } else {
            scene.forEachEntity(
                [&](life::Handle<scene::Entity> handle, const scene::Entity& entity) {
                    if (entity.get<SkinnedMeshComponent>() != nullptr) {
                        visit(entity, handle);
                    }
                });
        }
    };
    visit_skinned([&](const scene::Entity& entity,
                      life::Handle<scene::Entity> handle) {
        const auto* skinned = entity.get<SkinnedMeshComponent>();
        if (skinned == nullptr || skinned->mesh_ == nullptr || skinned->model_ == nullptr) {
            return;
        }
        if (skinned_slot >= kSceneSkinnedSlots) {
            return;
        }
        if (!entity.visible()) {
            return;
        }
        const auto& material = skinned->material_;
        if (material != nullptr && material->alpha_ < 1.0f) {
            return;  // 透明蒙皮不投影
        }
        SkinnedDrawItem item{};
        item.component_ = skinned;
        item.model_ = scene.worldMatrix(handle);
        std::uint32_t offset = 0;
        if (!prepareSkinnedSlot(item, skinned_slot, offset)) {
            return;
        }
        shadow_skinned_offsets_.emplace(skinned, offset);
        shadow_skinned_items_.emplace_back(skinned, item.model_);
        ++skinned_slot;
    });

    rhi::RenderPassDesc pass{};
    pass.depth_target_ = shadow_target_.get();
    pass.clear_depth_ = true;
    commands.beginPass(pass);

    for (std::size_t cascade = 0; cascade < kCascadeCount; ++cascade) {
        light_view_projection_ = cascade_matrices_[cascade];
        const Frustum light_frustum = Frustum::fromMatrix(light_view_projection_);

        // 实例化批次：一次绘制同网格的全部实例
        if (!shadow_instance_groups_.empty() && shadow_instanced_pipeline_ != nullptr) {
            rhi::Buffer& shadow_buffer = *shadow_instance_buffers_[device_.frameSlot()];
            commands.bindPipeline(*shadow_instanced_pipeline_);
            for (const InstanceGroup& group : shadow_instance_groups_) {
                if (group.items_.empty()) {
                    continue;
                }
                Mesh* mesh = shadow_item_meshes_[group.items_.front()];
                rhi::Texture* albedo = shadow_item_albedos_[group.items_.front()];
                commands.bindTexture(
                    albedo != nullptr ? *albedo : white_texture_->rhiTexture(),
                    rhi::TextureSlot::Albedo);
                commands.bindTexture(*shadow_item_cutoffs_[group.items_.front()],
                                     rhi::TextureSlot::Normal);
                commands.bindVertexBuffer(mesh->vertexBuffer());
                commands.bindIndexBuffer(mesh->indexBuffer());
                commands.bindInstanceBuffer(
                    shadow_buffer,
                    static_cast<std::uint32_t>(group.start_ * sizeof(glm::mat4)));
                const ShadowPushConstants push{light_view_projection_, glm::mat4(1.0f)};
                commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
                commands.drawIndexedInstanced(mesh->indexCount(),
                                              static_cast<std::uint32_t>(group.items_.size()));
            }
        }

        commands.bindPipeline(*shadow_pipeline_);
        // 蒙皮阴影不做 alpha 裁剪：绑定白纹理占住 set1，set2 用中性 cutoff
        commands.bindTexture(white_texture_->rhiTexture(), rhi::TextureSlot::Albedo);
        commands.bindTexture(emissionTextureFor(glm::vec3(0.5f))->rhiTexture(),
                             rhi::TextureSlot::Normal);
        bool bound_skinned_pipeline = false;
        // 蒙皮：遍历收集列表（每帧已按可见/不透明/槽位过滤）
        for (const auto& [skinned, model] : shadow_skinned_items_) {
            if (skinned_shadow_pipeline_ == nullptr) {
                break;
            }
            const auto offset_it = shadow_skinned_offsets_.find(skinned);
            if (offset_it == shadow_skinned_offsets_.end()) {
                continue;
            }
            const glm::vec3 center =
                glm::vec3(model * glm::vec4(skinned->mesh_->boundsCenter(), 1.0f));
            const float scale =
                std::max({glm::length(glm::vec3(model[0])), glm::length(glm::vec3(model[1])),
                          glm::length(glm::vec3(model[2]))});
            if (!light_frustum.intersectsSphere(center, skinned->mesh_->boundsRadius() * scale)) {
                continue;
            }
            if (!bound_skinned_pipeline) {
                commands.bindPipeline(*skinned_shadow_pipeline_);
                bound_skinned_pipeline = true;
            }
            commands.bindUniformBuffer(*frame_uniforms_[device_.frameSlot()]);
            commands.bindVertexBuffer(skinned->mesh_->vertexBuffer());
            commands.bindIndexBuffer(skinned->mesh_->indexBuffer());
            commands.bindJointBuffer(*skinned_joint_buffers_[device_.frameSlot()],
                                     offset_it->second);
            const ShadowPushConstants push{light_view_projection_, model};
            commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
            commands.drawIndexed(skinned->mesh_->indexCount());
        }
        // 普通网格：只遍历阴影收集结果（未进入实例化批次的），不再每级联遍历场景
        for (std::size_t item_index = 0; item_index < shadow_item_meshes_.size(); ++item_index) {
            if (shadow_item_in_batch_[item_index]) {
                continue;
            }
            Mesh& mesh = *shadow_item_meshes_[item_index];
            const glm::mat4& model = shadow_item_models_[item_index];
            const glm::vec3 center =
                glm::vec3(model * glm::vec4(mesh.boundsCenter(), 1.0f));
            const float scale =
                std::max({glm::length(glm::vec3(model[0])), glm::length(glm::vec3(model[1])),
                          glm::length(glm::vec3(model[2]))});
            if (!light_frustum.intersectsSphere(center, mesh.boundsRadius() * scale)) {
                continue;
            }
            if (bound_skinned_pipeline) {
                commands.bindPipeline(*shadow_pipeline_);
                bound_skinned_pipeline = false;
            }
            const ShadowPushConstants push{light_view_projection_, model};
            commands.pushConstants(&push, static_cast<std::uint32_t>(sizeof(push)));
            rhi::Texture* albedo = shadow_item_albedos_[item_index];
            commands.bindTexture(
                albedo != nullptr ? *albedo : white_texture_->rhiTexture(),
                rhi::TextureSlot::Albedo);
            commands.bindTexture(*shadow_item_cutoffs_[item_index],
                                 rhi::TextureSlot::Normal);
            commands.bindVertexBuffer(mesh.vertexBuffer());
            commands.bindIndexBuffer(mesh.indexBuffer());
            commands.drawIndexed(mesh.indexCount());
        }
    }
    commands.endPass();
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

    // Toon 几何描边：双面渲染挤出外壳（RHI 无 front-only 剔除；
    // 本体后画覆盖内部，轮廓处保留深色外壳）
    {
        const std::vector<std::byte> outline_vertex =
            readBinaryFile(std::format("{}/toon_outline.vert.spv", shader_dir));
        const std::vector<std::byte> outline_fragment =
            readBinaryFile(std::format("{}/toon_outline.frag.spv", shader_dir));
        rhi::PipelineDesc desc{};
        desc.vertexShader_ = outline_vertex;
        desc.fragmentShader_ = outline_fragment;
        desc.vertexLayout_ = {.stride_ = static_cast<std::uint32_t>(sizeof(Vertex)),
                              .attributes_ = attributes};
        desc.depthTest_ = true;
        // 双面外壳先画且不写深度：正面外壳比本体更近，若写深度会挡住本体；
        // 本体随后写深度覆盖内部，轮廓处保留外壳像素
        desc.depthWrite_ = false;
        desc.cullBack_ = false;
        desc.pushConstantSize_ = static_cast<std::uint32_t>(sizeof(PushConstants));
        desc.uniformBuffer_ = true;
        desc.texture_ = false;
        desc.blend_ = false;
        if (scene_format_.has_value()) {
            desc.color_format_ = *scene_format_;
        }
        toon_outline_pipeline_ = device.createPipeline(desc);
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

    // cube 探针 GGX 预过滤：采样捕获的 cube base，渲染到目标 cube 的逐面/mip
    {
        const std::vector<std::byte> prefilter_fragment =
            readBinaryFile(std::format("{}/prefilter_cube.frag.spv", shader_dir));
        const auto make_prefilter = [&](rhi::RenderTargetFormat format) {
            rhi::PipelineDesc desc{};
            desc.vertexShader_ = fullscreen_vertex;
            desc.fragmentShader_ = prefilter_fragment;
            desc.vertexLayout_ = {};
            desc.depthTest_ = false;
            desc.depthWrite_ = false;
            desc.cullBack_ = false;
            desc.texture_ = true;
            desc.pushConstantSize_ = 16U;  // roughness + face + padding
            desc.pushConstantsToFragment_ = true;
            desc.color_format_ = format;
            desc.sample_count_ = 1;
            return device.createPipeline(desc);
        };
        probe_prefilter_rgba_pipeline_ =
            make_prefilter(rhi::RenderTargetFormat::Rgba8Srgb);
        probe_prefilter_bgra_pipeline_ =
            make_prefilter(rhi::RenderTargetFormat::Bgra8Srgb);
    }

    // 远景 impostor：billboard.vert + 默认 Lambert 片元
    {
        const std::vector<std::byte> billboard_vertex =
            readBinaryFile(std::format("{}/billboard.vert.spv", shader_dir));
        const std::vector<std::byte> object_fragment =
            readBinaryFile(std::format("{}/object.frag.spv", shader_dir));
        rhi::PipelineDesc desc{};
        desc.vertexShader_ = billboard_vertex;
        desc.fragmentShader_ = object_fragment;
        desc.vertexLayout_ = {.stride_ = static_cast<std::uint32_t>(sizeof(Vertex)),
                              .attributes_ = attributes};
        desc.depthTest_ = true;
        desc.depthWrite_ = true;
        desc.cullBack_ = false;
        desc.pushConstantSize_ = static_cast<std::uint32_t>(sizeof(PushConstants));
        desc.pushConstantsToFragment_ = true;
        desc.uniformBuffer_ = true;
        desc.texture_ = true;
        if (scene_format_.has_value()) {
            desc.color_format_ = *scene_format_;
        }
        impostor_pipeline_ = device.createPipeline(desc);
    }

    // 粒子 billboard：实例化 quad、alpha 混合、深度测试开/写关
    {
        const std::vector<std::byte> particle_vertex =
            readBinaryFile(std::format("{}/particle.vert.spv", shader_dir));
        const std::vector<std::byte> particle_fragment =
            readBinaryFile(std::format("{}/particle.frag.spv", shader_dir));
        const rhi::VertexAttribute particle_attributes[] = {
            {.location_ = 0,
             .offset_ = static_cast<std::uint32_t>(offsetof(ParticleVertex, position_)),
             .componentCount_ = 2},
            {.location_ = 1,
             .offset_ = static_cast<std::uint32_t>(offsetof(ParticleVertex, uv_)),
             .componentCount_ = 2},
            {.location_ = 2, .offset_ = 0, .componentCount_ = 3, .binding_ = 1},
            {.location_ = 3,
             .offset_ = static_cast<std::uint32_t>(offsetof(ParticleInstance, size_)),
             .componentCount_ = 1,
             .binding_ = 1},
            {.location_ = 4,
             .offset_ = static_cast<std::uint32_t>(offsetof(ParticleInstance, color_)),
             .componentCount_ = 4,
             .binding_ = 1},
        };
        rhi::PipelineDesc desc{};
        desc.vertexShader_ = particle_vertex;
        desc.fragmentShader_ = particle_fragment;
        desc.vertexLayout_ = {
            .stride_ = static_cast<std::uint32_t>(sizeof(ParticleVertex)),
            .attributes_ = particle_attributes,
            .instance_stride_ = static_cast<std::uint32_t>(sizeof(ParticleInstance)),
        };
        desc.depthTest_ = true;
        desc.depthWrite_ = false;
        desc.cullBack_ = false;
        desc.pushConstantSize_ = static_cast<std::uint32_t>(sizeof(ParticlePushConstants));
        desc.pushConstantsToFragment_ = true;
        desc.uniformBuffer_ = true;
        desc.texture_ = true;
        desc.blend_ = true;
        if (scene_format_.has_value()) {
            desc.color_format_ = *scene_format_;
        }
        particle_pipeline_ = device.createPipeline(desc);
    }

    // 速度缓冲：当前/上一帧模型矩阵差，输出 UV 空间运动矢量（Rgba16Float）
    {
        const std::vector<std::byte> velocity_vertex =
            readBinaryFile(std::format("{}/velocity.vert.spv", shader_dir));
        const std::vector<std::byte> velocity_fragment =
            readBinaryFile(std::format("{}/velocity.frag.spv", shader_dir));
        rhi::PipelineDesc desc{};
        desc.vertexShader_ = velocity_vertex;
        desc.fragmentShader_ = velocity_fragment;
        const rhi::VertexAttribute velocity_attributes[] = {
            {.location_ = 0,
             .offset_ = static_cast<std::uint32_t>(offsetof(Vertex, position_)),
             .componentCount_ = 3}};
        desc.vertexLayout_ = {
            .stride_ = static_cast<std::uint32_t>(sizeof(Vertex)),
            .attributes_ = velocity_attributes};
        desc.depthTest_ = false;
        desc.depthWrite_ = false;
        // 只画正面：无深度缓冲时避免背面覆盖可见面的速度
        desc.cullBack_ = true;
        desc.pushConstantSize_ = static_cast<std::uint32_t>(sizeof(glm::mat4) * 2U);
        desc.uniformBuffer_ = true;
        desc.color_format_ = rhi::RenderTargetFormat::Rgba16Float;
        velocity_pipeline_ = device.createPipeline(desc);
        // 提供上一帧深度时用深度测试版本（保留上一帧遮挡关系）
        desc.depthTest_ = true;
        velocity_pipeline_depth_ = device.createPipeline(desc);
    }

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
        const auto make_skinned_desc = [&](bool cull_back, bool transparent,
                                           const std::vector<std::byte>& fragment) {
            rhi::PipelineDesc desc{};
            desc.vertexShader_ = skinned_vertex;
            desc.fragmentShader_ = fragment;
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
        skinned_pipeline_ = device.createPipeline(make_skinned_desc(true, false, skinned_fragment));
        skinned_pipeline_double_ =
            device.createPipeline(make_skinned_desc(false, false, skinned_fragment));
        skinned_transparent_ =
            device.createPipeline(make_skinned_desc(false, true, skinned_fragment));
        skinned_transparent_culled_ =
            device.createPipeline(make_skinned_desc(true, true, skinned_fragment));

        // 蒙皮 PBR 片元（法线/ORM 贴图在 PBR 着色器生效）
        const std::vector<std::byte> skinned_pbr_fragment =
            readBinaryFile(std::format("{}/pbr.frag.spv", shader_dir));
        skinned_pbr_ = device.createPipeline(make_skinned_desc(true, false, skinned_pbr_fragment));
        skinned_pbr_double_ =
            device.createPipeline(make_skinned_desc(false, false, skinned_pbr_fragment));

        // 蒙皮 Toon：此前蒙皮 Toon 复用 object.frag，色阶参数被地形 splat
        // 分支误读导致整体发白；这里用真正的 toon.frag
        const std::vector<std::byte> skinned_toon_fragment =
            readBinaryFile(std::format("{}/toon.frag.spv", shader_dir));
        skinned_toon_ = device.createPipeline(make_skinned_desc(true, false, skinned_toon_fragment));
        skinned_toon_double_ =
            device.createPipeline(make_skinned_desc(false, false, skinned_toon_fragment));
        skinned_toon_transparent_ =
            device.createPipeline(make_skinned_desc(false, true, skinned_toon_fragment));
        skinned_toon_transparent_culled_ =
            device.createPipeline(make_skinned_desc(true, true, skinned_toon_fragment));

        // Toon 蒙皮描边：蒙皮顶点 + 沿逆转置法线挤出，双面、不写深度
        {
            const std::vector<std::byte> outline_vertex = readBinaryFile(
                std::format("{}/skinned_outline.vert.spv", shader_dir));
            const std::vector<std::byte> outline_fragment =
                readBinaryFile(std::format("{}/toon_outline.frag.spv", shader_dir));
            rhi::PipelineDesc desc{};
            desc.vertexShader_ = outline_vertex;
            desc.fragmentShader_ = outline_fragment;
            desc.vertexLayout_ = {.stride_ = static_cast<std::uint32_t>(sizeof(SkinnedVertex)),
                                  .attributes_ = skinned_attributes};
            desc.depthTest_ = true;
            desc.depthWrite_ = false;
            desc.cullBack_ = false;
            desc.pushConstantSize_ = static_cast<std::uint32_t>(sizeof(PushConstants));
            desc.uniformBuffer_ = true;
            desc.texture_ = false;
            desc.blend_ = false;
            if (scene_format_.has_value()) {
                desc.color_format_ = *scene_format_;
            }
            skinned_toon_outline_pipeline_ = device.createPipeline(desc);
        }

        // 实例化蒙皮：顶点属性 0-5 + 实例模型矩阵 6-9（binding 1）
        const std::vector<std::byte> skinned_instanced_vertex =
            readBinaryFile(std::format("{}/skinned_instanced.vert.spv", shader_dir));
        const rhi::VertexAttribute skinned_instanced_attributes[] = {
            {.location_ = 0,
             .offset_ = static_cast<std::uint32_t>(offsetof(SkinnedVertex, position_)),
             .componentCount_ = 3},
            {.location_ = 1,
             .offset_ = static_cast<std::uint32_t>(offsetof(SkinnedVertex, normal_)),
             .componentCount_ = 3},
            {.location_ = 2,
             .offset_ = static_cast<std::uint32_t>(offsetof(SkinnedVertex, uv_)),
             .componentCount_ = 2},
            {.location_ = 3,
             .offset_ = static_cast<std::uint32_t>(offsetof(SkinnedVertex, color_)),
             .componentCount_ = 3},
            {.location_ = 4,
             .offset_ = static_cast<std::uint32_t>(offsetof(SkinnedVertex, joints_)),
             .componentCount_ = 4,
             .format_ = rhi::VertexFormat::Uint},
            {.location_ = 5,
             .offset_ = static_cast<std::uint32_t>(offsetof(SkinnedVertex, weights_)),
             .componentCount_ = 4},
            {.location_ = 6, .offset_ = 0, .componentCount_ = 4, .binding_ = 1},
            {.location_ = 7, .offset_ = 16, .componentCount_ = 4, .binding_ = 1},
            {.location_ = 8, .offset_ = 32, .componentCount_ = 4, .binding_ = 1},
            {.location_ = 9, .offset_ = 48, .componentCount_ = 4, .binding_ = 1},
        };
        const auto make_skinned_instanced_desc = [&](bool cull_back, bool transparent,
                                                     const std::vector<std::byte>& fragment) {
            rhi::PipelineDesc desc{};
            desc.vertexShader_ = skinned_instanced_vertex;
            desc.fragmentShader_ = fragment;
            desc.vertexLayout_ = {
                .stride_ = static_cast<std::uint32_t>(sizeof(SkinnedVertex)),
                .attributes_ = skinned_instanced_attributes,
                .instance_stride_ = static_cast<std::uint32_t>(sizeof(glm::mat4))};
            desc.depthTest_ = true;
            // 透明批次不写深度（与逐物体透明蒙皮管线一致），避免互相裁掉
            desc.depthWrite_ = !transparent;
            desc.cullBack_ = cull_back;
            desc.blend_ = transparent;
            desc.pushConstantSize_ = static_cast<std::uint32_t>(sizeof(PushConstants));
            desc.pushConstantsToFragment_ = true;
            desc.uniformBuffer_ = true;
            desc.texture_ = true;
            if (scene_format_.has_value()) {
                desc.color_format_ = *scene_format_;
            }
            return desc;
        };
        skinned_instanced_ =
            device.createPipeline(make_skinned_instanced_desc(true, false, skinned_fragment));
        skinned_instanced_double_ =
            device.createPipeline(make_skinned_instanced_desc(false, false, skinned_fragment));
        skinned_instanced_toon_ = device.createPipeline(
            make_skinned_instanced_desc(true, false, skinned_toon_fragment));
        skinned_instanced_toon_double_ = device.createPipeline(
            make_skinned_instanced_desc(false, false, skinned_toon_fragment));
        ensureSkinnedInstanceCapacity(kInstanceCapacityInitial);

        // 蒙皮速度管线：skinned 顶点布局 + 当前/上一帧模型矩阵
        const std::vector<std::byte> velocity_skinned_vertex =
            readBinaryFile(std::format("{}/velocity_skinned.vert.spv", shader_dir));
        const std::vector<std::byte> velocity_fragment =
            readBinaryFile(std::format("{}/velocity.frag.spv", shader_dir));
        rhi::PipelineDesc desc{};
        desc.vertexShader_ = velocity_skinned_vertex;
        desc.fragmentShader_ = velocity_fragment;
        desc.vertexLayout_ = {.stride_ = static_cast<std::uint32_t>(sizeof(SkinnedVertex)),
                              .attributes_ = skinned_attributes};
        desc.depthTest_ = false;
        desc.depthWrite_ = false;
        desc.cullBack_ = true;
        desc.pushConstantSize_ = static_cast<std::uint32_t>(sizeof(glm::mat4) * 2U);
        desc.uniformBuffer_ = true;
        desc.color_format_ = rhi::RenderTargetFormat::Rgba16Float;
        velocity_skinned_pipeline_ = device.createPipeline(desc);
        desc.depthTest_ = true;
        velocity_skinned_pipeline_depth_ = device.createPipeline(desc);
    }

    // 实例化：顶点属性 binding 0，实例模型矩阵 4 列走 binding 1（PER_INSTANCE）
    {
        const std::vector<std::byte> instanced_vertex =
            readBinaryFile(std::format("{}/instanced.vert.spv", shader_dir));
        const char* instanced_fragments[3] = {"object.frag.spv", "pbr.frag.spv",
                                              "toon.frag.spv"};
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
            {.location_ = 8, .offset_ = 64, .componentCount_ = 4, .binding_ = 1},
            {.location_ = 9, .offset_ = 80, .componentCount_ = 4, .binding_ = 1},
            {.location_ = 10, .offset_ = 96, .componentCount_ = 4, .binding_ = 1},
        };
        const auto make_instanced_desc = [&](bool cull_back,
                                             const std::vector<std::byte>& fragment,
                                             bool transparent) {
            rhi::PipelineDesc desc{};
            desc.vertexShader_ = instanced_vertex;
            desc.fragmentShader_ = fragment;
            desc.vertexLayout_ = {.stride_ = static_cast<std::uint32_t>(sizeof(Vertex)),
                                  .attributes_ = instanced_attributes,
                                  .instance_stride_ =
                                      static_cast<std::uint32_t>(sizeof(InstanceTransform))};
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
        for (std::size_t model = 0; model < instanced_pipelines_.size(); ++model) {
            const std::vector<std::byte> fragment = readBinaryFile(
                std::format("{}/{}", shader_dir, instanced_fragments[model]));
            InstancedPipelineSet& set = instanced_pipelines_[model];
            set.single_ = device.createPipeline(make_instanced_desc(true, fragment, false));
            set.double_ = device.createPipeline(make_instanced_desc(false, fragment, false));
            set.transparent_ =
                device.createPipeline(make_instanced_desc(false, fragment, true));
            set.transparent_culled_ =
                device.createPipeline(make_instanced_desc(true, fragment, true));
        }

        // Toon 描边实例化：复用实例变换（model + 逆转置法线矩阵），
        // 双面、不写深度（外壳先画，本体随后覆盖内部）
        {
            const std::vector<std::byte> outline_instanced_vertex = readBinaryFile(
                std::format("{}/toon_outline_instanced.vert.spv", shader_dir));
            const std::vector<std::byte> outline_fragment =
                readBinaryFile(std::format("{}/toon_outline.frag.spv", shader_dir));
            rhi::PipelineDesc desc{};
            desc.vertexShader_ = outline_instanced_vertex;
            desc.fragmentShader_ = outline_fragment;
            desc.vertexLayout_ = {.stride_ = static_cast<std::uint32_t>(sizeof(Vertex)),
                                  .attributes_ = instanced_attributes,
                                  .instance_stride_ =
                                      static_cast<std::uint32_t>(sizeof(InstanceTransform))};
            desc.depthTest_ = true;
            desc.depthWrite_ = false;
            desc.cullBack_ = false;
            desc.pushConstantSize_ = static_cast<std::uint32_t>(sizeof(PushConstants));
            desc.uniformBuffer_ = true;
            desc.texture_ = false;
            desc.blend_ = false;
            if (scene_format_.has_value()) {
                desc.color_format_ = *scene_format_;
            }
            toon_outline_instanced_pipeline_ = device.createPipeline(desc);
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
