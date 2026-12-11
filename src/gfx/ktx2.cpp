// KTX2 容器读写实现。布局参考 Khronos KTX2 规范：
//   identifier(12) + header(68) + level index(24*N) + DFD + level data（最小级在前）。
// 解码只接受引擎 RHI 能直接采样的格式，其余返回 nullopt。

#include "ow/gfx/ktx2.hpp"

#include <basisu_transcoder.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <mutex>
#include <new>
#include <stdexcept>

#ifdef OW_HAVE_ZSTD
#include <zstd.h>
#endif

namespace ow::gfx {
namespace {

constexpr std::array<std::byte, 12> kIdentifier = {
    std::byte{0xAB}, std::byte{0x4B}, std::byte{0x54}, std::byte{0x58},  // «KTX
    std::byte{0x20}, std::byte{0x32}, std::byte{0x30}, std::byte{0xBB},  //  20»
    std::byte{0x0D}, std::byte{0x0A}, std::byte{0x1A}, std::byte{0x0A},  // \r\n\x1A\n
};

// VK_FORMAT_* 中引擎用到的格式编码
constexpr std::uint32_t kVkFormatRgba8Unorm = 37;
constexpr std::uint32_t kVkFormatRgba8Srgb = 43;
constexpr std::uint32_t kVkFormatRgba16Float = 97;
constexpr std::uint32_t kVkFormatBc7Unorm = 145;
constexpr std::uint32_t kVkFormatBc7Srgb = 146;

constexpr std::size_t kHeaderSize = 80;       // identifier + 68 字节头
constexpr std::size_t kLevelIndexSize = 24;   // 每级 byteOffset/byteLength/uncompressed
constexpr std::size_t kMaxLevels = 32;
constexpr std::uint32_t kMaxDimension = 16384;

// DFD（Data Format Descriptor）常量
constexpr std::uint8_t kDfdModelRgbSda = 1;
constexpr std::uint8_t kDfdModelBc7 = 134;
constexpr std::uint8_t kDfdPrimariesBt709 = 1;
constexpr std::uint8_t kDfdTransferLinear = 1;
constexpr std::uint8_t kDfdTransferSrgb = 2;
constexpr std::uint8_t kDfdChannelFloat = 0x80;
constexpr std::uint8_t kDfdChannelAlpha = 15;

bool isBc7(rhi::TextureFormat format) {
    return format == rhi::TextureFormat::Bc7Unorm ||
           format == rhi::TextureFormat::Bc7Srgb;
}

bool isSrgb(rhi::TextureFormat format) {
    return format == rhi::TextureFormat::Bc7Srgb ||
           format == rhi::TextureFormat::Rgba8Srgb;
}

std::uint32_t blockSize(rhi::TextureFormat format) {
    if (isBc7(format)) {
        return 16;
    }
    return format == rhi::TextureFormat::Rgba16Float ? 8U : 4U;
}

std::uint32_t formatTypeSize(rhi::TextureFormat format) {
    return format == rhi::TextureFormat::Rgba16Float ? 2U : 1U;
}

std::size_t levelBytes(std::uint32_t width, std::uint32_t height,
                       rhi::TextureFormat format) {
    if (isBc7(format)) {
        return static_cast<std::size_t>((width + 3U) / 4U) *
               ((height + 3U) / 4U) * 16U;
    }
    return static_cast<std::size_t>(width) * height * blockSize(format);
}

std::uint32_t vkFormatFor(rhi::TextureFormat format) {
    switch (format) {
    case rhi::TextureFormat::Bc7Unorm:
        return kVkFormatBc7Unorm;
    case rhi::TextureFormat::Bc7Srgb:
        return kVkFormatBc7Srgb;
    case rhi::TextureFormat::Rgba8Unorm:
        return kVkFormatRgba8Unorm;
    case rhi::TextureFormat::Rgba8Srgb:
        return kVkFormatRgba8Srgb;
    case rhi::TextureFormat::Rgba16Float:
        return kVkFormatRgba16Float;
    default:
        throw std::invalid_argument("KTX2 不支持的纹理格式");
    }
}

std::optional<rhi::TextureFormat> formatFromVk(std::uint32_t vk_format) {
    switch (vk_format) {
    case kVkFormatBc7Unorm:
        return rhi::TextureFormat::Bc7Unorm;
    case kVkFormatBc7Srgb:
        return rhi::TextureFormat::Bc7Srgb;
    case kVkFormatRgba8Unorm:
        return rhi::TextureFormat::Rgba8Unorm;
    case kVkFormatRgba8Srgb:
        return rhi::TextureFormat::Rgba8Srgb;
    case kVkFormatRgba16Float:
        return rhi::TextureFormat::Rgba16Float;
    default:
        return std::nullopt;
    }
}

void writeU8(std::vector<std::byte>& out, std::uint8_t value) {
    out.push_back(static_cast<std::byte>(value));
}

void writeU16(std::vector<std::byte>& out, std::uint16_t value) {
    out.push_back(static_cast<std::byte>(value & 0xFFU));
    out.push_back(static_cast<std::byte>((value >> 8U) & 0xFFU));
}

void writeU32(std::vector<std::byte>& out, std::uint32_t value) {
    out.push_back(static_cast<std::byte>(value & 0xFFU));
    out.push_back(static_cast<std::byte>((value >> 8U) & 0xFFU));
    out.push_back(static_cast<std::byte>((value >> 16U) & 0xFFU));
    out.push_back(static_cast<std::byte>((value >> 24U) & 0xFFU));
}

void writeU64(std::vector<std::byte>& out, std::uint64_t value) {
    for (int shift = 0; shift < 64; shift += 8) {
        out.push_back(static_cast<std::byte>((value >> shift) & 0xFFU));
    }
}

std::uint16_t readU16(std::span<const std::byte> data, std::size_t offset) {
    return static_cast<std::uint16_t>(
        std::to_integer<std::uint16_t>(data[offset]) |
        (std::to_integer<std::uint16_t>(data[offset + 1U]) << 8U));
}

std::uint32_t readU32(std::span<const std::byte> data, std::size_t offset) {
    return std::to_integer<std::uint32_t>(data[offset]) |
           (std::to_integer<std::uint32_t>(data[offset + 1U]) << 8U) |
           (std::to_integer<std::uint32_t>(data[offset + 2U]) << 16U) |
           (std::to_integer<std::uint32_t>(data[offset + 3U]) << 24U);
}

std::uint64_t readU64(std::span<const std::byte> data, std::size_t offset) {
    std::uint64_t value = 0;
    for (int index = 0; index < 8; ++index) {
        value |= std::to_integer<std::uint64_t>(data[offset + static_cast<std::size_t>(index)])
                 << (index * 8);
    }
    return value;
}

// 构造单色模型 DFD；BC7 一个样本，RGBA8/RGBA16F 四个样本（R/G/B/A）。
// bitOffset/bitLength 按 Khronos DFD 规范（bitLength 存实际位数 - 1）。
std::vector<std::byte> buildDfd(rhi::TextureFormat format) {
    const bool bc7 = isBc7(format);
    const std::uint32_t samples = bc7 ? 1U : 4U;
    const auto descriptor_block_size = static_cast<std::uint16_t>(24U + 16U * samples);
    std::vector<std::byte> dfd;
    dfd.reserve(4U + descriptor_block_size);
    writeU32(dfd, 4U + descriptor_block_size);
    writeU16(dfd, 0U);  // vendorId：Khronos
    writeU16(dfd, 0U);  // descriptorType：基础格式
    writeU16(dfd, 2U);  // versionNumber
    writeU16(dfd, descriptor_block_size);
    writeU8(dfd, bc7 ? kDfdModelBc7 : kDfdModelRgbSda);
    writeU8(dfd, kDfdPrimariesBt709);
    writeU8(dfd, isSrgb(format) ? kDfdTransferSrgb : kDfdTransferLinear);
    writeU8(dfd, 0U);  // flags
    // texelBlockDimension：BC7 是 4x4（存 3,3），未压缩是 1x1（存 0,0）
    writeU8(dfd, bc7 ? 3U : 0U);
    writeU8(dfd, bc7 ? 3U : 0U);
    writeU8(dfd, 0U);
    writeU8(dfd, 0U);
    // bytesPlane：每块/像素的字节数，其余平面为 0
    writeU8(dfd, static_cast<std::uint8_t>(blockSize(format)));
    for (int index = 1; index < 8; ++index) {
        writeU8(dfd, 0U);
    }

    const auto writeSample = [&dfd](std::uint16_t bit_offset, std::uint8_t bit_length,
                                    std::uint8_t channel, std::uint32_t upper) {
        writeU16(dfd, bit_offset);
        writeU8(dfd, bit_length);
        writeU8(dfd, channel);
        for (int index = 0; index < 4; ++index) {
            writeU8(dfd, 0U);  // samplePosition
        }
        writeU32(dfd, 0U);  // sampleLower
        writeU32(dfd, upper);
    };
    if (bc7) {
        // BC7 整体作为一个 128 位 RGB 样本
        writeSample(0U, 127U, 0U, 0xFFFFFFFFU);
    } else if (format == rhi::TextureFormat::Rgba16Float) {
        writeSample(0U, 15U, kDfdChannelFloat | 0U, 0xFFFFFFFFU);       // R
        writeSample(16U, 15U, kDfdChannelFloat | 1U, 0xFFFFFFFFU);      // G
        writeSample(32U, 15U, kDfdChannelFloat | 2U, 0xFFFFFFFFU);      // B
        writeSample(48U, 15U, kDfdChannelFloat | kDfdChannelAlpha, 0xFFFFFFFFU);  // A
    } else {
        writeSample(0U, 7U, 0U, 0xFFU);                                  // R
        writeSample(8U, 7U, 1U, 0xFFU);                                  // G
        writeSample(16U, 7U, 2U, 0xFFU);                                 // B
        writeSample(24U, 7U, kDfdChannelAlpha, 0xFFU);                   // A
    }
    return dfd;
}

// 校验 DFD 与 vkFormat 一致，防止把 A 格式的数据当 B 格式采样。
bool dfdMatches(std::span<const std::byte> dfd, rhi::TextureFormat format,
                bool supercompressed) {
    if (dfd.size() < 4U + 24U) {
        return false;
    }
    const std::uint32_t total = readU32(dfd, 0U);
    if (total < 4U + 24U || total > dfd.size()) {
        return false;
    }
    const std::uint16_t block_size = readU16(dfd, 10U);
    if (block_size < 24U || 4U + block_size > total) {
        return false;
    }
    const std::uint8_t color_model = std::to_integer<std::uint8_t>(dfd[12U]);
    const std::uint8_t transfer = std::to_integer<std::uint8_t>(dfd[14U]);
    const std::uint8_t bytes_plane = std::to_integer<std::uint8_t>(dfd[20U]);
    const std::uint8_t expected_model = isBc7(format) ? kDfdModelBc7 : kDfdModelRgbSda;
    const std::uint8_t expected_transfer =
        isSrgb(format) ? kDfdTransferSrgb : kDfdTransferLinear;
    const bool plane_ok =
        supercompressed
            ? (bytes_plane == 0U ||
               bytes_plane == static_cast<std::uint8_t>(blockSize(format)))
            : bytes_plane == static_cast<std::uint8_t>(blockSize(format));
    return color_model == expected_model && transfer == expected_transfer && plane_ok;
}

std::size_t alignUp(std::size_t value, std::size_t alignment) {
    return (value + alignment - 1U) / alignment * alignment;
}

} // namespace

// Basis 超压缩（ETC1S/UASTC）转码为 RGBA8；只支持单图 2D、无 padding 裁剪。
std::optional<Ktx2Image> transcodeBasisKtx2(std::span<const std::byte> data) {
    // 转码查找表只初始化一次（XUASTC/UASTC 路径依赖）
    static std::once_flag init_flag;
    std::call_once(init_flag, [] { basist::basisu_transcoder_init(); });
    basist::ktx2_transcoder transcoder;
    const auto size = static_cast<std::uint32_t>(data.size());
    if (!transcoder.init(data.data(), size)) {
        return std::nullopt;
    }
    if (!transcoder.start_transcoding()) {
        return std::nullopt;
    }
    if (transcoder.get_faces() != 1U || transcoder.get_layers() != 0U) {
        return std::nullopt;
    }
    const std::uint32_t levels = transcoder.get_levels();
    if (levels == 0U || levels > kMaxLevels) {
        return std::nullopt;
    }
    if (transcoder.get_width() == 0U || transcoder.get_height() == 0U ||
        transcoder.get_width() > kMaxDimension ||
        transcoder.get_height() > kMaxDimension) {
        return std::nullopt;
    }
    // sRGB 从 DFD 的 transfer function 读取（与引擎自身的 KTX2 编码约定一致）
    const std::uint32_t dfd_offset = readU32(data, 48U);
    const std::uint32_t dfd_length = readU32(data, 52U);
    bool srgb = true;
    if (static_cast<std::size_t>(dfd_offset) + dfd_length <= data.size() &&
        dfd_length > 14U) {
        srgb = std::to_integer<std::uint8_t>(
                   data[static_cast<std::size_t>(dfd_offset) + 14U]) == kDfdTransferSrgb;
    }
    Ktx2Image image;
    image.format_ =
        srgb ? rhi::TextureFormat::Rgba8Srgb : rhi::TextureFormat::Rgba8Unorm;
    image.width_ = transcoder.get_width();
    image.height_ = transcoder.get_height();
    for (std::uint32_t level = 0; level < levels; ++level) {
        basist::ktx2_image_level_info level_info{};
        if (!transcoder.get_image_level_info(level_info, level, 0, 0)) {
            return std::nullopt;
        }
        // 块对齐的物理尺寸可能大于原始尺寸（如 XUASTC 5x5 块）：按物理尺寸
        // 转码后逐行裁剪到 m_orig_width/m_orig_height
        const std::size_t physical_pixels =
            static_cast<std::size_t>(level_info.m_width) * level_info.m_height;
        std::vector<std::byte> rgba(physical_pixels * 4U);
        if (!transcoder.transcode_image_level(
                level, 0, 0, rgba.data(),
                static_cast<std::uint32_t>(physical_pixels),
                basist::transcoder_texture_format::cTFRGBA32)) {
            return std::nullopt;
        }
        Ktx2Level out;
        out.width_ = level_info.m_orig_width;
        out.height_ = level_info.m_orig_height;
        const std::size_t row_bytes =
            static_cast<std::size_t>(level_info.m_orig_width) * 4U;
        if (row_bytes == static_cast<std::size_t>(level_info.m_width) * 4U) {
            out.data_ = std::move(rgba);
        } else {
            out.data_.resize(row_bytes * level_info.m_orig_height);
            for (std::uint32_t row = 0; row < level_info.m_orig_height; ++row) {
                std::memcpy(out.data_.data() + static_cast<std::size_t>(row) * row_bytes,
                            rgba.data() + static_cast<std::size_t>(row) *
                                              level_info.m_width * 4U,
                            row_bytes);
            }
        }
        image.levels_.push_back(std::move(out));
    }
    return image;
}

std::optional<Ktx2Image> decodeKtx2(std::span<const std::byte> data) {
    if (data.size() < kHeaderSize) {
        return std::nullopt;
    }
    if (!std::equal(kIdentifier.begin(), kIdentifier.end(), data.begin())) {
        return std::nullopt;
    }
    const std::uint32_t vk_format = readU32(data, 12U);
    const std::uint32_t type_size = readU32(data, 16U);
    const std::uint32_t width = readU32(data, 20U);
    const std::uint32_t height = readU32(data, 24U);
    const std::uint32_t depth = readU32(data, 28U);
    const std::uint32_t layer_count = readU32(data, 32U);
    const std::uint32_t face_count = readU32(data, 36U);
    const std::uint32_t level_count = readU32(data, 40U);
    const std::uint32_t supercompression = readU32(data, 44U);

    // Basis 超压缩：vkFormat = 0，由 Basis 转码器解码（只支持 2D 单图）
    if (vk_format == 0U) {
        if (layer_count != 0U || face_count != 1U || depth != 0U ||
            (supercompression != 1U && supercompression != 2U)) {
            return std::nullopt;
        }
        return transcodeBasisKtx2(data);
    }
    const std::optional<rhi::TextureFormat> format = formatFromVk(vk_format);
    if (!format.has_value() || type_size != formatTypeSize(*format)) {
        return std::nullopt;
    }
    if (width == 0U || height == 0U || width > kMaxDimension || height > kMaxDimension) {
        return std::nullopt;
    }
    // 只接受 2D（单面/数组/cube）或 3D、无超压缩或 Zstd
    if ((layer_count != 0U && (face_count != 1U || depth != 0U)) ||
        (face_count != 1U && face_count != 6U) ||
        (supercompression != 0U && supercompression != 2U)) {
        return std::nullopt;
    }
#ifndef OW_HAVE_ZSTD
    if (supercompression == 2U) {
        return std::nullopt;  // 构建时未链接 Zstd
    }
#endif
    const bool cube = face_count == 6U;
    const bool array = layer_count != 0U;
    if (cube && depth != 0U) {
        return std::nullopt;  // cube 与 3D 互斥
    }
    const bool volume = depth != 0U;
    if (cube && width != height) {
        return std::nullopt;  // 规范要求 cube 面为正方形
    }
    if (volume && depth > kMaxDimension) {
        return std::nullopt;
    }
    if (level_count == 0U || level_count > kMaxLevels) {
        return std::nullopt;
    }
    // levelCount 不能超过完整 mip 链（floor(log2(max(w,h)))+1）
    std::uint32_t max_levels = 1U;
    for (std::uint32_t dimension = std::max({width, height, volume ? depth : 1U});
         dimension > 1U; dimension >>= 1U) {
        ++max_levels;
    }
    if (level_count > max_levels) {
        return std::nullopt;
    }
    const std::size_t level_index_end =
        kHeaderSize + static_cast<std::size_t>(level_count) * kLevelIndexSize;
    if (level_index_end > data.size()) {
        return std::nullopt;
    }
    const std::uint32_t dfd_offset = readU32(data, 48U);
    // 无超压缩或 Zstd 时 SGD 必须为空
    const std::uint32_t dfd_length = readU32(data, 52U);
    const std::uint32_t kvd_offset = readU32(data, 56U);
    const std::uint32_t kvd_length = readU32(data, 60U);
    const std::uint64_t sgd_offset = readU64(data, 64U);
    const std::uint64_t sgd_length = readU64(data, 72U);
    if (sgd_offset != 0U || sgd_length != 0U) {
        return std::nullopt;
    }
    if (dfd_offset < level_index_end || dfd_length < 28U ||
        static_cast<std::uint64_t>(dfd_offset) + dfd_length > data.size()) {
        return std::nullopt;
    }
    if (!dfdMatches(data.subspan(dfd_offset, dfd_length), *format,
                    supercompression != 0U)) {
        return std::nullopt;
    }
    if (kvd_length == 0U && kvd_offset != 0U) {
        return std::nullopt;
    }
    if (kvd_length != 0U) {
        if (kvd_offset < kHeaderSize ||
            static_cast<std::uint64_t>(kvd_offset) + kvd_length > data.size()) {
            return std::nullopt;
        }
    }

    Ktx2Image image;
    image.format_ = *format;
    image.width_ = width;
    image.height_ = height;
    image.cube_ = cube;
    image.volume_ = volume;
    image.depth_ = volume ? depth : 1U;
    image.layers_ = array ? layer_count : 1U;
    image.levels_.reserve(level_count);
    for (std::uint32_t level = 0; level < level_count; ++level) {
        const std::size_t index_offset = kHeaderSize + level * kLevelIndexSize;
        const std::uint64_t byte_offset = readU64(data, index_offset);
        const std::uint64_t byte_length = readU64(data, index_offset + 8U);
        [[maybe_unused]] const std::uint64_t uncompressed_length =
            readU64(data, index_offset + 16U);
        const std::uint32_t level_width = std::max(1U, width >> level);
        const std::uint32_t level_height = std::max(1U, height >> level);
        const std::uint32_t level_depth = volume ? std::max(1U, depth >> level) : 1U;
        const std::size_t expected = levelBytes(level_width, level_height, *format) *
                                     (cube ? 6U : 1U) * level_depth *
                                     (array ? layer_count : 1U);
        // 用减法比较避免 byte_offset + byte_length 的 uint64 回绕
        if (byte_offset < level_index_end || byte_offset > data.size() ||
            byte_length > data.size() - byte_offset) {
            return std::nullopt;
        }
        Ktx2Level ktx_level;
        ktx_level.width_ = level_width;
        ktx_level.height_ = level_height;
        ktx_level.depth_ = level_depth;
        if (supercompression == 0U) {
            if (byte_length != expected) {
                return std::nullopt;
            }
            ktx_level.data_.assign(
                data.begin() + static_cast<std::ptrdiff_t>(byte_offset),
                data.begin() + static_cast<std::ptrdiff_t>(byte_offset + byte_length));
        } else {
#ifdef OW_HAVE_ZSTD
            if (uncompressed_length != expected) {
                return std::nullopt;
            }
            // 恶意头可声明超大解压尺寸：限制单级上限并兜底分配失败
            constexpr std::size_t kMaxLevelBytes = 512ULL * 1024ULL * 1024ULL;
            if (expected > kMaxLevelBytes) {
                return std::nullopt;
            }
            try {
                ktx_level.data_.resize(expected);
            } catch (const std::bad_alloc&) {
                return std::nullopt;
            }
            const std::size_t result = ZSTD_decompress(
                ktx_level.data_.data(), expected,
                data.data() + static_cast<std::ptrdiff_t>(byte_offset),
                static_cast<std::size_t>(byte_length));
            if (ZSTD_isError(result) || result != expected) {
                return std::nullopt;
            }
#else
            return std::nullopt;
#endif
        }
        image.levels_.push_back(std::move(ktx_level));
    }
    return image;
}

std::vector<std::byte> encodeKtx2(const Ktx2Image& image) {
    if (image.levels_.empty() || image.levels_.size() > kMaxLevels) {
        throw std::invalid_argument("KTX2 级别数量非法");
    }
    if (image.width_ == 0U || image.height_ == 0U ||
        image.width_ > kMaxDimension || image.height_ > kMaxDimension) {
        throw std::invalid_argument("KTX2 尺寸非法");
    }
    if (image.cube_ && image.width_ != image.height_) {
        throw std::invalid_argument("KTX2 cube 面必须为正方形");
    }
    if (image.cube_ && image.volume_) {
        throw std::invalid_argument("KTX2 不能同时是 cube 与 3D");
    }
    if (image.layers_ > 1U && (image.cube_ || image.volume_)) {
        throw std::invalid_argument("KTX2 数组不能同时是 cube/3D");
    }
    if (image.volume_ && (image.depth_ == 0U || image.depth_ > kMaxDimension)) {
        throw std::invalid_argument("KTX2 3D 深度非法");
    }
    // 级别数不能超过完整 mip 链
    std::size_t max_levels = 1U;
    for (std::uint32_t dimension =
             std::max({image.width_, image.height_, image.volume_ ? image.depth_ : 1U});
         dimension > 1U; dimension >>= 1U) {
        ++max_levels;
    }
    if (image.levels_.size() > max_levels) {
        throw std::invalid_argument("KTX2 级别超过完整 mip 链");
    }
    const std::uint32_t vk_format = vkFormatFor(image.format_);
    const std::vector<std::byte> dfd = buildDfd(image.format_);
    const std::size_t level_count = image.levels_.size();
    const std::size_t faces = image.cube_ ? 6U : 1U;
    const std::size_t layers = std::max<std::size_t>(image.layers_, 1U);
    const std::size_t data_start = alignUp(kHeaderSize + level_count * kLevelIndexSize +
                                               dfd.size(),
                                           4U);

    // 先检查每级尺寸/数据，再计算最大文件尺寸
    std::size_t total = data_start;
    for (std::size_t level = 0; level < level_count; ++level) {
        const Ktx2Level& ktx_level = image.levels_[level];
        const std::uint32_t expected_width = std::max(1U, image.width_ >> level);
        const std::uint32_t expected_height = std::max(1U, image.height_ >> level);
        const std::uint32_t expected_depth =
            image.volume_ ? std::max(1U, image.depth_ >> level) : 1U;
        if (ktx_level.width_ != expected_width || ktx_level.height_ != expected_height ||
            ktx_level.depth_ != expected_depth) {
            throw std::invalid_argument("KTX2 级别尺寸不连续");
        }
        if (ktx_level.data_.size() !=
            levelBytes(expected_width, expected_height, image.format_) * faces *
                expected_depth * layers) {
            throw std::invalid_argument("KTX2 级别数据长度不符");
        }
        total = alignUp(total, blockSize(image.format_)) + ktx_level.data_.size();
    }
    total = alignUp(total, 4U);

    // level data 从最小级写到最大级；索引仍按 level 0..N-1 记录偏移
    std::vector<std::uint64_t> offsets(level_count, 0U);
    std::vector<std::uint64_t> lengths(level_count, 0U);
    std::size_t cursor = data_start;
    for (std::size_t level = level_count; level-- > 0;) {
        cursor = alignUp(cursor, blockSize(image.format_));
        offsets[level] = cursor;
        lengths[level] = image.levels_[level].data_.size();
        cursor += image.levels_[level].data_.size();
    }

    std::vector<std::byte> out;
    out.reserve(total);
    out.insert(out.end(), kIdentifier.begin(), kIdentifier.end());
    writeU32(out, vk_format);
    writeU32(out, formatTypeSize(image.format_));
    writeU32(out, image.width_);
    writeU32(out, image.height_);
    writeU32(out, image.volume_ ? image.depth_ : 0U);  // pixelDepth
    writeU32(out, image.layers_ > 1U ? image.layers_ : 0U);  // layerCount
    writeU32(out, static_cast<std::uint32_t>(faces));  // faceCount
    writeU32(out, static_cast<std::uint32_t>(level_count));
    writeU32(out, 0U);  // supercompressionScheme
    writeU32(out, static_cast<std::uint32_t>(kHeaderSize + level_count * kLevelIndexSize));
    writeU32(out, static_cast<std::uint32_t>(dfd.size()));
    writeU32(out, 0U);  // kvdByteOffset
    writeU32(out, 0U);  // kvdByteLength
    writeU64(out, 0U);  // sgdByteOffset
    writeU64(out, 0U);  // sgdByteLength
    for (std::size_t level = 0; level < level_count; ++level) {
        writeU64(out, offsets[level]);
        writeU64(out, lengths[level]);
        writeU64(out, lengths[level]);  // 无超压缩：uncompressed = compressed
    }
    out.insert(out.end(), dfd.begin(), dfd.end());
    out.resize(data_start, std::byte{0});
    for (std::size_t level = level_count; level-- > 0;) {
        out.resize(static_cast<std::size_t>(offsets[level]), std::byte{0});
        out.insert(out.end(), image.levels_[level].data_.begin(),
                   image.levels_[level].data_.end());
    }
    out.resize(total, std::byte{0});
    return out;
}

} // namespace ow::gfx
