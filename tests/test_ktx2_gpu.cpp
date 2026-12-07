// KTX2 GPU 集成测试：Texture::load 读取 KTX2 并上传，读回像素与文件一致；
// 畸形文件抛异常；BC7 只验证装载成功与尺寸。纯本地，无窗口可见（OW_HIDDEN=1）。

#include <ow/gfx/ktx2.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/texture.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <vector>

#include <unistd.h>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (condition) {
        std::printf("[OK] %s\n", what);
    } else {
        std::printf("[FAIL] %s\n", what);
        ++g_failures;
    }
}

std::filesystem::path writeTemp(const std::vector<std::byte>& bytes, const char* suffix) {
    const std::filesystem::path path =
        std::filesystem::temp_directory_path() /
        ("ow_ktx2_gpu_" + std::to_string(::getpid()) + "_" + suffix + ".ktx2");
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
    return path;
}

ow::gfx::Ktx2Image makeImage(ow::rhi::TextureFormat format, std::uint32_t width,
                             std::uint32_t height, std::uint32_t levels) {
    ow::gfx::Ktx2Image image;
    image.format_ = format;
    image.width_ = width;
    image.height_ = height;
    for (std::uint32_t level = 0; level < levels; ++level) {
        ow::gfx::Ktx2Level ktx_level;
        ktx_level.width_ = std::max(1U, width >> level);
        ktx_level.height_ = std::max(1U, height >> level);
        const bool bc7 = format == ow::rhi::TextureFormat::Bc7Unorm ||
                         format == ow::rhi::TextureFormat::Bc7Srgb;
        const std::size_t bytes =
            bc7 ? static_cast<std::size_t>((ktx_level.width_ + 3U) / 4U) *
                      ((ktx_level.height_ + 3U) / 4U) * 16U
                : static_cast<std::size_t>(ktx_level.width_) * ktx_level.height_ *
                      (format == ow::rhi::TextureFormat::Rgba16Float ? 8U : 4U);
        ktx_level.data_.resize(bytes);
        for (std::size_t index = 0; index < bytes; ++index) {
            ktx_level.data_[index] =
                std::byte{static_cast<std::uint8_t>((level * 31U + index * 5U) & 0xFFU)};
        }
        image.levels_.push_back(std::move(ktx_level));
    }
    return image;
}

} // namespace

int main() {
    using namespace ow;

    gfx::Platform platform;
    gfx::Window window("OW KTX2 测试", 64, 64);
    const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = false,
        .sample_count_ = 1,
    });
    if (device == nullptr) {
        std::printf("[SKIP] Vulkan 设备创建失败\n");
        return 0;
    }

    std::vector<std::filesystem::path> temp_files;

    // RGBA8：读回原始像素逐字节一致
    {
        const gfx::Ktx2Image image = makeImage(rhi::TextureFormat::Rgba8Unorm, 4, 4, 1);
        const std::filesystem::path path =
            writeTemp(gfx::encodeKtx2(image), "rgba8");
        temp_files.push_back(path);
        auto texture = gfx::Texture::load(*device, path.string());
        check(texture->size().width_ == 4 && texture->size().height_ == 4,
              "RGBA8 KTX2 尺寸");
        std::vector<std::byte> pixels;
        device->readTexture(texture->rhiTexture(), pixels);
        check(pixels.size() == 64, "RGBA8 读回长度");
        check(std::equal(pixels.begin(), pixels.end(), image.levels_[0].data_.begin()),
              "RGBA8 读回像素一致");
    }

    // RGBA16F：读回原始半浮点字节一致
    {
        const gfx::Ktx2Image image = makeImage(rhi::TextureFormat::Rgba16Float, 2, 2, 1);
        const std::filesystem::path path =
            writeTemp(gfx::encodeKtx2(image), "rgba16f");
        temp_files.push_back(path);
        auto texture = gfx::Texture::load(*device, path.string());
        check(texture->size().width_ == 2 && texture->size().height_ == 2,
              "RGBA16F KTX2 尺寸");
        std::vector<std::byte> pixels;
        device->readTexture(texture->rhiTexture(), pixels);
        check(pixels.size() == 32, "RGBA16F 读回长度");
        check(std::equal(pixels.begin(), pixels.end(), image.levels_[0].data_.begin()),
              "RGBA16F 读回像素一致");
    }

    // BC7 多 mip：只验证装载成功与尺寸（readTexture 不支持压缩格式）
    {
        const gfx::Ktx2Image image = makeImage(rhi::TextureFormat::Bc7Unorm, 8, 8, 4);
        const std::filesystem::path path =
            writeTemp(gfx::encodeKtx2(image), "bc7");
        temp_files.push_back(path);
        auto texture = gfx::Texture::load(*device, path.string());
        check(texture->size().width_ == 8 && texture->size().height_ == 8,
              "BC7 KTX2 多级装载");
    }

    // 畸形文件：Texture::load 抛 runtime_error
    {
        const std::vector<std::byte> garbage(64, std::byte{0x00});
        const std::filesystem::path path = writeTemp(garbage, "bad");
        temp_files.push_back(path);
        bool threw = false;
        try {
            (void)gfx::Texture::load(*device, path.string());
        } catch (const std::runtime_error&) {
            threw = true;
        }
        check(threw, "畸形 KTX2 拒绝");
    }

    for (const std::filesystem::path& path : temp_files) {
        std::error_code error;
        std::filesystem::remove(path, error);
    }

    if (g_failures == 0) {
        std::printf("[OK] KTX2 GPU：RGBA8/RGBA16F 读回一致、BC7 装载、畸形拒绝\n");
        return 0;
    }
    std::printf("[FAIL] 共 %d 项失败\n", g_failures);
    return 1;
}
