// 网格组件实现：序列化编解码与资产解析。

#include "ow/gfx/mesh_component.hpp"

#include <algorithm>
#include <stdexcept>
#include <span>
#include <string>

#include "data_uri.hpp"

#include "ow/asset/asset_manager.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/log.hpp"
#include "ow/scene/serialize.hpp"

namespace ow::gfx {
namespace {

struct TextureSlotDesc {
    const char* name_;
    std::shared_ptr<Texture> Material::* member_;
};

constexpr TextureSlotDesc kTextureSlots[] = {
    {"albedo", &Material::albedo_},
    {"normal", &Material::normal_},
    {"metallic_roughness", &Material::metallic_roughness_},
    {"occlusion", &Material::occlusion_},
    {"emissive", &Material::emissive_},
    {"layer1", &Material::layer1_},
    {"layer2", &Material::layer2_},
    {"splat_map", &Material::splat_map_},
};

std::size_t textureBytesPerPixel(rhi::TextureFormat format) {
    switch (format) {
        case rhi::TextureFormat::Rgba16Float:
            return 8;
        case rhi::TextureFormat::Rgba32Float:
            return 16;
        case rhi::TextureFormat::Rgba8Unorm:
        case rhi::TextureFormat::Rgba8Srgb:
        case rhi::TextureFormat::Bgra8Srgb:
            return 4;
        default:
            return 0;
    }
}

scene::Json ktx2ToJson(const Ktx2Image& image) {
    scene::Json json;
    json["width"] = image.width_;
    json["height"] = image.height_;
    json["format"] = static_cast<int>(image.format_);
    json["cube"] = image.cube_;
    json["volume"] = image.volume_;
    json["depth"] = image.depth_;
    json["layers"] = image.layers_;
    scene::Json levels = scene::Json::array();
    for (const Ktx2Level& level : image.levels_) {
        levels.push_back({{"width", level.width_},
                          {"height", level.height_},
                          {"depth", level.depth_},
                          {"data", detail::encodeBase64(level.data_)}});
    }
    json["levels"] = std::move(levels);
    return json;
}

std::shared_ptr<Ktx2Image> ktx2FromJson(const scene::Json& json) {
    auto image = std::make_shared<Ktx2Image>();
    image->width_ = json.value("width", 0U);
    image->height_ = json.value("height", 0U);
    image->format_ = static_cast<rhi::TextureFormat>(json.value("format", 0));
    image->cube_ = json.value("cube", false);
    image->volume_ = json.value("volume", false);
    image->depth_ = json.value("depth", 1U);
    image->layers_ = json.value("layers", 1U);
    for (const scene::Json& level_json : json.at("levels")) {
        Ktx2Level level;
        level.width_ = level_json.value("width", 0U);
        level.height_ = level_json.value("height", 0U);
        level.depth_ = level_json.value("depth", 1U);
        if (!detail::decodeBase64(level_json.value("data", std::string{}), level.data_)) {
            throw std::runtime_error("内嵌 KTX2 层级 base64 非法");
        }
        image->levels_.push_back(std::move(level));
    }
    if (image->width_ == 0 || image->height_ == 0 || image->levels_.empty()) {
        throw std::runtime_error("内嵌 KTX2 缺少尺寸或层级");
    }
    return image;
}

scene::Json textureToJson(const Texture& texture) {
    if (const Texture::CpuImage* image = texture.cpuImage(); image != nullptr) {
        scene::Json json;
        json["width"] = image->width_;
        json["height"] = image->height_;
        json["srgb"] = image->srgb_;
        json["format"] = static_cast<int>(image->format_);
        json["pixels"] = detail::encodeBase64(image->pixels_);
        return json;
    }
    if (const Ktx2Image* ktx2 = texture.encodedKtx2(); ktx2 != nullptr) {
        return scene::Json{{"ktx2", ktx2ToJson(*ktx2)}};
    }
    return {};
}

MeshComponent::EmbeddedTexture textureFromJson(const scene::Json& json) {
    MeshComponent::EmbeddedTexture texture;
    if (json.contains("ktx2")) {
        texture.ktx2_ = ktx2FromJson(json.at("ktx2"));
        return texture;
    }
    texture.width_ = json.value("width", 0U);
    texture.height_ = json.value("height", 0U);
    texture.srgb_ = json.value("srgb", true);
    texture.format_ = static_cast<rhi::TextureFormat>(json.value("format", 0));
    std::vector<std::byte> pixels;
    if (!detail::decodeBase64(json.value("pixels", std::string{}), pixels)) {
        throw std::runtime_error("内嵌纹理像素 base64 非法");
    }
    const std::size_t bytes_per_pixel = textureBytesPerPixel(texture.format_);
    if (texture.width_ == 0 || texture.height_ == 0 || bytes_per_pixel == 0 ||
        pixels.size() != static_cast<std::size_t>(texture.width_) * texture.height_ *
                               bytes_per_pixel) {
        throw std::runtime_error("内嵌纹理尺寸或格式非法");
    }
    texture.pixels_ = std::move(pixels);
    return texture;
}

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
    scene::Json textures = scene::Json::object();
    for (const TextureSlotDesc& slot : kTextureSlots) {
        const std::shared_ptr<Texture>& texture = material.*(slot.member_);
        if (texture == nullptr) {
            continue;
        }
        if (texture->cpuImage() == nullptr && texture->encodedKtx2() == nullptr) {
            continue;
        }
        textures[slot.name_] = textureToJson(*texture);
    }
    if (!textures.empty()) {
        json["textures"] = std::move(textures);
    }
    return json;
}

void materialFromJson(Material& material, const scene::Json& json,
                      std::vector<std::pair<std::string, MeshComponent::EmbeddedTexture>>*
                          textures) {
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
    if (textures != nullptr && json.contains("textures")) {
        for (auto it = json.at("textures").begin(); it != json.at("textures").end(); ++it) {
            textures->emplace_back(it.key(), textureFromJson(it.value()));
        }
    }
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

MeshComponent::EmbeddedSurface surfaceFromJson(const scene::Json& mesh_json) {
    if (!mesh_json.contains("vertices") || !mesh_json.contains("indices")) {
        throw std::runtime_error("内嵌网格缺少 vertices/indices");
    }
    MeshComponent::EmbeddedSurface surface;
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
        surface.vertices_.push_back(vertex);
    }
    surface.indices_ = mesh_json.at("indices").get<std::vector<std::uint32_t>>();
    return surface;
}

void applyEmbeddedTextures(
    Material& material,
    const std::vector<std::pair<std::string, MeshComponent::EmbeddedTexture>>& textures,
    rhi::Device& device) {
    for (const auto& [name, embedded] : textures) {
        std::shared_ptr<Texture> texture;
        if (embedded.ktx2_ != nullptr) {
            texture = Texture::createFromKtx2(device, embedded.ktx2_);
        } else {
            texture = Texture::create(device, embedded.pixels_, embedded.width_,
                                      embedded.height_, embedded.srgb_, 1.0f,
                                      embedded.format_);
        }
        if (name == "albedo") {
            material.albedo_ = texture;
        } else if (name == "normal") {
            material.normal_ = texture;
        } else if (name == "metallic_roughness") {
            material.metallic_roughness_ = texture;
        } else if (name == "occlusion") {
            material.occlusion_ = texture;
        } else if (name == "emissive") {
            material.emissive_ = texture;
        } else if (name == "layer1") {
            material.layer1_ = texture;
        } else if (name == "layer2") {
            material.layer2_ = texture;
        } else if (name == "splat_map") {
            material.splat_map_ = texture;
        }
    }
}

} // namespace

