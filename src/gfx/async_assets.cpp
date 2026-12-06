// 异步资产加载入口实现：CPU 解码/解析在后台，GPU 上传与注册在主线程完成回调。

#include "ow/gfx/async_assets.hpp"

#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

#include "ow/gfx/image_decode.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/gfx/mesh_loader.hpp"
#include "ow/gfx/skinned_model.hpp"
#include "ow/gfx/texture.hpp"
#include "ow/log.hpp"

namespace ow::gfx {
namespace {

// 提取异常信息（完成回调里记录原因）
std::string exceptionMessage(std::exception_ptr error) {
    if (!error) {
        return {};
    }
    try {
        std::rethrow_exception(error);
    } catch (const std::exception& exception) {
        return exception.what();
    } catch (...) {
        return "未知异常";
    }
}

} // namespace

void loadTextureAsync(asset::AsyncLoader& loader, rhi::Device& device,
                      asset::AssetManager& assets, std::string name, std::string path,
                      bool srgb) {
    auto image = std::make_shared<std::shared_ptr<ModelImage>>();
    loader.submit(
        [image, path] {
            *image = loadImageFile(path);
            if (*image == nullptr) {
                throw std::runtime_error(std::format("图片解码失败：{}", path));
            }
        },
        [image, &device, &assets, name = std::move(name), path, srgb](
            std::exception_ptr error) {
            if (error) {
                OW_LOG_ERROR("纹理异步加载失败：{}（{}）", path, exceptionMessage(error));
                return;
            }
            try {
                assets.add(name, createTextureFromImage(device, **image, srgb));
                OW_LOG_INFO("纹理异步加载完成：{}（{}x{}）", path, (*image)->width_,
                            (*image)->height_);
            } catch (const std::exception& upload_error) {
                OW_LOG_ERROR("纹理上传失败：{}（{}）", path, upload_error.what());
            }
        });
}

void loadMeshAsync(asset::AsyncLoader& loader, rhi::Device& device,
                   asset::AssetManager& assets, std::string name, std::string path) {
    auto mesh_data = std::make_shared<MeshData>();
    loader.submit(
        [mesh_data, path] { *mesh_data = loadMeshData(path); },
        [mesh_data, &device, &assets, name = std::move(name), path](
            std::exception_ptr error) {
            if (error) {
                OW_LOG_ERROR("网格异步加载失败：{}（{}）", path, exceptionMessage(error));
                return;
            }
            try {
                auto mesh = std::make_shared<Mesh>(device, mesh_data->vertices_,
                                                   mesh_data->indices_);
                assets.add(name, std::move(mesh));
                OW_LOG_INFO("网格异步加载完成：{}（{} 顶点）", path, mesh_data->vertices_.size());
            } catch (const std::exception& upload_error) {
                OW_LOG_ERROR("网格上传失败：{}（{}）", path, upload_error.what());
            }
        });
}

void loadSkeletalModelAsync(asset::AsyncLoader& loader, asset::AssetManager& assets,
                            std::string name, std::string path) {
    auto model = std::make_shared<std::shared_ptr<SkeletalModel>>();
    loader.submit(
        [model, path] {
            *model = std::make_shared<SkeletalModel>(loadSkeletalModel(path));
        },
        [model, &assets, name = std::move(name), path](
            std::exception_ptr error) {
            if (error) {
                OW_LOG_ERROR("骨骼模型异步加载失败：{}（{}）", path, exceptionMessage(error));
                return;
            }
            assets.add(name, *model);
            OW_LOG_INFO("骨骼模型异步加载完成：{}（{} 骨骼，{} 剪辑）", path,
                        (*model)->skeleton_.boneCount(), (*model)->clips_.size());
        });
}

} // namespace ow::gfx
