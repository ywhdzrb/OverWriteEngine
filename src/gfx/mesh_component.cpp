// 网格组件实现：序列化编解码与资产解析。

#include "ow/gfx/mesh_component.hpp"

#include <stdexcept>
#include <span>
#include <string>

#include "ow/asset/asset_manager.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/log.hpp"
#include "ow/scene/serialize.hpp"

namespace ow::gfx {
namespace {

scene::Json materialToJson(const Material& material) {
    scene::Json json;
    json["base_color"] = {material.base_color_.x, material.base_color_.y,
                          material.base_color_.z};
    json["emission"] = {material.emission_.x, material.emission_.y, material.emission_.z};
    json["emissive_factor"] = {material.emissive_factor_.x, material.emissive_factor_.y,
                               material.emissive_factor_.z};
    json["alpha"] = material.alpha_;
    json["specular"] = material.specular_;
    json["shininess"] = material.shininess_;
    json["uv_scale"] = {material.uv_scale_.x, material.uv_scale_.y};
    json["double_sided"] = material.double_sided_;
    json["alpha_cutoff"] = material.alpha_cutoff_;
    json["reflectivity"] = material.reflectivity_;
    json["shading"] = static_cast<int>(material.shading_);
    json["metallic"] = material.metallic_;
    json["roughness"] = material.roughness_;
    json["ao"] = material.ao_;
    json["wind_strength"] = material.wind_strength_;
    json["rim"] = material.rim_;
    json["toon_steps"] = material.toon_steps_;
    return json;
}

void materialFromJson(Material& material, const scene::Json& json) {
    const auto read_vec2 = [&](const char* key, glm::vec2& out) {
        if (json.contains(key) && json.at(key).size() >= 2) {
            out = {json.at(key)[0].get<float>(), json.at(key)[1].get<float>()};
        }
    };
    const auto read_vec3 = [&](const char* key, glm::vec3& out) {
        if (json.contains(key) && json.at(key).size() >= 3) {
            out = {json.at(key)[0].get<float>(), json.at(key)[1].get<float>(),
                   json.at(key)[2].get<float>()};
        }
    };
    read_vec3("base_color", material.base_color_);
    read_vec3("emission", material.emission_);
    read_vec3("emissive_factor", material.emissive_factor_);
    read_vec2("uv_scale", material.uv_scale_);
    material.alpha_ = json.value("alpha", material.alpha_);
    material.specular_ = json.value("specular", material.specular_);
    material.shininess_ = json.value("shininess", material.shininess_);
    material.double_sided_ = json.value("double_sided", material.double_sided_);
    material.alpha_cutoff_ = json.value("alpha_cutoff", material.alpha_cutoff_);
    material.reflectivity_ = json.value("reflectivity", material.reflectivity_);
    const int shading = json.value("shading", static_cast<int>(material.shading_));
    if (shading >= 0 && shading <= 2) {
        material.shading_ = static_cast<ShadingModel>(shading);
    }
    material.metallic_ = json.value("metallic", material.metallic_);
    material.roughness_ = json.value("roughness", material.roughness_);
    material.ao_ = json.value("ao", material.ao_);
    material.wind_strength_ = json.value("wind_strength", material.wind_strength_);
    material.rim_ = json.value("rim", material.rim_);
    material.toon_steps_ = json.value("toon_steps", material.toon_steps_);
}

scene::Json meshToJson(std::span<const Vertex> vertices,
                       std::span<const std::uint32_t> indices) {
    scene::Json json;
    scene::Json vertex_array = scene::Json::array();
    for (const Vertex& vertex : vertices) {
        vertex_array.push_back({vertex.position_.x, vertex.position_.y, vertex.position_.z,
                                vertex.normal_.x, vertex.normal_.y, vertex.normal_.z,
                                vertex.uv_.x, vertex.uv_.y, vertex.color_.x,
                                vertex.color_.y, vertex.color_.z});
    }
    scene::Json index_array = scene::Json::array();
    for (std::uint32_t index : indices) {
        index_array.push_back(index);
    }
    json["vertices"] = std::move(vertex_array);
    json["indices"] = std::move(index_array);
    return json;
}

} // namespace

void toJson(const MeshComponent& component, scene::Json& json) {
    if (!component.asset_name_.empty()) {
        json["asset"] = component.asset_name_;
    } else if (component.mesh_ != nullptr || component.embedded_.has_value()) {
        if (!component.submeshes_.empty() || !component.lod_meshes_.empty()) {
            throw std::runtime_error(
                "匿名网格不支持子网格/LOD 序列化（需要资产名）");
        }
        if (component.mesh_ != nullptr) {
            json["inline_mesh"] = meshToJson(component.mesh_->cpuVertices(),
                                             component.mesh_->cpuIndices());
        } else {
            const auto& embedded = *component.embedded_;
            json["inline_mesh"] = meshToJson(embedded.vertices_, embedded.indices_);
        }
    }
    if (!component.material_name_.empty()) {
        json["material"] = component.material_name_;
    } else if (component.material_ != nullptr) {
        json["inline_material"] = materialToJson(*component.material_);
    } else if (component.embedded_.has_value() && component.embedded_->has_material_) {
        json["inline_material"] = materialToJson(component.embedded_->material_);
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
    component.embedded_.reset();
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
    if (json.contains("inline_mesh")) {
        const scene::Json& mesh_json = json.at("inline_mesh");
        if (!mesh_json.contains("vertices") || !mesh_json.contains("indices")) {
            throw std::runtime_error("内嵌网格缺少 vertices/indices");
        }
        MeshComponent::EmbeddedMesh embedded;
        for (const scene::Json& item : mesh_json.at("vertices")) {
            if (!item.is_array() || item.size() < 11) {
                throw std::runtime_error("内嵌网格顶点格式非法（需要 11 个浮点）");
            }
            Vertex vertex;
            vertex.position_ = {item[0].get<float>(), item[1].get<float>(),
                                item[2].get<float>()};
            vertex.normal_ = {item[3].get<float>(), item[4].get<float>(),
                              item[5].get<float>()};
            vertex.uv_ = {item[6].get<float>(), item[7].get<float>()};
            vertex.color_ = {item[8].get<float>(), item[9].get<float>(),
                             item[10].get<float>()};
            embedded.vertices_.push_back(vertex);
        }
        embedded.indices_ = mesh_json.at("indices").get<std::vector<std::uint32_t>>();
        component.embedded_ = std::move(embedded);
    }
    if (json.contains("inline_material")) {
        if (!component.embedded_.has_value()) {
            component.embedded_.emplace();
        }
        component.embedded_->has_material_ = true;
        materialFromJson(component.embedded_->material_, json.at("inline_material"));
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

void resolveEntityAssets(scene::Entity& entity, const asset::AssetManager& assets,
                         rhi::Device& device) {
    resolveEntityAssets(entity, assets);
    auto* component = entity.get<MeshComponent>();
    if (component == nullptr || !component->embedded_.has_value()) {
        return;
    }
    const MeshComponent::EmbeddedMesh& embedded = *component->embedded_;
    if (component->mesh_ == nullptr && !embedded.vertices_.empty()) {
        component->mesh_ =
            std::make_shared<Mesh>(device, embedded.vertices_, embedded.indices_);
    }
    if (component->material_ == nullptr && embedded.has_material_) {
        component->material_ = std::make_shared<Material>(embedded.material_);
    }
}

void resolveSceneAssets(scene::Scene& scene, const asset::AssetManager& assets,
                        rhi::Device& device) {
    scene.forEachEntity([&](life::Handle<scene::Entity>, scene::Entity& entity) {
        resolveEntityAssets(entity, assets, device);
    });
}

} // namespace ow::gfx

// 组件注册名 "mesh"：场景文件中的键名
OW_REGISTER_COMPONENT_SERIALIZED(mesh, ow::gfx::MeshComponent);