void toJson(const MeshComponent& component, scene::Json& json) {
    if (!component.asset_name_.empty()) {
        json["asset"] = component.asset_name_;
    } else if (component.mesh_ != nullptr) {
        json["inline_mesh"] = meshToJson(component.mesh_->cpuVertices(),
                                         component.mesh_->cpuIndices());
    } else if (component.embedded_.has_value() &&
               !component.embedded_->base_.vertices_.empty()) {
        const auto& embedded = *component.embedded_;
        json["inline_mesh"] = meshToJson(embedded.base_.vertices_,
                                         embedded.base_.indices_);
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
        for (std::size_t index = 0; index < component.submeshes_.size(); ++index) {
            const MeshComponent::SubMesh& submesh = component.submeshes_[index];
            const MeshComponent::EmbeddedSubmesh* embedded_sub =
                component.embedded_.has_value() &&
                        index < component.embedded_->submeshes_.size()
                    ? &component.embedded_->submeshes_[index]
                    : nullptr;
            scene::Json item;
            if (!submesh.asset_name_.empty()) {
                item["asset"] = submesh.asset_name_;
            } else if (submesh.mesh_ != nullptr) {
                item["inline_mesh"] = meshToJson(submesh.mesh_->cpuVertices(),
                                                 submesh.mesh_->cpuIndices());
            } else if (embedded_sub != nullptr &&
                       !embedded_sub->base_.vertices_.empty()) {
                item["inline_mesh"] = meshToJson(embedded_sub->base_.vertices_,
                                                 embedded_sub->base_.indices_);
            }
            if (!submesh.material_name_.empty()) {
                item["material"] = submesh.material_name_;
            } else if (submesh.material_ != nullptr) {
                item["inline_material"] = materialToJson(*submesh.material_);
            } else if (embedded_sub != nullptr && embedded_sub->has_material_) {
                item["inline_material"] = materialToJson(embedded_sub->material_);
            }
            const bool has_named_lods =
                std::any_of(submesh.lod_asset_names_.begin(),
                            submesh.lod_asset_names_.end(),
                            [](const std::string& name) { return !name.empty(); });
            if (has_named_lods) {
                if (!submesh.lod_meshes_.empty() &&
                    submesh.lod_asset_names_.size() != submesh.lod_meshes_.size()) {
                    throw std::runtime_error("LOD 资产名与已挂网格数量不一致");
                }
                if (!submesh.lod_max_distances_.empty() &&
                    submesh.lod_asset_names_.size() !=
                        submesh.lod_max_distances_.size()) {
                    throw std::runtime_error("LOD 资产名与距离数量不一致");
                }
                item["lod_assets"] = submesh.lod_asset_names_;
                item["lod_max_distances"] = submesh.lod_max_distances_;
            } else if (!submesh.lod_meshes_.empty()) {
                scene::Json lods = scene::Json::array();
                for (const std::shared_ptr<Mesh>& lod : submesh.lod_meshes_) {
                    if (lod == nullptr) {
                        throw std::runtime_error("匿名 LOD 链含空网格");
                    }
                    lods.push_back(
                        meshToJson(lod->cpuVertices(), lod->cpuIndices()));
                }
                item["inline_lods"] = std::move(lods);
                item["lod_max_distances"] = submesh.lod_max_distances_;
            } else if (embedded_sub != nullptr && !embedded_sub->lods_.empty()) {
                scene::Json lods = scene::Json::array();
                for (const auto& lod : embedded_sub->lods_) {
                    lods.push_back(meshToJson(lod.vertices_, lod.indices_));
                }
                item["inline_lods"] = std::move(lods);
                item["lod_max_distances"] = submesh.lod_max_distances_;
            }
            array.push_back(std::move(item));
        }
        json["submeshes"] = std::move(array);
    }
    const bool has_named_lods =
        std::any_of(component.lod_asset_names_.begin(),
                    component.lod_asset_names_.end(),
                    [](const std::string& name) { return !name.empty(); });
    if (has_named_lods) {
        if (!component.lod_meshes_.empty() &&
            component.lod_asset_names_.size() != component.lod_meshes_.size()) {
            throw std::runtime_error("LOD 资产名与已挂网格数量不一致");
        }
        if (!component.lod_max_distances_.empty() &&
            component.lod_asset_names_.size() != component.lod_max_distances_.size()) {
            throw std::runtime_error("LOD 资产名与距离数量不一致");
        }
        json["lod_assets"] = component.lod_asset_names_;
        json["lod_max_distances"] = component.lod_max_distances_;
    } else if (!component.lod_meshes_.empty()) {
        scene::Json lods = scene::Json::array();
        for (const std::shared_ptr<Mesh>& lod : component.lod_meshes_) {
            if (lod == nullptr) {
                throw std::runtime_error("匿名 LOD 链含空网格");
            }
            lods.push_back(meshToJson(lod->cpuVertices(), lod->cpuIndices()));
        }
        json["inline_lods"] = std::move(lods);
        json["lod_max_distances"] = component.lod_max_distances_;
    } else if (component.embedded_.has_value() && !component.embedded_->lods_.empty()) {
        scene::Json lods = scene::Json::array();
        for (const auto& lod : component.embedded_->lods_) {
            lods.push_back(meshToJson(lod.vertices_, lod.indices_));
        }
        json["inline_lods"] = std::move(lods);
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
    std::vector<MeshComponent::EmbeddedSubmesh> embedded_submeshes;
    bool has_embedded_submeshes = false;
    if (json.contains("submeshes")) {
        for (const scene::Json& item : json.at("submeshes")) {
            MeshComponent::SubMesh submesh;
            submesh.asset_name_ = item.value("asset", std::string{});
            submesh.material_name_ = item.value("material", std::string{});
            if (item.contains("lod_assets")) {
                submesh.lod_asset_names_ =
                    item.at("lod_assets").get<std::vector<std::string>>();
            }
            if (item.contains("lod_max_distances")) {
                submesh.lod_max_distances_ =
                    item.at("lod_max_distances").get<std::vector<float>>();
            }
            MeshComponent::EmbeddedSubmesh embedded_sub;
            bool item_has_inline = false;
            if (item.contains("inline_mesh")) {
                embedded_sub.base_ = surfaceFromJson(item.at("inline_mesh"));
                item_has_inline = true;
            }
            if (item.contains("inline_material")) {
                embedded_sub.has_material_ = true;
                materialFromJson(embedded_sub.material_, item.at("inline_material"),
                                 &embedded_sub.textures_);
                item_has_inline = true;
            }
            if (item.contains("inline_lods")) {
                for (const scene::Json& lod_json : item.at("inline_lods")) {
                    embedded_sub.lods_.push_back(surfaceFromJson(lod_json));
                }
                item_has_inline = true;
            }
            embedded_submeshes.push_back(std::move(embedded_sub));
            has_embedded_submeshes = has_embedded_submeshes || item_has_inline;
            component.submeshes_.push_back(std::move(submesh));
        }
    }
    if (json.contains("lod_assets")) {
        component.lod_asset_names_ = json.at("lod_assets").get<std::vector<std::string>>();
    }
    if (json.contains("lod_max_distances")) {
        component.lod_max_distances_ =
            json.at("lod_max_distances").get<std::vector<float>>();
    }
    std::vector<MeshComponent::EmbeddedSurface> embedded_lods;
    bool has_embedded_lods = false;
    if (json.contains("inline_lods")) {
        for (const scene::Json& lod_json : json.at("inline_lods")) {
            embedded_lods.push_back(surfaceFromJson(lod_json));
        }
        has_embedded_lods = true;
    }
    if (has_embedded_submeshes || has_embedded_lods ||
        json.contains("inline_mesh") || json.contains("inline_material")) {
        if (!component.embedded_.has_value()) {
            component.embedded_.emplace();
        }
        if (has_embedded_submeshes) {
            component.embedded_->submeshes_ = std::move(embedded_submeshes);
        }
        if (has_embedded_lods) {
            component.embedded_->lods_ = std::move(embedded_lods);
        }
    }
    if (json.contains("inline_mesh")) {
        if (!component.embedded_.has_value()) {
            component.embedded_.emplace();
        }
        component.embedded_->base_ = surfaceFromJson(json.at("inline_mesh"));
    }
    if (json.contains("inline_material")) {
        if (!component.embedded_.has_value()) {
            component.embedded_.emplace();
        }
        component.embedded_->has_material_ = true;
        materialFromJson(component.embedded_->material_, json.at("inline_material"),
                         &component.embedded_->textures_);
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
    if (component->mesh_ == nullptr && !embedded.base_.vertices_.empty()) {
        component->mesh_ =
            std::make_shared<Mesh>(device, embedded.base_.vertices_,
                                   embedded.base_.indices_);
    }
    if (component->material_ == nullptr && embedded.has_material_) {
        component->material_ = std::make_shared<Material>(embedded.material_);
    }
    if (component->material_ != nullptr && !embedded.textures_.empty()) {
        applyEmbeddedTextures(*component->material_, embedded.textures_, device);
    }
    for (std::size_t index = 0; index < component->submeshes_.size(); ++index) {
        if (index >= embedded.submeshes_.size()) {
            break;
        }
        MeshComponent::SubMesh& submesh = component->submeshes_[index];
        const MeshComponent::EmbeddedSubmesh& embedded_sub =
            embedded.submeshes_[index];
        if (submesh.mesh_ == nullptr && !embedded_sub.base_.vertices_.empty()) {
            submesh.mesh_ = std::make_shared<Mesh>(
                device, embedded_sub.base_.vertices_, embedded_sub.base_.indices_);
        }
        if (submesh.material_ == nullptr && embedded_sub.has_material_) {
            submesh.material_ = std::make_shared<Material>(embedded_sub.material_);
        }
        if (submesh.material_ != nullptr && !embedded_sub.textures_.empty()) {
            applyEmbeddedTextures(*submesh.material_, embedded_sub.textures_, device);
        }
        if (submesh.lod_meshes_.empty() && !embedded_sub.lods_.empty()) {
            submesh.lod_meshes_.reserve(embedded_sub.lods_.size());
            for (const auto& lod : embedded_sub.lods_) {
                submesh.lod_meshes_.push_back(std::make_shared<Mesh>(
                    device, lod.vertices_, lod.indices_));
            }
        }
    }
    if (component->mesh_ == nullptr && !component->submeshes_.empty() &&
        component->submeshes_.front().mesh_ != nullptr) {
        component->mesh_ = component->submeshes_.front().mesh_;
        component->material_ = component->submeshes_.front().material_;
    }
    if (component->lod_meshes_.empty() && !embedded.lods_.empty()) {
        component->lod_meshes_.reserve(embedded.lods_.size());
        for (const auto& lod : embedded.lods_) {
            component->lod_meshes_.push_back(
                std::make_shared<Mesh>(device, lod.vertices_, lod.indices_));
        }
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
