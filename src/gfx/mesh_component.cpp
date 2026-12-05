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
}

void fromJson(MeshComponent& component, const scene::Json& json) {
    component.asset_name_ = json.value("asset", std::string{});
    component.material_name_ = json.value("material", std::string{});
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
}

void resolveSceneAssets(scene::Scene& scene, const asset::AssetManager& assets) {
    scene.forEachEntity([&](life::Handle<scene::Entity>, scene::Entity& entity) {
        resolveEntityAssets(entity, assets);
    });
}

} // namespace ow::gfx

// 组件注册名 "mesh"：场景文件中的键名
OW_REGISTER_COMPONENT_SERIALIZED(mesh, ow::gfx::MeshComponent);
