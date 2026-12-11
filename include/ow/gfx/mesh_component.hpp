// 网格组件：实体渲染一个共享网格资产，可附带共享材质。
// 所有权：共享指针——网格/材质生命周期独立于实体，同一资源可被任意多个实体复用。
// 序列化：优先保存资产名（asset_name_/material_name_）；没有资产名的匿名网格/材质
//         内嵌几何与常用材质参数，加载后由带 Device 的 resolveSceneAssets 重建。
//         基础网格、材质、子网格、LOD 链与纹理可内嵌；KTX2/BC7 保留原始层级。

#pragma once

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ow/gfx/clusterized_mesh.hpp"
#include "ow/gfx/material.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/scene/scene.hpp"

namespace ow::asset {
class AssetManager;
} // namespace ow::asset

namespace ow::rhi {
class Device;
} // namespace ow::rhi

namespace ow::gfx {

class Mesh;

struct MeshComponent final : scene::Component {
    // 一级子网格：每个 primitive 独立 mesh + material（多材质文件资产）。
    // 非空时渲染与 SDF 收集按子网格展开，mesh_/material_ 仅作兼容/包围盒基准。
    struct SubMesh {
        std::shared_ptr<Mesh> mesh_;
        std::shared_ptr<Material> material_;
        std::string asset_name_;
        std::string material_name_;
        // 子网格级 LOD 链（与组件级语义一致：按距离从近到远）
        std::vector<std::shared_ptr<Mesh>> lod_meshes_;
        std::vector<float> lod_max_distances_;
        std::vector<std::string> lod_asset_names_;
        // 子网格级虚拟几何（非空 = 该子网格走 cluster 间接绘制）
        std::vector<MeshCluster> clusters_;
        // cluster 简化 LOD 索引（全局顶点索引，所有簇拼接；clusters_ 的
        // lod_first_index_/lod_index_count_ 指向这里）
        std::vector<std::uint32_t> cluster_lod_indices_;
    };
    std::vector<SubMesh> submeshes_;
    std::shared_ptr<Mesh> mesh_;
    std::shared_ptr<Material> material_;  // 可空：渲染器使用默认材质
    // 可选 LOD 链：按距离从近到远；非空时渲染器按距离选择网格（忽略 mesh_），
    // lod_max_distances_ 与 lod_meshes_ 等长且严格递增（最后一级可填大数）
    std::vector<std::shared_ptr<Mesh>> lod_meshes_;
    std::vector<float> lod_max_distances_;
    // 非空 = 虚拟几何（cluster 层级）路径：渲染器逐 cluster 视锥剔除 + 间接绘制。
    // 与 lod_meshes_ 互斥（clusters_ 优先）；阶段 1 仅支持不透明材质。
    std::vector<MeshCluster> clusters_;
    // cluster 简化 LOD 索引（全局顶点索引，所有簇拼接）
    std::vector<std::uint32_t> cluster_lod_indices_;
    // 远景 impostor：距离超过 impostor_distance_ 时改画相机朝向的 billboard。
    // impostor_size_ 是本地空间的宽/高（会乘实体缩放）；纹理由美术工具/离线流程生成。
    std::shared_ptr<Texture> impostor_texture_;
    std::string impostor_asset_name_;
    glm::vec2 impostor_size_{1.0f, 1.0f};
    float impostor_distance_ = 1.0e9f;
    // 序列化用 LOD 资产名（与 lod_meshes_ 一一对应；运行时挂指针也必须带名字才能存档）
    std::vector<std::string> lod_asset_names_;
    std::string asset_name_;              // 网格资产名（序列化用）
    std::string material_name_;           // 材质资产名（序列化用）
    // 匿名网格/材质的内嵌数据：加载后由带 Device 的 resolveSceneAssets 重建。
    // 保留数据便于再次保存；纹理不内嵌。
    struct EmbeddedSurface {
        std::vector<Vertex> vertices_;
        std::vector<std::uint32_t> indices_;
    };
    struct EmbeddedTexture {
        std::uint32_t width_ = 0;
        std::uint32_t height_ = 0;
        bool srgb_ = true;
        rhi::TextureFormat format_ = rhi::TextureFormat::Rgba8Unorm;
        std::vector<std::byte> pixels_;
        // KTX2 原始层级（BC7 等无 CPU RGBA 的纹理）
        std::shared_ptr<const Ktx2Image> ktx2_;
    };
    struct EmbeddedSubmesh {
        EmbeddedSurface base_;
        bool has_material_ = false;
        Material material_;
        std::vector<std::pair<std::string, EmbeddedTexture>> textures_;
        std::vector<EmbeddedSurface> lods_;
    };
    struct EmbeddedMesh {
        EmbeddedSurface base_;
        bool has_material_ = false;
        Material material_;
        std::vector<std::pair<std::string, EmbeddedTexture>> textures_;
        std::vector<EmbeddedSubmesh> submeshes_;
        std::vector<EmbeddedSurface> lods_;
    };
    std::optional<EmbeddedMesh> embedded_;
    // 稳定 SDF 实例 ID：流送分块卸载/重载后保持同一 SDF/GI 身份。
    // 0 = 由实体句柄推导（普通场景）；非 0 时 SDF delta 按该 ID 匹配。
    std::uint64_t sdf_instance_id_ = 0;

    MeshComponent() = default;
    explicit MeshComponent(std::shared_ptr<Mesh> mesh,
                           std::shared_ptr<Material> material = nullptr,
                           std::string asset_name = {},
                           std::string material_name = {})
        : mesh_(std::move(mesh)), material_(std::move(material)),
          asset_name_(std::move(asset_name)), material_name_(std::move(material_name)) {}
};

// 单实体资产解析：按资产名解析网格/材质引用（流送挂载单个实体时使用）
void resolveEntityAssets(scene::Entity& entity, const asset::AssetManager& assets);
// 带 Device：在按名解析后，用内嵌几何/材质参数重建匿名资源
void resolveEntityAssets(scene::Entity& entity, const asset::AssetManager& assets,
                         rhi::Device& device);

// 整场景资产解析
void resolveSceneAssets(scene::Scene& scene, const asset::AssetManager& assets);
void resolveSceneAssets(scene::Scene& scene, const asset::AssetManager& assets,
                        rhi::Device& device);

// 场景加载后按资产名解析网格/材质引用；缺失时保留空指针并记录警告。
// 引擎不假设资产命名策略，解析入口由应用显式调用。
void resolveSceneAssets(scene::Scene& scene, const asset::AssetManager& assets);

} // namespace ow::gfx
