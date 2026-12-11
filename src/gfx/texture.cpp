// 纹理加载/创建实现：图像解码在 image_decode（stb_image/tinyexr），此处负责
// RGBA8/半浮点纹理、尺寸上限、sRGB 降采样与 BC7 压缩。

#include "ow/gfx/texture.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <bc7enc.h>

#include "ow/gfx/image_decode.hpp"
#include "ow/gfx/ktx2.hpp"
#include "ow/log.hpp"

namespace ow::gfx {
namespace {

std::atomic<std::uint32_t> g_max_texture_dimension{2048};
std::atomic<bool> g_texture_compression_enabled{false};
std::once_flag g_bc7_init_once;

// 8-bit sRGB → 线性值查表：降采样必须先解码到线性空间，否则 mip 链整体偏暗
const std::array<float, 256>& srgbToLinearTable() {
    static const std::array<float, 256> table = [] {
        std::array<float, 256> values{};
        for (std::size_t i = 0; i < values.size(); ++i) {
            const float encoded = static_cast<float>(i) / 255.0f;
            values[i] = encoded <= 0.04045f
                            ? encoded / 12.92f
                            : std::pow((encoded + 0.055f) / 1.055f, 2.4f);
        }
        return values;
    }();
    return table;
}

// 线性值 → sRGB 8-bit；4096 级量化表把逐像素 pow 换成查表，误差不超过一个色阶
std::uint8_t linearToSrgbByte(float linear) {
    static const std::array<std::uint8_t, 4096> table = [] {
        std::array<std::uint8_t, 4096> values{};
        for (std::size_t i = 0; i < values.size(); ++i) {
            const float value = static_cast<float>(i) / 4095.0f;
            const float encoded =
                value <= 0.0031308f ? value * 12.92f
                                    : 1.055f * std::pow(value, 1.0f / 2.4f) - 0.055f;
            values[i] = static_cast<std::uint8_t>(
                std::clamp(encoded, 0.0f, 1.0f) * 255.0f + 0.5f);
        }
        return values;
    }();
    const std::size_t index = static_cast<std::size_t>(
        std::clamp(linear, 0.0f, 1.0f) * 4095.0f + 0.5f);
    return table[index];
}

// RGBA8 box 降采样；sRGB 纹理在线性空间平均后重新编码
std::vector<std::byte> downsampleRgba8(std::span<const std::byte> pixels, std::uint32_t width,
                                       std::uint32_t height, std::uint32_t target_width,
                                       std::uint32_t target_height, bool srgb) {
    const std::array<float, 256>& srgb_table = srgbToLinearTable();
    std::vector<std::byte> output(static_cast<std::size_t>(target_width) * target_height * 4U);
    for (std::uint32_t y = 0; y < target_height; ++y) {
        const std::uint32_t source_y0 = y * height / target_height;
        const std::uint32_t source_y1 =
            std::max(source_y0 + 1, (y + 1) * height / target_height);
        for (std::uint32_t x = 0; x < target_width; ++x) {
            const std::uint32_t source_x0 = x * width / target_width;
            const std::uint32_t source_x1 =
                std::max(source_x0 + 1, (x + 1) * width / target_width);
            float sum[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            std::uint32_t count = 0;
            for (std::uint32_t sy = source_y0; sy < source_y1; ++sy) {
                for (std::uint32_t sx = source_x0; sx < source_x1; ++sx) {
                    const std::size_t source_index =
                        (static_cast<std::size_t>(sy) * width + sx) * 4U;
                    for (int channel = 0; channel < 4; ++channel) {
                        const auto value = std::to_integer<std::uint32_t>(
                            pixels[source_index + static_cast<std::size_t>(channel)]);
                        // alpha 始终是线性值，不参与 sRGB 转换
                        sum[channel] += (srgb && channel < 3)
                                            ? srgb_table[value]
                                            : static_cast<float>(value);
                    }
                    ++count;
                }
            }
            const std::size_t target_index =
                (static_cast<std::size_t>(y) * target_width + x) * 4U;
            for (int channel = 0; channel < 4; ++channel) {
                const float average =
                    sum[channel] / static_cast<float>(std::max(count, 1U));
                output[target_index + static_cast<std::size_t>(channel)] =
                    (srgb && channel < 3)
                        ? static_cast<std::byte>(linearToSrgbByte(average))
                        : static_cast<std::byte>(
                              static_cast<std::uint8_t>(average + 0.5f));
            }
        }
    }
    return output;
}

// RGBA8 → BC7 块数据（4x4 块，16 字节/块）；边缘块复制边缘像素补齐
std::vector<std::byte> encodeBc7(std::span<const std::byte> pixels, std::uint32_t width,
                                 std::uint32_t height, bool perceptual) {
    std::call_once(g_bc7_init_once, bc7enc_compress_block_init);
    bc7enc_compress_block_params params{};
    bc7enc_compress_block_params_init(&params);
    if (perceptual) {
        bc7enc_compress_block_params_init_perceptual_weights(&params);
    } else {
        bc7enc_compress_block_params_init_linear_weights(&params);
    }
    // 加载期速度优先：模式 1 分区估算上限降低，保留模式 6/7 的 alpha 处理
    params.m_max_partitions_mode = 16;
    params.m_try_least_squares = BC7ENC_FALSE;

    const std::uint32_t blocks_x = (width + 3U) / 4U;
    const std::uint32_t blocks_y = (height + 3U) / 4U;
    std::vector<std::byte> output(static_cast<std::size_t>(blocks_x) * blocks_y * 16U);
    std::uint8_t block[64];
    for (std::uint32_t by = 0; by < blocks_y; ++by) {
        for (std::uint32_t bx = 0; bx < blocks_x; ++bx) {
            for (std::uint32_t y = 0; y < 4; ++y) {
                const std::uint32_t source_y = std::min(by * 4U + y, height - 1U);
                for (std::uint32_t x = 0; x < 4; ++x) {
                    const std::uint32_t source_x = std::min(bx * 4U + x, width - 1U);
                    const std::size_t source_index =
                        (static_cast<std::size_t>(source_y) * width + source_x) * 4U;
                    std::memcpy(block + (static_cast<std::size_t>(y) * 4U + x) * 4U,
                                pixels.data() + source_index, 4U);
                }
            }
            const std::size_t block_index =
                (static_cast<std::size_t>(by) * blocks_x + bx) * 16U;
            bc7enc_compress_block(output.data() + block_index, block, &params);
        }
    }
    return output;
}

} // namespace

Texture::Texture(std::unique_ptr<rhi::Texture> texture) : texture_(std::move(texture)) {
    if (texture_ == nullptr) {
        throw std::runtime_error("纹理包装不能接收空 RHI 纹理");
    }
}

Texture::Texture(std::unique_ptr<rhi::Texture> texture, CpuImage cpu_image)
    : texture_(std::move(texture)), cpu_image_(std::move(cpu_image)) {
    if (texture_ == nullptr) {
        throw std::runtime_error("纹理包装不能接收空 RHI 纹理");
    }
}

Texture::Texture(std::unique_ptr<rhi::Texture> texture,
                 std::shared_ptr<const Ktx2Image> ktx2_image)
    : texture_(std::move(texture)), ktx2_image_(std::move(ktx2_image)) {
    if (texture_ == nullptr) {
        throw std::runtime_error("纹理包装不能接收空 RHI 纹理");
    }
}

Texture::~Texture() = default;

std::shared_ptr<Texture> Texture::load(rhi::Device& device, std::string_view path, bool srgb,
                                       bool normal_map) {
    // KTX2 自带格式语义（BC7/RGBA8 的线性或 sRGB 由文件 vkFormat 决定），
    // 不套用调用方的 srgb/normal_map 参数。
    std::string extension = std::filesystem::path(path).extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char character) {
                       return static_cast<char>(std::tolower(character));
                   });
    if (extension == ".ktx2") {
        std::ifstream stream{std::string(path), std::ios::binary};
        if (!stream) {
            throw std::runtime_error(std::format("KTX2 文件打开失败：{}", path));
        }
        stream.seekg(0, std::ios::end);
        const std::streampos end = stream.tellg();
        if (end <= 0) {
            throw std::runtime_error(std::format("KTX2 文件为空：{}", path));
        }
        stream.seekg(0, std::ios::beg);
        std::vector<std::byte> bytes(static_cast<std::size_t>(end));
        stream.read(reinterpret_cast<char*>(bytes.data()),
                    static_cast<std::streamsize>(bytes.size()));
        if (!stream) {
            throw std::runtime_error(std::format("KTX2 读取失败：{}", path));
        }
        const std::optional<Ktx2Image> image = decodeKtx2(bytes);
        if (!image.has_value()) {
            throw std::runtime_error(
                std::format("KTX2 解码失败：{}（格式不支持或文件损坏）", path));
        }
        return createFromKtx2(device, std::make_shared<Ktx2Image>(std::move(*image)));
    }

