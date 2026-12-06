// 图像解码：stb_image 覆盖 PNG/JPG/TGA 等，tinyexr 覆盖 EXR。
// 统一输出 ModelImage；EXR 保持线性 Rgba16Float，法线 EXR 在解码时
// 把 [-1,1] 映射到引擎约定的 [0,1] 编码。
// 线程安全：纯函数，可同时在后台线程调用。

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

#include "ow/gfx/mesh_loader.hpp"

namespace ow::rhi {
class Device;
}

namespace ow::gfx {

class Texture;

// 从内存解码（按 EXR magic 自动选择解码器）；失败返回 nullptr。
// normal_map 只影响 EXR：把 [-1,1] 法线映射到 [0,1]。
[[nodiscard]] std::shared_ptr<ModelImage> decodeImageMemory(std::span<const std::byte> bytes,
                                                            bool normal_map = false);

// 从文件解码；失败返回 nullptr。
[[nodiscard]] std::shared_ptr<ModelImage> loadImageFile(std::string_view path,
                                                        bool normal_map = false);

// 取像素：8-bit 路径直接读字节，Rgba16Float 量化；越界返回不透明黑。
[[nodiscard]] std::array<std::uint8_t, 4> imagePixel8(const ModelImage& image, std::uint32_t x,
                                                      std::uint32_t y) noexcept;

// 取像素的线性浮点值（Rgba8 归一化到 0..1）。
[[nodiscard]] std::array<float, 4> imagePixelFloat(const ModelImage& image, std::uint32_t x,
                                                   std::uint32_t y) noexcept;

// 上传解码结果：Rgba16Float 用线性半浮点格式，其余按 srgb 选择 RGBA8 格式。
[[nodiscard]] std::shared_ptr<Texture> createTextureFromImage(rhi::Device& device,
                                                              const ModelImage& image,
                                                              bool srgb = true);

// IEEE 754 binary16 转换（法线/EXR 数据上传用）。
[[nodiscard]] std::uint16_t floatToHalf(float value) noexcept;
[[nodiscard]] float halfToFloat(std::uint16_t value) noexcept;

} // namespace ow::gfx
