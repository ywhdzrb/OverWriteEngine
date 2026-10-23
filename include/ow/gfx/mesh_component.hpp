// 网格组件：实体渲染一个共享网格资产，可附带共享材质。
// 所有权：共享指针——网格/材质生命周期独立于实体，同一资源可被任意多个实体复用。
// 序列化：只保存资产名（asset_name_/material_name_），加载后经
//         resolveSceneAssets 从 AssetManager 解析出实际资源。

#pragma once

#include <memory>
#include <string>
#include <utility>

#include "ow/gfx/material.hpp"
#include "ow/scene/scene.hpp"

namespace ow::asset {
class AssetManager;
} // namespace ow::asset

namespace ow::gfx {

class Mesh;

struct MeshComponent final : scene::Component {
    std::shared_ptr<Mesh> mesh_;
    std::shared_ptr<Material> material_;  // 可空：渲染器使用默认材质
    std::string asset_name_;              // 网格资产名（序列化用）
    std::string material_name_;           // 材质资产名（序列化用）

    MeshComponent() = default;
    explicit MeshComponent(std::shared_ptr<Mesh> mesh,
                           std::shared_ptr<Material> material = nullptr,
                           std::string asset_name = {},
                           std::string material_name = {})
        : mesh_(std::move(mesh)), material_(std::move(material)),
          asset_name_(std::move(asset_name)), material_name_(std::move(material_name)) {}
};

// 场景加载后按资产名解析网格/材质引用；缺失时保留空指针并记录警告。
// 引擎不假设资产命名策略，解析入口由应用显式调用。
void resolveSceneAssets(scene::Scene& scene, const asset::AssetManager& assets);

} // namespace ow::gfx