    const std::shared_ptr<ModelImage> image = loadImageFile(path, normal_map);
    if (image == nullptr) {
        throw std::runtime_error(
            std::format("图片加载失败：{}（格式不支持或文件损坏）", path));
    }
    OW_LOG_INFO("纹理已加载：{}（{}x{}，{}）", path, image->width_, image->height_,
                image->format_ == ModelImageFormat::Rgba16Float ? "RGBA16F" : "RGBA8");
    return createTextureFromImage(device, *image, srgb);
}

std::shared_ptr<Texture> Texture::createFromKtx2(rhi::Device& device,
                                                   std::shared_ptr<const Ktx2Image> image) {
    if (image == nullptr) {
        throw std::runtime_error("KTX2 原始数据为空");
    }
    const Ktx2Image& ktx = *image;
        rhi::TextureDesc desc{};
        desc.size_ = {ktx.width_, ktx.height_};
        desc.format_ = ktx.format_;
        desc.anisotropy_ = 8.0f;
        const bool compressed = ktx.format_ == rhi::TextureFormat::Bc7Unorm ||
                                ktx.format_ == rhi::TextureFormat::Bc7Srgb;
        if (ktx.cube_) {
            desc.cube_ = true;
            if (compressed) {
                // BC7 cube：每级数据六面连续，直接走 mips_ 上传
                desc.mips_.reserve(ktx.levels_.size());
                for (const Ktx2Level& level : ktx.levels_) {
                    rhi::TextureMipData mip;
                    mip.size_ = {level.width_, level.height_};
                    mip.pixels_ = std::span<const std::byte>(level.data_.data(),
                                                             level.data_.size());
                    desc.mips_.push_back(mip);
                }
            } else {
                // 未压缩 cube 只取 level 0（RHI cube 不支持 mip 链），六面数据连续
                desc.pixels_ = std::span<const std::byte>(ktx.levels_[0].data_.data(),
                                                          ktx.levels_[0].data_.size());
                desc.generateMipmaps_ = false;
            }
        } else if (ktx.volume_) {
            desc.volume_ = true;
            desc.depth_ = ktx.depth_;
            if (compressed) {
                // BC7 3D：每级 depth 层连续，走 mips_ 上传
                desc.mips_.reserve(ktx.levels_.size());
                for (const Ktx2Level& level : ktx.levels_) {
                    rhi::TextureMipData mip;
                    mip.size_ = {level.width_, level.height_};
                    mip.pixels_ = std::span<const std::byte>(level.data_.data(),
                                                             level.data_.size());
                    desc.mips_.push_back(mip);
                }
            } else {
                // 未压缩 3D 只取 level 0
                desc.pixels_ = std::span<const std::byte>(ktx.levels_[0].data_.data(),
                                                          ktx.levels_[0].data_.size());
                desc.generateMipmaps_ = false;
            }
        } else if (ktx.layers_ > 1U) {
            // 2D 数组：保留 mip 链，每级 layers 层数据连续
            desc.layers_ = ktx.layers_;
            desc.mips_.reserve(ktx.levels_.size());
            for (const Ktx2Level& level : ktx.levels_) {
                rhi::TextureMipData mip;
                mip.size_ = {level.width_, level.height_};
                mip.pixels_ = std::span<const std::byte>(level.data_.data(),
                                                         level.data_.size());
                desc.mips_.push_back(mip);
            }
            desc.generateMipmaps_ = false;
        } else if (compressed) {
            desc.mips_.reserve(ktx.levels_.size());
            for (const Ktx2Level& level : ktx.levels_) {
                rhi::TextureMipData mip;
                mip.size_ = {level.width_, level.height_};
                mip.pixels_ = std::span<const std::byte>(level.data_.data(),
                                                         level.data_.size());
                desc.mips_.push_back(mip);
            }
            desc.generateMipmaps_ = false;
        } else {
            if (ktx.levels_.size() > 1U) {
                // 未压缩 2D：保留文件 mip 链，不再由 GPU 重新生成
                desc.mips_.reserve(ktx.levels_.size());
                for (const Ktx2Level& level : ktx.levels_) {
                    rhi::TextureMipData mip;
                    mip.size_ = {level.width_, level.height_};
                    mip.pixels_ = std::span<const std::byte>(level.data_.data(),
                                                             level.data_.size());
                    desc.mips_.push_back(mip);
                }
                desc.generateMipmaps_ = false;
            } else {
                desc.pixels_ = std::span<const std::byte>(ktx.levels_[0].data_.data(),
                                                          ktx.levels_[0].data_.size());
                desc.generateMipmaps_ = true;
            }
        }
        return std::make_shared<Texture>(device.createTexture(desc), std::move(image));
}

