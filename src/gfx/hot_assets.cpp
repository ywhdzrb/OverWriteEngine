// 资产热重载实现：后台解码/解析，主线程创建 GPU 资源并替换。

#include "ow/gfx/hot_assets.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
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

} // namespace

void watchTexture(asset::HotReloader& reloader, rhi::Device& device,
                  asset::AssetManager& assets, std::string name, std::string path, bool srgb,
                  std::function<void(std::shared_ptr<Texture>)> on_reload) {
    const std::string watch_path = path;  // 日志与捕获用副本
    reloader.watch(
        std::move(path),
        [watch_path]() -> std::shared_ptr<void> {
            return std::make_shared<DecodedImage>(decodeImage(watch_path));
        },
        [&device, &assets, name = std::move(name), srgb, on_reload = std::move(on_reload),
         watch_path](std::shared_ptr<void> result) mutable {
            const auto image = std::static_pointer_cast<DecodedImage>(result);
            try {
                auto texture = Texture::create(device, image->pixels_, image->width_,
                                               image->height_, srgb);
                assets.add(name, texture);
                if (on_reload) {
                    on_reload(texture);
                }
                OW_LOG_INFO("纹理热重载完成：{}（{}x{}）", watch_path, image->width_,
                            image->height_);
                return true;
            } catch (const std::exception& error) {
                OW_LOG_ERROR("纹理热重载失败：{}（{}）", watch_path, error.what());
                return false;
            }
        });
}

void watchMesh(asset::HotReloader& reloader, rhi::Device& device,
               asset::AssetManager& assets, std::string name, std::string path,
               std::function<void(std::shared_ptr<Mesh>)> on_reload) {
    const std::string watch_path = path;
    reloader.watch(
        std::move(path),
        [watch_path]() -> std::shared_ptr<void> {
            return std::make_shared<MeshData>(loadMeshData(watch_path));
        },
        [&device, &assets, name = std::move(name), on_reload = std::move(on_reload),
         watch_path](std::shared_ptr<void> result) mutable {
            const auto data = std::static_pointer_cast<MeshData>(result);
            try {
                auto mesh = std::make_shared<Mesh>(device, data->vertices_, data->indices_);
                assets.add(name, mesh);
                if (on_reload) {
                    on_reload(mesh);
                }
                OW_LOG_INFO("网格热重载完成：{}（{} 顶点）", watch_path,
                            data->vertices_.size());
                return true;
            } catch (const std::exception& error) {
                OW_LOG_ERROR("网格热重载失败：{}（{}）", watch_path, error.what());
                return false;
            }
        });
}

void watchSkeletalModel(asset::HotReloader& reloader, asset::AssetManager& assets,
                        std::string name, std::string path,
                        std::function<void(std::shared_ptr<SkeletalModel>)> on_reload) {
    const std::string watch_path = path;
    reloader.watch(
        std::move(path),
        [watch_path]() -> std::shared_ptr<void> {
            return std::make_shared<SkeletalModel>(loadSkeletalModel(watch_path));
        },
        [&assets, name = std::move(name), on_reload = std::move(on_reload),
         watch_path](std::shared_ptr<void> result) mutable {
            auto model = std::static_pointer_cast<SkeletalModel>(result);
            assets.add(name, model);
            if (on_reload) {
                on_reload(model);
            }
            OW_LOG_INFO("骨骼模型热重载完成：{}（{} 骨骼）", watch_path,
                        model->skeleton_.boneCount());
            return true;
        });
}

} // namespace ow::gfx
