// 资产热重载：文件变化 → 后台解码/解析 → 主线程重建 GPU 资源并替换。
// 职责：在 asset::HotReloader 之上封装纹理/网格/骨骼模型的常用热重载注册。
// 设计：
//   - build 在后台线程（stb_image / loadMeshData / loadSkeletalModel，纯 CPU）
//   - apply 在主线程：创建 GPU 资源、写入 AssetManager、通知可选回调（更新材质/组件引用）
//   - 解析或上传失败时返回 false，热重载器保留旧资产
// 约束：device/assets 必须活得比任务久；回调在主线程执行。
// 用法：
//   watchTexture(reloader, *device, assets, "tiles", "tiles.png", true,
//                [&](std::shared_ptr<Texture> t) { ground_material->albedo_ = std::move(t); });

#pragma once

#include <functional>
#include <memory>
#include <string>

#include "ow/asset/asset_manager.hpp"
#include "ow/asset/hot_reloader.hpp"
#include "ow/rhi/rhi.hpp"

namespace ow::gfx {

class Texture;
class Mesh;
struct SkeletalModel;

// 注册纹理热重载（path 支持 stb_image 格式）
void watchTexture(asset::HotReloader& reloader, rhi::Device& device,
                  asset::AssetManager& assets, std::string name, std::string path,
                  bool srgb = true,
                  std::function<void(std::shared_ptr<Texture>)> on_reload = {});

// 注册网格热重载（OBJ/glTF/GLB/FBX）
void watchMesh(asset::HotReloader& reloader, rhi::Device& device,
               asset::AssetManager& assets, std::string name, std::string path,
               std::function<void(std::shared_ptr<Mesh>)> on_reload = {});

// 注册骨骼模型热重载（glTF/GLB，纯 CPU 资产）
void watchSkeletalModel(asset::HotReloader& reloader, asset::AssetManager& assets,
                        std::string name, std::string path,
                        std::function<void(std::shared_ptr<SkeletalModel>)> on_reload = {});

} // namespace ow::gfx