std::shared_ptr<Texture> Texture::createSolid(rhi::Device& device, const glm::vec4& color,
                                              bool srgb) {
    const auto toByte = [](float value) {
        return static_cast<std::byte>(static_cast<std::uint8_t>(glm::clamp(value, 0.0f, 1.0f) *
                                                                255.0f + 0.5f));
    };
    std::byte pixels[4] = {toByte(color.r), toByte(color.g), toByte(color.b), toByte(color.a)};
    return create(device, std::span<const std::byte>(pixels, 4), 1, 1, srgb, 1.0f,
                  srgb ? rhi::TextureFormat::Rgba8Srgb : rhi::TextureFormat::Rgba8Unorm);
}

std::shared_ptr<Texture> Texture::create(rhi::Device& device, std::span<const std::byte> pixels,
                                         std::uint32_t width, std::uint32_t height, bool srgb,
                                         float anisotropy, rhi::TextureFormat format) {
    const bool float_format = format == rhi::TextureFormat::Rgba16Float;
    const std::uint32_t bytes_per_pixel = float_format ? 8U : 4U;
    if (pixels.size() != static_cast<std::size_t>(width) * height * bytes_per_pixel) {
        throw std::runtime_error("纹理像素数量与尺寸不匹配");
    }
    // BC7 与尺寸降采样只处理 RGBA8；半浮点保持原始尺寸/精度
    if (!float_format && compressionEnabled() && std::max(width, height) >= 1024U) {
        return createCompressed(device, pixels, width, height, srgb, srgb);
    }
    std::uint32_t target_width = width;
    std::uint32_t target_height = height;
    const std::uint32_t limit = maxDimension();
    if (!float_format && limit > 0 && std::max(width, height) > limit) {
        const float scale = static_cast<float>(limit) / static_cast<float>(
                                                       std::max(width, height));
        target_width = std::max(1U, static_cast<std::uint32_t>(width * scale));
        target_height = std::max(1U, static_cast<std::uint32_t>(height * scale));
    }
    std::vector<std::byte> resized;
    std::span<const std::byte> source = pixels;
    if (target_width != width || target_height != height) {
        resized = downsampleRgba8(pixels, width, height, target_width, target_height, srgb);
        source = resized;
    }
    rhi::TextureDesc desc{};
    desc.size_ = {target_width, target_height};
    // EXR 是线性数据，不能用 sRGB 格式；RGBA8 按调用方语义选择
    desc.format_ = float_format
                       ? rhi::TextureFormat::Rgba16Float
                       : (srgb ? rhi::TextureFormat::Rgba8Srgb
                               : rhi::TextureFormat::Rgba8Unorm);
    desc.pixels_ = source;
    desc.generateMipmaps_ = true;
    desc.anisotropy_ = std::max(1.0f, anisotropy);
    CpuImage cpu_image;
    cpu_image.width_ = target_width;
    cpu_image.height_ = target_height;
    cpu_image.srgb_ = srgb;
    cpu_image.format_ = desc.format_;
    cpu_image.pixels_.assign(source.begin(), source.end());
    return std::make_shared<Texture>(device.createTexture(desc), std::move(cpu_image));
}

