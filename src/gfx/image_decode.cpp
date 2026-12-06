// 图像解码实现：stb_image + tinyexr。
// EXR 使用 zlib（系统库）解压，输出线性 Rgba16Float；其余格式走 stb_image 的 RGBA8。
// 法线 EXR 按 OpenEXR 常见约定把 [-1,1] 映射到引擎的 [0,1] 编码。

#define TINYEXR_USE_MINIZ 0
#include <zlib.h>

#define TINYEXR_IMPLEMENTATION
#include <tinyexr.h>

#include "ow/gfx/image_decode.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#include "ow/gfx/texture.hpp"
#include "ow/log.hpp"

namespace ow::gfx {
namespace {

// EXR 文件魔数（小端 0x01312f76，"v/1\x01"）
bool isExrMemory(std::span<const std::byte> bytes) noexcept {
    if (bytes.size() < 4U) {
        return false;
    }
    return std::to_integer<std::uint8_t>(bytes[0]) == 0x76U &&
           std::to_integer<std::uint8_t>(bytes[1]) == 0x2FU &&
           std::to_integer<std::uint8_t>(bytes[2]) == 0x31U &&
           std::to_integer<std::uint8_t>(bytes[3]) == 0x01U;
}

std::shared_ptr<ModelImage> decodeStb(std::span<const std::byte> bytes) {
    if (bytes.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        OW_LOG_WARN("图片数据过大，无法用 stb_image 解码");
        return nullptr;
    }
    int width = 0;
    int height = 0;
    int channels = 0;
    stbi_uc* pixels = stbi_load_from_memory(
        reinterpret_cast<const stbi_uc*>(bytes.data()), static_cast<int>(bytes.size()), &width,
        &height, &channels, STBI_rgb_alpha);
    if (pixels == nullptr) {
        return nullptr;
    }
    auto image = std::make_shared<ModelImage>();
    image->width_ = static_cast<std::uint32_t>(width);
    image->height_ = static_cast<std::uint32_t>(height);
    image->format_ = ModelImageFormat::Rgba8;
    image->pixels_.assign(reinterpret_cast<const std::byte*>(pixels),
                          reinterpret_cast<const std::byte*>(pixels) +
                              static_cast<std::size_t>(width) * height * 4U);
    stbi_image_free(pixels);
    return image;
}

std::shared_ptr<ModelImage> decodeExr(std::span<const std::byte> bytes, bool normal_map) {
    float* rgba = nullptr;
    int width = 0;
    int height = 0;
    const char* error = nullptr;
    const int result =
        LoadEXRFromMemory(&rgba, &width, &height, reinterpret_cast<const unsigned char*>(
                                                     bytes.data()),
                          bytes.size(), &error);
    if (result != TINYEXR_SUCCESS) {
        const std::string message = error != nullptr ? error : "未知错误";
        if (error != nullptr) {
            FreeEXRErrorMessage(error);
        }
        OW_LOG_WARN("EXR 解码失败：{}", message);
        return nullptr;
    }
    if (rgba == nullptr || width <= 0 || height <= 0) {
        std::free(rgba);
        return nullptr;
    }
    const std::size_t pixel_count =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    // EXR 法线按 [-1,1] 存储；引擎 shader 按 [0,1] 解码，统一在这里编码。
    // 颜色/数据 EXR 保持原始线性值（允许 >1）。
    if (normal_map) {
        for (std::size_t i = 0; i < pixel_count; ++i) {
            for (int channel = 0; channel < 3; ++channel) {
                float& value = rgba[i * 4U + static_cast<std::size_t>(channel)];
                value = std::clamp(value * 0.5f + 0.5f, 0.0f, 1.0f);
            }
        }
    }
    auto image = std::make_shared<ModelImage>();
    image->width_ = static_cast<std::uint32_t>(width);
    image->height_ = static_cast<std::uint32_t>(height);
    image->format_ = ModelImageFormat::Rgba16Float;
    image->pixels_.resize(pixel_count * 8U);
    for (std::size_t i = 0; i < pixel_count * 4U; ++i) {
        const std::uint16_t half = floatToHalf(rgba[i]);
        const std::size_t offset = i * 2U;
        image->pixels_[offset] = static_cast<std::byte>(half & 0xFFU);
        image->pixels_[offset + 1U] = static_cast<std::byte>((half >> 8U) & 0xFFU);
    }
    std::free(rgba);
    return image;
}

std::uint16_t readHalf(const ModelImage& image, std::size_t index) noexcept {
    const std::size_t offset = index * 2U;
    const std::uint16_t low = std::to_integer<std::uint16_t>(image.pixels_[offset]);
    const std::uint16_t high = std::to_integer<std::uint16_t>(image.pixels_[offset + 1U]);
    return static_cast<std::uint16_t>(low | (high << 8U));
}

} // namespace

std::uint16_t floatToHalf(float value) noexcept {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    const std::uint32_t sign = (bits >> 16U) & 0x8000U;
    const std::uint32_t exponent = (bits >> 23U) & 0xFFU;
    const std::uint32_t mantissa = bits & 0x7FFFFFU;
    if (exponent == 0xFFU) {
        return static_cast<std::uint16_t>(sign | 0x7C00U | (mantissa != 0U ? 0x200U : 0U));
    }
    const int half_exponent = static_cast<int>(exponent) - 127 + 15;
    if (half_exponent >= 31) {
        return static_cast<std::uint16_t>(sign | 0x7C00U);
    }
    if (half_exponent <= 0) {
        if (half_exponent < -10) {
            return static_cast<std::uint16_t>(sign);
        }
        const std::uint32_t normalized = mantissa | 0x800000U;
        const int shift = 14 - half_exponent;
        return static_cast<std::uint16_t>(sign | (normalized >> shift));
    }
    return static_cast<std::uint16_t>(sign | (static_cast<std::uint32_t>(half_exponent) << 10U) |
                                      (mantissa >> 13U));
}

float halfToFloat(std::uint16_t value) noexcept {
    const std::uint32_t sign = (static_cast<std::uint32_t>(value) & 0x8000U) << 16U;
    const std::uint32_t exponent = (value >> 10U) & 0x1FU;
    std::uint32_t mantissa = value & 0x3FFU;
    if (exponent == 0U) {
        if (mantissa == 0U) {
            const std::uint32_t bits = sign;
            float result = 0.0f;
            std::memcpy(&result, &bits, sizeof(result));
            return result;
        }
        // 非规格化数：数值 = mantissa * 2^-24
        const float magnitude = std::ldexp(static_cast<float>(mantissa), -24);
        return sign != 0U ? -magnitude : magnitude;
    }
    if (exponent == 31U) {
        const std::uint32_t bits = sign | 0x7F800000U | (mantissa << 13U);
        float result = 0.0f;
        std::memcpy(&result, &bits, sizeof(result));
        return result;
    }
    const std::uint32_t bits = sign | ((exponent - 15U + 127U) << 23U) | (mantissa << 13U);
    float result = 0.0f;
    std::memcpy(&result, &bits, sizeof(result));
    return result;
}

std::shared_ptr<ModelImage> decodeImageMemory(std::span<const std::byte> bytes,
                                              bool normal_map) {
    if (bytes.empty()) {
        return nullptr;
    }
    if (isExrMemory(bytes)) {
        return decodeExr(bytes, normal_map);
    }
    return decodeStb(bytes);
}

std::shared_ptr<ModelImage> loadImageFile(std::string_view path, bool normal_map) {
    std::ifstream stream(std::string(path), std::ios::binary);
    if (!stream) {
        return nullptr;
    }
    stream.seekg(0, std::ios::end);
    const std::streamoff size = stream.tellg();
    if (size <= 0) {
        return nullptr;
    }
    stream.seekg(0, std::ios::beg);
    std::vector<std::byte> data(static_cast<std::size_t>(size));
    stream.read(reinterpret_cast<char*>(data.data()), size);
    if (!stream) {
        return nullptr;
    }
    return decodeImageMemory(std::span<const std::byte>(data.data(), data.size()), normal_map);
}

std::array<std::uint8_t, 4> imagePixel8(const ModelImage& image, std::uint32_t x,
                                        std::uint32_t y) noexcept {
    if (x >= image.width_ || y >= image.height_) {
        return {0U, 0U, 0U, 255U};
    }
    const std::size_t pixel = static_cast<std::size_t>(y) * image.width_ + x;
    if (image.format_ == ModelImageFormat::Rgba16Float) {
        std::array<std::uint8_t, 4> result{};
        for (std::size_t channel = 0; channel < 4U; ++channel) {
            const float value = std::clamp(
                halfToFloat(readHalf(image, pixel * 4U + channel)), 0.0f, 1.0f);
            result[channel] =
                static_cast<std::uint8_t>(value * 255.0f + 0.5f);
        }
        return result;
    }
    const std::size_t offset = pixel * 4U;
    return {std::to_integer<std::uint8_t>(image.pixels_[offset]),
            std::to_integer<std::uint8_t>(image.pixels_[offset + 1U]),
            std::to_integer<std::uint8_t>(image.pixels_[offset + 2U]),
            std::to_integer<std::uint8_t>(image.pixels_[offset + 3U])};
}

std::array<float, 4> imagePixelFloat(const ModelImage& image, std::uint32_t x,
                                     std::uint32_t y) noexcept {
    if (x >= image.width_ || y >= image.height_) {
        return {0.0f, 0.0f, 0.0f, 1.0f};
    }
    const std::size_t pixel = static_cast<std::size_t>(y) * image.width_ + x;
    if (image.format_ == ModelImageFormat::Rgba16Float) {
        return {halfToFloat(readHalf(image, pixel * 4U)),
                halfToFloat(readHalf(image, pixel * 4U + 1U)),
                halfToFloat(readHalf(image, pixel * 4U + 2U)),
                halfToFloat(readHalf(image, pixel * 4U + 3U))};
    }
    const std::size_t offset = pixel * 4U;
    return {static_cast<float>(std::to_integer<std::uint8_t>(image.pixels_[offset])) / 255.0f,
            static_cast<float>(std::to_integer<std::uint8_t>(image.pixels_[offset + 1U])) /
                255.0f,
            static_cast<float>(std::to_integer<std::uint8_t>(image.pixels_[offset + 2U])) /
                255.0f,
            static_cast<float>(std::to_integer<std::uint8_t>(image.pixels_[offset + 3U])) /
                255.0f};
}

std::shared_ptr<Texture> createTextureFromImage(rhi::Device& device, const ModelImage& image,
                                                bool srgb) {
    const bool hdr = image.format_ == ModelImageFormat::Rgba16Float;
    return Texture::create(device, image.pixels_, image.width_, image.height_,
                           hdr ? false : srgb, 8.0f,
                           hdr ? rhi::TextureFormat::Rgba16Float
                               : rhi::TextureFormat::Rgba8Unorm);
}

} // namespace ow::gfx
