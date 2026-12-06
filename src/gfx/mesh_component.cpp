// 网格组件实现：序列化编解码与资产解析。

#include "ow/gfx/mesh_component.hpp"

#include <stdexcept>
#include <string>

#include "ow/asset/asset_manager.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/log.hpp"
#include "ow/scene/serialize.hpp"

namespace ow::gfx {

void toJson(const MeshComponent& component, scene::Json& json) {
    if (component.asset_name_.empty() && component.mesh_ != nullptr) {
        // 运行时直接挂网格但没有资产名：存档无法还原，明确失败而不是静默丢失
        throw std::runtime_error("网格组件缺少资产名，无法序列化（创建时传入资产名）");
    }
    if (!component.asset_name_.empty()) {
        json["asset"] = component.asset_name_;
    }
    if (!component.material_name_.empty()) {
        json["material"] = component.material_name_;
    }
    if (component.sdf_instance_id_ != 0) {
        json["sdf_instance_id"] = component.sdf_instance_id_;
    }
    if (!component.submeshes_.empty()) {
        scene::Json array = scene::Json::array();
        for (const MeshComponent::SubMesh& submesh : component.submeshes_) {
            scene::Json item;
            if (!submesh.asset_name_.empty()) {
                item["asset"] = submesh.asset_name_;
            }
            if (!submesh.material_name_.empty()) {
                item["material"] = submesh.material_name_;
            }
            if (!submesh.lod_asset_names_.empty()) {
                item["lod_assets"] = submesh.lod_asset_names_;
                item["lod_max_distances"] = submesh.lod_max_distances_;
            }
            array.push_back(std::move(item));
        }
        json["submeshes"] = std::move(array);
    }
    if (!component.lod_asset_names_.empty()) {
        if (!component.lod_meshes_.empty() &&
            component.lod_asset_names_.size() != component.lod_meshes_.size()) {
            throw std::runtime_error("LOD 链缺少资产名，无法序列化（lod_asset_names_ 必须等长）");
        }
        json["lod_assets"] = component.lod_asset_names_;
        json["lod_max_distances"] = component.lod_max_distances_;
    }
    if (!component.impostor_asset_name_.empty()) {
        json["impostor_asset"] = component.impostor_asset_name_;
        json["impostor_size"] = {component.impostor_size_.x, component.impostor_size_.y};
        json["impostor_distance"] = component.impostor_distance_;
    }
}

void fromJson(MeshComponent& component, const scene::Json& json) {
    component.asset_name_ = json.value("asset", std::string{});
    component.material_name_ = json.value("material", std::string{});
    component.sdf_instance_id_ = json.value("sdf_instance_id", 0ULL);
    component.impostor_asset_name_ = json.value("impostor_asset", std::string{});
    component.impostor_distance_ = json.value("impostor_distance", 1.0e9f);
    if (json.contains("impostor_size") && json.at("impostor_size").size() >= 2) {
        component.impostor_size_ = {json.at("impostor_size")[0].get<float>(),
                                    json.at("impostor_size")[1].get<float>()};
    }
    component.submeshes_.clear();
    if (json.contains("submeshes")) {
        for (const scene::Json& item : json.at("submeshes")) {
            MeshComponent::SubMesh submesh;
            submesh.asset_name_ = item.value("asset", std::string{});
            submesh.material_name_ = item.value("material", std::string{});
            if (item.contains("lod_assets")) {
                submesh.lod_asset_names_ =
                    item.at("lod_assets").get<std::vector<std::string>>();
                submesh.lod_max_distances_ =
                    item.at("lod_max_distances").get<std::vector<float>>();
            }
            component.submeshes_.push_back(std::move(submesh));
        }
    }
    if (json.contains("lod_assets")) {
        component.lod_asset_names_ = json.at("lod_assets").get<std::vector<std::string>>();
        component.lod_max_distances_ =
            json.at("lod_max_distances").get<std::vector<float>>();
        if (component.lod_max_distances_.size() != component.lod_asset_names_.size()) {
            throw std::runtime_error("LOD 资产名与距离数量不一致");
        }
    }
}

void resolveEntityAssets(scene::Entity& entity, const asset::AssetManager& assets) {
    auto* component = entity.get<MeshComponent>();
    if (component == nullptr) {
        return;
    }
    if (!component->asset_name_.empty()) {
        component->mesh_ = assets.find<Mesh>(component->asset_name_);
        if (component->mesh_ == nullptr) {
            OW_LOG_WARN("实体引用的网格资产不存在：{}", component->asset_name_);
        }
    }
    if (!component->material_name_.empty()) {
        component->material_ = assets.find<Material>(component->material_name_);
        if (component->material_ == nullptr) {
            OW_LOG_WARN("实体引用的材质资产不存在：{}", component->material_name_);
        }
    }
    // 子网格：按资产名解析；第一个子网格同时作为基础 mesh_/material_（兼容
    // 包围盒/收集缓存），渲染与 SDF 收集会按 submeshes_ 展开
    for (MeshComponent::SubMesh& submesh : component->submeshes_) {
        if (!submesh.asset_name_.empty()) {
            submesh.mesh_ = assets.find<Mesh>(submesh.asset_name_);
            if (submesh.mesh_ == nullptr) {
                OW_LOG_WARN("子网格资产不存在：{}", submesh.asset_name_);
            }
        }
        if (!submesh.material_name_.empty()) {
            submesh.material_ = assets.find<Material>(submesh.material_name_);
        }
        submesh.lod_meshes_.clear();
        submesh.lod_meshes_.reserve(submesh.lod_asset_names_.size());
        for (const std::string& name : submesh.lod_asset_names_) {
            submesh.lod_meshes_.push_back(assets.find<Mesh>(name));
        }
    }
    if (!component->submeshes_.empty()) {
        if (component->mesh_ == nullptr && component->submeshes_.front().mesh_ != nullptr) {
            component->mesh_ = component->submeshes_.front().mesh_;
            component->material_ = component->submeshes_.front().material_;
        }
    }
    if (!component->impostor_asset_name_.empty()) {
        component->impostor_texture_ =
            assets.find<Texture>(component->impostor_asset_name_);
        if (component->impostor_texture_ == nullptr) {
            OW_LOG_WARN("实体引用的 impostor 贴图不存在：{}",
                        component->impostor_asset_name_);
        }
    }
    // LOD 链：按资产名解析，缺失项保留空指针并告警（渲染器跳过空 LOD 级）
    if (!component->lod_asset_names_.empty()) {
        component->lod_meshes_.clear();
        component->lod_meshes_.reserve(component->lod_asset_names_.size());
        for (const std::string& name : component->lod_asset_names_) {
            std::shared_ptr<Mesh> lod = assets.find<Mesh>(name);
            if (lod == nullptr) {
                OW_LOG_WARN("实体引用的 LOD 网格资产不存在：{}", name);
            }
            component->lod_meshes_.push_back(std::move(lod));
        }
    }
}

void resolveSceneAssets(scene::Scene& scene, const asset::AssetManager& assets) {
    scene.forEachEntity([&](life::Handle<scene::Entity>, scene::Entity& entity) {
        resolveEntityAssets(entity, assets);
    });
}

} // namespace ow::gfx

// 组件注册名 "mesh"：场景文件中的键名
OW_REGISTER_COMPONENT_SERIALIZED(mesh, ow::gfx::MeshComponent);