std::shared_ptr<Texture> Texture::createCompressed(rhi::Device& device,
                                                    std::span<const std::byte> pixels,
                                                    std::uint32_t width,
                                                    std::uint32_t height, bool srgb,
                                                    bool perceptual) {
    if (pixels.size() != static_cast<std::size_t>(width) * height * 4U) {
        throw std::runtime_error("纹理像素数量与尺寸不匹配");
    }
    // 先套用全局尺寸上限，再生成完整 mip 链并逐级 BC7 压缩
    std::uint32_t target_width = width;
    std::uint32_t target_height = height;
    const std::uint32_t limit = maxDimension();
    if (limit > 0 && std::max(width, height) > limit) {
        const float scale =
            static_cast<float>(limit) / static_cast<float>(std::max(width, height));
        target_width = std::max(1U, static_cast<std::uint32_t>(width * scale));
        target_height = std::max(1U, static_cast<std::uint32_t>(height * scale));
    }
    std::vector<std::byte> current;
    if (target_width != width || target_height != height) {
        current = downsampleRgba8(pixels, width, height, target_width, target_height, srgb);
    } else {
        current.assign(pixels.begin(), pixels.end());
    }

    std::vector<std::vector<std::byte>> mip_storage;
    std::vector<rhi::Extent2D> mip_sizes;
    std::uint32_t mip_width = target_width;
    std::uint32_t mip_height = target_height;
    while (true) {
        mip_storage.push_back(encodeBc7(
            std::span<const std::byte>(current.data(), current.size()), mip_width,
            mip_height, perceptual));
        mip_sizes.push_back({mip_width, mip_height});
        if (mip_width == 1 && mip_height == 1) {
            break;
        }
        const std::uint32_t next_width = std::max(1U, mip_width / 2);
        const std::uint32_t next_height = std::max(1U, mip_height / 2);
        current = downsampleRgba8(
            std::span<const std::byte>(current.data(), current.size()), mip_width,
            mip_height, next_width, next_height, srgb);
        mip_width = next_width;
        mip_height = next_height;
    }

    std::vector<rhi::TextureMipData> mips;
    mips.reserve(mip_storage.size());
    for (std::size_t i = 0; i < mip_storage.size(); ++i) {
        mips.push_back({.size_ = mip_sizes[i],
                        .pixels_ = std::span<const std::byte>(
                            mip_storage[i].data(), mip_storage[i].size())});
    }
    rhi::TextureDesc desc{};
    desc.size_ = {target_width, target_height};
    desc.format_ = srgb ? rhi::TextureFormat::Bc7Srgb : rhi::TextureFormat::Bc7Unorm;
    desc.mips_ = std::move(mips);
    desc.generateMipmaps_ = false;
    desc.anisotropy_ = 8.0f;
    return std::make_shared<Texture>(device.createTexture(desc));
}

void Texture::setCompressionEnabled(bool enabled) noexcept {
    g_texture_compression_enabled.store(enabled);
}

bool Texture::compressionEnabled() noexcept {
    return g_texture_compression_enabled.load();
}

void Texture::setMaxDimension(std::uint32_t max_dimension) noexcept {
    g_max_texture_dimension.store(max_dimension);
}

std::uint32_t Texture::maxDimension() noexcept {
    return g_max_texture_dimension.load();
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
