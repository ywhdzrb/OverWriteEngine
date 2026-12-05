// 异步资产加载入口实现：CPU 解码/解析在后台，GPU 上传与注册在主线程完成回调。

#include "ow/gfx/async_assets.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

#include <stb_image.h>

#include "ow/gfx/mesh.hpp"
#include "ow/gfx/mesh_loader.hpp"
#include "ow/gfx/skinned_model.hpp"
#include "ow/gfx/texture.hpp"
#include "ow/log.hpp"

namespace ow::gfx {
namespace {

struct DecodedImage {
    std::vector<std::byte> pixels_;
    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
};

DecodedImage decodeImage(const std::string& path) {
    int width = 0;
    int height = 0;
    int channels = 0;
    unsigned char* pixels = stbi_load(path.c_str(), &width, &height, &channels, STBI_rgb_alpha);
    if (pixels == nullptr) {
        throw std::runtime_error(
            std::format("图片解码失败：{}（{}）", path, stbi_failure_reason()));
    }
    DecodedImage image;
    image.width_ = static_cast<std::uint32_t>(width);
    image.height_ = static_cast<std::uint32_t>(height);
    image.pixels_.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4U);
    std::memcpy(image.pixels_.data(), pixels, image.pixels_.size());
    stbi_image_free(pixels);
    return image;
}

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
    auto image = std::make_shared<DecodedImage>();
    loader.submit(
        [image, path] { *image = decodeImage(path); },
        [image, &device, &assets, name = std::move(name), path, srgb](
            std::exception_ptr error) {
            if (error) {
                OW_LOG_ERROR("纹理异步加载失败：{}（{}）", path, exceptionMessage(error));
                return;
            }
            try {
                assets.add(name, Texture::create(device, image->pixels_, image->width_,
                                                 image->height_, srgb));
                OW_LOG_INFO("纹理异步加载完成：{}（{}x{}）", path, image->width_,
                            image->height_);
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
