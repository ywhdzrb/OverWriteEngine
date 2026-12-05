// 纹理加载实现：stb_image 解码 → RGBA8 → RHI 纹理上传。

#include "ow/gfx/texture.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <stdexcept>
#include <string>
#include <vector>

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#include "ow/log.hpp"

namespace ow::gfx {

Texture::Texture(std::unique_ptr<rhi::Texture> texture) : texture_(std::move(texture)) {
    if (texture_ == nullptr) {
        throw std::runtime_error("纹理包装不能接收空 RHI 纹理");
    }
}

Texture::~Texture() = default;

std::shared_ptr<Texture> Texture::load(rhi::Device& device, std::string_view path, bool srgb) {
    int width = 0;
    int height = 0;
    int channels = 0;
    // 不垂直翻转：纹理坐标约定 v=0 对应图片首行（顶部），OBJ 的 UV 在加载时已翻转
    unsigned char* pixels = stbi_load(std::string(path).c_str(), &width, &height, &channels,
                                      STBI_rgb_alpha);
    if (pixels == nullptr) {
        throw std::runtime_error(
            std::format("图片加载失败：{}（{}）", path, stbi_failure_reason()));
    }

    const std::size_t byte_count = static_cast<std::size_t>(width) *
                                   static_cast<std::size_t>(height) * 4U;
    std::vector<std::byte> data(byte_count);
    std::memcpy(data.data(), pixels, byte_count);
    stbi_image_free(pixels);

    rhi::TextureDesc desc{};
    desc.size_ = {static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height)};
    desc.format_ = srgb ? rhi::TextureFormat::Rgba8Srgb : rhi::TextureFormat::Rgba8Unorm;
    desc.pixels_ = data;
    desc.generateMipmaps_ = true;

    OW_LOG_INFO("纹理已加载：{}（{}x{}，{} 通道 → RGBA8{})", path, width, height, channels,
                srgb ? " sRGB" : "");
    return std::make_shared<Texture>(device.createTexture(desc));
}

std::shared_ptr<Texture> Texture::createSolid(rhi::Device& device, const glm::vec4& color,
                                              bool srgb) {
    const auto toByte = [](float value) {
        return static_cast<std::byte>(static_cast<std::uint8_t>(glm::clamp(value, 0.0f, 1.0f) *
                                                                255.0f + 0.5f));
    };
    std::byte pixels[4] = {toByte(color.r), toByte(color.g), toByte(color.b), toByte(color.a)};

    rhi::TextureDesc desc{};
    desc.size_ = {1, 1};
    desc.format_ = srgb ? rhi::TextureFormat::Rgba8Srgb : rhi::TextureFormat::Rgba8Unorm;
    desc.pixels_ = pixels;
    desc.generateMipmaps_ = false;
    return std::make_shared<Texture>(device.createTexture(desc));
}

std::shared_ptr<Texture> Texture::create(rhi::Device& device, std::span<const std::byte> pixels,
                                         std::uint32_t width, std::uint32_t height, bool srgb) {
    if (pixels.size() != static_cast<std::size_t>(width) * height * 4U) {
        throw std::runtime_error("纹理像素数量与尺寸不匹配");
    }
    rhi::TextureDesc desc{};
    desc.size_ = {width, height};
    desc.format_ = srgb ? rhi::TextureFormat::Rgba8Srgb : rhi::TextureFormat::Rgba8Unorm;
    desc.pixels_ = pixels;
    desc.generateMipmaps_ = true;
    return std::make_shared<Texture>(device.createTexture(desc));
}

rhi::Texture& Texture::rhiTexture() noexcept {
    return *texture_;
}

const rhi::Texture& Texture::rhiTexture() const noexcept {
    return *texture_;
}

rhi::Extent2D Texture::size() const noexcept {
    return texture_->size();
}

} // namespace ow::gfx
