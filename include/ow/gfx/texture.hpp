// 纹理资产：图像解码（stb_image）与 GPU 上传。
// 所有权：shared_ptr——材质/多实体可共享同一纹理，生命周期共享。
// 约束：必须在 rhi::Device 存活期间销毁（RHI 纹理析构要归还描述符）。
// 线程安全：加载限主线程。

#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

#include <glm/glm.hpp>

#include "ow/rhi/rhi.hpp"

namespace ow::gfx {

class Texture {
public:
    explicit Texture(std::unique_ptr<rhi::Texture> texture);
    ~Texture();
    Texture(const Texture&) = delete;
    Texture& operator=(const Texture&) = delete;
    Texture(Texture&&) = delete;
    Texture& operator=(Texture&&) = delete;

    // 从图片文件加载（PNG/JPG 等 stb 支持的格式）；失败抛 std::runtime_error。
    // srgb = true 用于颜色贴图（采样时硬件解码到线性）；法线/遮罩用 false。
    [[nodiscard]] static std::shared_ptr<Texture> load(rhi::Device& device,
                                                       std::string_view path, bool srgb = true);
    // 单色纹理（默认材质/程序化占位用）
    [[nodiscard]] static std::shared_ptr<Texture> createSolid(rhi::Device& device,
                                                              const glm::vec4& color,
                                                              bool srgb = true);
    // 从已解码的 RGBA8 像素创建（异步加载的完成回调里用）
    [[nodiscard]] static std::shared_ptr<Texture> create(rhi::Device& device,
                                                         std::span<const std::byte> pixels,
                                                         std::uint32_t width,
                                                         std::uint32_t height,
                                                         bool srgb = true);

    [[nodiscard]] rhi::Texture& rhiTexture() noexcept;
    [[nodiscard]] const rhi::Texture& rhiTexture() const noexcept;
    [[nodiscard]] rhi::Extent2D size() const noexcept;

private:
    std::unique_ptr<rhi::Texture> texture_;
};

} // namespace ow::gfx
