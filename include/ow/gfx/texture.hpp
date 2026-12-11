// 纹理资产：图像解码（stb_image）与 GPU 上传。
// 所有权：shared_ptr——材质/多实体可共享同一纹理，生命周期共享。
// 约束：必须在 rhi::Device 存活期间销毁（RHI 纹理析构要归还描述符）。
// 线程安全：加载限主线程。

#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "ow/rhi/rhi.hpp"

#include "ow/gfx/ktx2.hpp"

namespace ow::gfx {

class Texture {
public:
    // 内嵌序列化用的 CPU 图像（仅 create/createSolid 保留；load/压缩纹理不回读）
    struct CpuImage {
        std::uint32_t width_ = 0;
        std::uint32_t height_ = 0;
        bool srgb_ = true;
        rhi::TextureFormat format_ = rhi::TextureFormat::Rgba8Unorm;
        std::vector<std::byte> pixels_;
    };

    explicit Texture(std::unique_ptr<rhi::Texture> texture);
    Texture(std::unique_ptr<rhi::Texture> texture, CpuImage cpu_image);
    Texture(std::unique_ptr<rhi::Texture> texture,
            std::shared_ptr<const Ktx2Image> ktx2_image);
    ~Texture();
    Texture(const Texture&) = delete;
    Texture& operator=(const Texture&) = delete;
    Texture(Texture&&) = delete;
    Texture& operator=(Texture&&) = delete;

    // 从图片文件加载（PNG/JPG 等 stb 支持的格式）；失败抛 std::runtime_error。
    // srgb = true 用于颜色贴图（采样时硬件解码到线性）；法线/遮罩用 false。
    // 从文件加载（stb_image 的 PNG/JPG 等，或 tinyexr 的 EXR）。
    // EXR 解码为线性 Rgba16Float；normal_map=true 时把 EXR 法线的 [-1,1] 映射到 [0,1]。
    // `.ktx2` 走 KTX2 容器（BC7/RGBA8/RGBA16F，2D 单层；非压缩格式支持数组/cube/3D），格式取自文件 vkFormat，
    // 此时忽略 srgb/normal_map；未压缩格式只取 level 0，mip 由 GPU 生成。
    [[nodiscard]] static std::shared_ptr<Texture> load(rhi::Device& device,
                                                       std::string_view path, bool srgb = true,
                                                       bool normal_map = false);
    // 单色纹理（默认材质/程序化占位用）
    [[nodiscard]] static std::shared_ptr<Texture> createSolid(rhi::Device& device,
                                                              const glm::vec4& color,
                                                              bool srgb = true);
    // 从已解码的像素创建（RGBA8 4 字节/像素，或 Rgba16Float 8 字节/像素）
    [[nodiscard]] static std::shared_ptr<Texture> create(rhi::Device& device,
                                                         std::span<const std::byte> pixels,
                                                         std::uint32_t width,
                                                         std::uint32_t height,
                                                         bool srgb = true,
                                                         float anisotropy = 8.0f,
                                                         rhi::TextureFormat format =
                                                             rhi::TextureFormat::Rgba8Unorm);

    // BC7 压缩纹理：CPU 生成完整 mip 链并逐级压缩，上传多 mip。
    // perceptual 用于 sRGB 颜色贴图；法线/ORM 用线性权重。
    [[nodiscard]] static std::shared_ptr<Texture> createCompressed(
        rhi::Device& device, std::span<const std::byte> pixels, std::uint32_t width,
        std::uint32_t height, bool srgb = true, bool perceptual = true);

    // 是否让 create() 自动压缩 >=1024 的 2D 纹理（默认关闭；流送/工具可开启）
    static void setCompressionEnabled(bool enabled) noexcept;
    [[nodiscard]] static bool compressionEnabled() noexcept;

    // 全局纹理尺寸上限（0 = 不限制）。超过上限的 2D 纹理在 CPU 端做 box 降采样，
    // 默认 2048：4K 贴图显存/带宽降为 1/4。需要在加载资产前设置。
    static void setMaxDimension(std::uint32_t max_dimension) noexcept;
    [[nodiscard]] static std::uint32_t maxDimension() noexcept;

    [[nodiscard]] rhi::Texture& rhiTexture() noexcept;
    [[nodiscard]] const rhi::Texture& rhiTexture() const noexcept;
    [[nodiscard]] rhi::Extent2D size() const noexcept;
    // 创建时保留的 CPU 图像；load/压缩纹理返回 nullptr
    [[nodiscard]] const CpuImage* cpuImage() const noexcept {
        return cpu_image_.has_value() ? &*cpu_image_ : nullptr;
    }
    // KTX2 加载的原始层级/格式（含 BC7 块）；非 KTX2 纹理返回 nullptr
    [[nodiscard]] const Ktx2Image* encodedKtx2() const noexcept {
        return ktx2_image_.get();
    }
    // 从 KTX2 原始数据重建（供匿名纹理内嵌恢复）
    static std::shared_ptr<Texture> createFromKtx2(rhi::Device& device,
                                                   std::shared_ptr<const Ktx2Image> image);

private:
    std::unique_ptr<rhi::Texture> texture_;
    std::optional<CpuImage> cpu_image_;
    std::shared_ptr<const Ktx2Image> ktx2_image_;
};

} // namespace ow::gfx
