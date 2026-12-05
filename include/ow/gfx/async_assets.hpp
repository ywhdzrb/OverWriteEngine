// 异步资产加载入口：后台线程解码/解析，主线程轮询时上传 GPU 并注册到 AssetManager。
// 职责：为纹理/网格/骨骼模型提供开箱即用的异步加载函数。
// 设计：
//   - 后台只做文件读取与 CPU 解析（stb_image / loadMeshData / loadSkeletalModel）
//   - 完成回调（主线程）创建 GPU 资源；失败记录日志且不注册资产
//   - 资产名由调用方指定，注册遵循 AssetManager 覆盖语义
// 约束：
//   - AsyncLoader::poll()/waitAll() 必须在主线程调用
//   - device 与 assets 必须活得比对应加载任务久（完成回调持有引用）
// 用法：
//   loadTextureAsync(loader, *device, assets, "tiles", path);
//   loadSkeletalModelAsync(loader, assets, "hero", model_path);
//   while (running) { loader.poll(); ... }

#pragma once

#include <string>

#include "ow/asset/asset_manager.hpp"
#include "ow/asset/async_loader.hpp"
#include "ow/rhi/rhi.hpp"

namespace ow::gfx {

// 异步加载图片并注册为 Texture；path 支持 stb_image 的全部格式
void loadTextureAsync(asset::AsyncLoader& loader, rhi::Device& device,
                      asset::AssetManager& assets, std::string name, std::string path,
                      bool srgb = true);

// 异步加载网格（OBJ/glTF/GLB/FBX）并注册为 Mesh
void loadMeshAsync(asset::AsyncLoader& loader, rhi::Device& device,
                   asset::AssetManager& assets, std::string name, std::string path);

// 异步解析骨骼模型（glTF/GLB）并注册为 SkeletalModel；
// 蒙皮网格的 GPU 上传由调用方在主线程按需创建（SkinnedMesh::create）
void loadSkeletalModelAsync(asset::AsyncLoader& loader, asset::AssetManager& assets,
                            std::string name, std::string path);

} // namespace ow::gfx
