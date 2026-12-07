// KTX2 纹理容器读写：BC7（UNORM/SRGB）、RGBA8（UNORM/SRGB）、RGBA16F。
// 只支持 2D、单层、单面、levelCount 1..32、无 supercompression 的文件。
// 数据层（本文件）不接触 GPU；GPU 上传由 Texture::load 完成。
// 解码对不可信输入严格校验，失败返回 nullopt；编码对非法参数抛 std::invalid_argument。
// 线程安全：无共享状态，纯函数可并发调用。

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "ow/rhi/rhi.hpp"

namespace ow::gfx {

struct Ktx2Level {
    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    std::vector<std::byte> data_;
};

// levels_ 从最大级（level 0）到最小级排列，与 TextureDesc::mips_ 顺序一致。
struct Ktx2Image {
    rhi::TextureFormat format_ = rhi::TextureFormat::Bc7Unorm;
    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    std::vector<Ktx2Level> levels_;
};

// 解析 KTX2 文件字节；不支持的格式/超压缩/数组/cube/3D/畸形数据返回 nullopt。
[[nodiscard]] std::optional<Ktx2Image> decodeKtx2(std::span<const std::byte> data);

// 编码为 KTX2 文件字节；格式不支持、level 链不完整、数据长度不符时抛异常。
[[nodiscard]] std::vector<std::byte> encodeKtx2(const Ktx2Image& image);

} // namespace ow::gfx
