// KTX2 容器测试：三种格式往返、mip 链顺序、字节布局、畸形包拒绝。
// 纯 CPU，不创建窗口/GPU 设备。

#include <ow/gfx/ktx2.hpp>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

std::size_t levelBytes(std::uint32_t width, std::uint32_t height,
                       ow::rhi::TextureFormat format) {
    if (format == ow::rhi::TextureFormat::Bc7Unorm ||
        format == ow::rhi::TextureFormat::Bc7Srgb) {
        return static_cast<std::size_t>((width + 3U) / 4U) * ((height + 3U) / 4U) * 16U;
    }
    const std::size_t pixel = format == ow::rhi::TextureFormat::Rgba16Float ? 8U : 4U;
    return static_cast<std::size_t>(width) * height * pixel;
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
        ktx_level.data_.resize(levelBytes(ktx_level.width_, ktx_level.height_, format));
        for (std::size_t index = 0; index < ktx_level.data_.size(); ++index) {
            ktx_level.data_[index] =
                std::byte{static_cast<std::uint8_t>((level * 37U + index * 7U) & 0xFFU)};
        }
        image.levels_.push_back(std::move(ktx_level));
    }
    return image;
}

bool sameImage(const ow::gfx::Ktx2Image& left, const ow::gfx::Ktx2Image& right) {
    if (left.format_ != right.format_ || left.width_ != right.width_ ||
        left.height_ != right.height_ || left.cube_ != right.cube_ ||
        left.volume_ != right.volume_ || left.depth_ != right.depth_ ||
        left.layers_ != right.layers_ || left.levels_.size() != right.levels_.size()) {
        return false;
    }
    for (std::size_t index = 0; index < left.levels_.size(); ++index) {
        if (left.levels_[index].width_ != right.levels_[index].width_ ||
            left.levels_[index].height_ != right.levels_[index].height_ ||
            left.levels_[index].depth_ != right.levels_[index].depth_ ||
            left.levels_[index].data_ != right.levels_[index].data_) {
            return false;
        }
    }
    return true;
}

void putU32(std::vector<std::byte>& data, std::size_t offset, std::uint32_t value) {
    for (int index = 0; index < 4; ++index) {
        data[offset + static_cast<std::size_t>(index)] =
            std::byte{static_cast<std::uint8_t>((value >> (index * 8)) & 0xFFU)};
    }
}

void putU64(std::vector<std::byte>& data, std::size_t offset, std::uint64_t value) {
    for (int index = 0; index < 8; ++index) {
        data[offset + static_cast<std::size_t>(index)] =
            std::byte{static_cast<std::uint8_t>((value >> (index * 8)) & 0xFFU)};
    }
}

std::uint32_t getU32(const std::vector<std::byte>& data, std::size_t offset) {
    std::uint32_t value = 0;
    for (int index = 0; index < 4; ++index) {
        value |= std::to_integer<std::uint32_t>(
                     data[offset + static_cast<std::size_t>(index)])
                 << (index * 8);
    }
    return value;
}

} // namespace

int main() {
    using ow::gfx::Ktx2Image;
    using ow::rhi::TextureFormat;

    // 1. 格式往返与 mip 链
    {
        struct Case {
            TextureFormat format;
            std::uint32_t width;
            std::uint32_t height;
            std::uint32_t levels;
        };
        const Case cases[] = {
            {TextureFormat::Bc7Unorm, 4, 4, 1},
            {TextureFormat::Bc7Srgb, 8, 8, 4},
            {TextureFormat::Bc7Unorm, 5, 3, 1},
            {TextureFormat::Rgba8Unorm, 2, 2, 1},
            {TextureFormat::Rgba8Srgb, 3, 3, 2},
            {TextureFormat::Rgba16Float, 2, 2, 2},
        };
        for (const Case& test : cases) {
            const Ktx2Image image = makeImage(test.format, test.width, test.height,
                                              test.levels);
            const std::vector<std::byte> encoded = ow::gfx::encodeKtx2(image);
            const auto decoded = ow::gfx::decodeKtx2(encoded);
            check(decoded.has_value(), "合法文件解码成功");
            if (decoded.has_value()) {
                check(sameImage(image, *decoded), "编解码往返逐字节一致");
                check(decoded->levels_[0].width_ == test.width &&
                          decoded->levels_[0].height_ == test.height,
                      "level 0 是最大级");
            }
        }
    }

    // 1b. Cube：六面数据连续，faceCount=6
    {
        ow::gfx::Ktx2Image cube;
        cube.format_ = TextureFormat::Rgba8Unorm;
        cube.width_ = 2;
        cube.height_ = 2;
        cube.cube_ = true;
        ow::gfx::Ktx2Level level;
        level.width_ = 2;
        level.height_ = 2;
        level.data_.resize(2U * 2U * 4U * 6U);
        for (std::size_t index = 0; index < level.data_.size(); ++index) {
            level.data_[index] = std::byte{static_cast<std::uint8_t>(index & 0xFFU)};
        }
        cube.levels_.push_back(std::move(level));
        const std::vector<std::byte> encoded = ow::gfx::encodeKtx2(cube);
        check(getU32(encoded, 36U) == 6U, "cube faceCount=6");
        const auto decoded = ow::gfx::decodeKtx2(encoded);
        check(decoded.has_value() && decoded->cube_ && sameImage(cube, *decoded),
              "cube 编解码往返");

        // cube + mip 链
        ow::gfx::Ktx2Image mip_cube;
        mip_cube.format_ = TextureFormat::Rgba8Srgb;
        mip_cube.width_ = 4;
        mip_cube.height_ = 4;
        mip_cube.cube_ = true;
        for (std::uint32_t level_index = 0; level_index < 3; ++level_index) {
            ow::gfx::Ktx2Level ktx_level;
            ktx_level.width_ = std::max(1U, 4U >> level_index);
            ktx_level.height_ = ktx_level.width_;
            ktx_level.data_.resize(static_cast<std::size_t>(ktx_level.width_) *
                                   ktx_level.height_ * 4U * 6U);
            for (std::size_t index = 0; index < ktx_level.data_.size(); ++index) {
                ktx_level.data_[index] =
                    std::byte{static_cast<std::uint8_t>((index + level_index) & 0xFFU)};
            }
            mip_cube.levels_.push_back(std::move(ktx_level));
        }
        const auto mip_encoded = ow::gfx::encodeKtx2(mip_cube);
        const auto mip_decoded = ow::gfx::decodeKtx2(mip_encoded);
        check(mip_decoded.has_value() && mip_decoded->cube_ &&
                  sameImage(mip_cube, *mip_decoded),
              "cube mip 链往返");
    }

    // 1c. 3D：depth 层连续，深度逐级减半
    {
        ow::gfx::Ktx2Image volume;
        volume.format_ = TextureFormat::Rgba8Unorm;
        volume.width_ = 4;
        volume.height_ = 4;
        volume.volume_ = true;
        volume.depth_ = 4;
        for (std::uint32_t level_index = 0; level_index < 3; ++level_index) {
            ow::gfx::Ktx2Level level;
            level.width_ = std::max(1U, 4U >> level_index);
            level.height_ = level.width_;
            level.depth_ = std::max(1U, 4U >> level_index);
            level.data_.resize(static_cast<std::size_t>(level.width_) * level.height_ *
                               level.depth_ * 4U);
            for (std::size_t index = 0; index < level.data_.size(); ++index) {
                level.data_[index] =
                    std::byte{static_cast<std::uint8_t>((index + level_index * 3U) & 0xFFU)};
            }
            volume.levels_.push_back(std::move(level));
        }
        const std::vector<std::byte> encoded = ow::gfx::encodeKtx2(volume);
        check(getU32(encoded, 28U) == 4U, "3D pixelDepth");
        const auto decoded = ow::gfx::decodeKtx2(encoded);
        check(decoded.has_value() && decoded->volume_ && decoded->depth_ == 4 &&
                  sameImage(volume, *decoded),
              "3D 编解码往返（深度逐级减半）");

        // RGBA16F 单级
        ow::gfx::Ktx2Image half;
        half.format_ = TextureFormat::Rgba16Float;
        half.width_ = 2;
        half.height_ = 2;
        half.volume_ = true;
        half.depth_ = 2;
        ow::gfx::Ktx2Level half_level;
        half_level.width_ = 2;
        half_level.height_ = 2;
        half_level.depth_ = 2;
        half_level.data_.resize(2U * 2U * 2U * 8U);
        half.levels_.push_back(std::move(half_level));
        const auto half_decoded =
            ow::gfx::decodeKtx2(ow::gfx::encodeKtx2(half));
        check(half_decoded.has_value() && sameImage(half, *half_decoded),
              "RGBA16F 3D 往返");

        // cube + depth 互斥
        ow::gfx::Ktx2Image conflict = volume;
        conflict.cube_ = true;
        bool threw = false;
        try {
            (void)ow::gfx::encodeKtx2(conflict);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "cube + 3D 编码拒绝");
    }

    // 1d. 深度主导的 3D mip 链（1x1x8 4 级，levelCount 上限按 max(w,h,d)）
    {
        ow::gfx::Ktx2Image deep;
        deep.format_ = TextureFormat::Rgba8Unorm;
        deep.width_ = 1;
        deep.height_ = 1;
        deep.volume_ = true;
        deep.depth_ = 8;
        for (std::uint32_t level_index = 0; level_index < 4; ++level_index) {
            ow::gfx::Ktx2Level level;
            level.width_ = 1;
            level.height_ = 1;
            level.depth_ = std::max(1U, 8U >> level_index);
            level.data_.resize(static_cast<std::size_t>(level.depth_) * 4U);
            deep.levels_.push_back(std::move(level));
        }
        const auto decoded = ow::gfx::decodeKtx2(ow::gfx::encodeKtx2(deep));
        check(decoded.has_value() && sameImage(deep, *decoded),
              "深度主导的 3D mip 链往返");
    }

    // 1e. 2D 数组：layerCount 层连续，mip 每级 ×layers
    {
        ow::gfx::Ktx2Image array;
        array.format_ = TextureFormat::Rgba8Srgb;
        array.width_ = 2;
        array.height_ = 2;
        array.layers_ = 3;
        for (std::uint32_t level_index = 0; level_index < 2; ++level_index) {
            ow::gfx::Ktx2Level level;
            level.width_ = std::max(1U, 2U >> level_index);
            level.height_ = level.width_;
            level.data_.resize(static_cast<std::size_t>(level.width_) * level.height_ *
                               4U * 3U);
            for (std::size_t index = 0; index < level.data_.size(); ++index) {
                level.data_[index] =
                    std::byte{static_cast<std::uint8_t>((index + level_index) & 0xFFU)};
            }
            array.levels_.push_back(std::move(level));
        }
        const std::vector<std::byte> encoded = ow::gfx::encodeKtx2(array);
        check(getU32(encoded, 32U) == 3U, "数组 layerCount");
        const auto decoded = ow::gfx::decodeKtx2(encoded);
        check(decoded.has_value() && decoded->layers_ == 3 && sameImage(array, *decoded),
              "2D 数组编解码往返");

        // 数组与 cube/3D 互斥
        ow::gfx::Ktx2Image conflict = array;
        conflict.cube_ = true;
        bool threw = false;
        try {
            (void)ow::gfx::encodeKtx2(conflict);
        } catch (const std::invalid_argument&) {
            threw = true;
        }
        check(threw, "数组 + cube 编码拒绝");
    }

    // 2. 头部字段与标识符
    {
        const Ktx2Image image = makeImage(TextureFormat::Bc7Srgb, 8, 8, 4);
        const std::vector<std::byte> encoded = ow::gfx::encodeKtx2(image);
        const std::uint8_t expected_id[12] = {0xAB, 0x4B, 0x54, 0x58, 0x20, 0x32,
                                              0x30, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A};
        bool id_ok = true;
        for (std::size_t index = 0; index < 12; ++index) {
            if (std::to_integer<std::uint8_t>(encoded[index]) != expected_id[index]) {
                id_ok = false;
            }
        }
        check(id_ok, "KTX2 标识符");
        check(getU32(encoded, 12U) == 146U, "BC7_SRGB 的 vkFormat");
        check(getU32(encoded, 16U) == 1U, "BC7 typeSize");
        check(getU32(encoded, 20U) == 8U && getU32(encoded, 24U) == 8U, "头部尺寸");
        check(getU32(encoded, 28U) == 0U && getU32(encoded, 32U) == 0U &&
                  getU32(encoded, 36U) == 1U,
              "2D 单层单面");
        check(getU32(encoded, 40U) == 4U, "levelCount");
        check(getU32(encoded, 44U) == 0U, "无超压缩");

        const Ktx2Image rgba = makeImage(TextureFormat::Rgba16Float, 2, 2, 1);
        const std::vector<std::byte> rgba_encoded = ow::gfx::encodeKtx2(rgba);
        check(getU32(rgba_encoded, 12U) == 97U && getU32(rgba_encoded, 16U) == 2U,
              "RGBA16F 的 vkFormat/typeSize");
    }

    // 3. 畸形文件拒绝
    {
        const Ktx2Image image = makeImage(TextureFormat::Bc7Unorm, 8, 8, 3);
        const std::vector<std::byte> good = ow::gfx::encodeKtx2(image);
        const std::uint32_t dfd_offset = getU32(good, 48U);

        const auto rejected = [&good](std::vector<std::byte> data) {
            return !ow::gfx::decodeKtx2(data).has_value();
        };

        check(!ow::gfx::decodeKtx2(std::span<const std::byte>{}).has_value(), "空文件拒绝");
        for (const std::size_t length : {std::size_t{40}, std::size_t{79}, good.size() - 1U}) {
            const std::vector<std::byte> truncated(good.begin(),
                                                   good.begin() + static_cast<std::ptrdiff_t>(length));
            check(rejected(truncated), "截断文件拒绝");
        }

        {
            std::vector<std::byte> bad = good;
            bad[0] = std::byte{0x00};
            check(rejected(bad), "错标识符拒绝");
        }
        {
            std::vector<std::byte> bad = good;
            putU32(bad, 12U, 0U);
            check(rejected(bad), "未知 vkFormat 拒绝");
        }
        {
            std::vector<std::byte> bad = good;
            putU32(bad, 16U, 2U);
            check(rejected(bad), "typeSize 不匹配拒绝");
        }
        {
            std::vector<std::byte> bad = good;
            putU32(bad, 20U, 0U);
            check(rejected(bad), "零宽度拒绝");
        }
        {
            std::vector<std::byte> bad = good;
            putU32(bad, 20U, 20000U);
            check(rejected(bad), "超尺寸上限拒绝");
        }
        for (const std::uint32_t face_count : {0U, 2U, 3U, 5U, 7U}) {
            std::vector<std::byte> bad = good;
            putU32(bad, 36U, face_count);
            check(rejected(bad), "非 1/6 faceCount 拒绝");
        }
        {
            // cube 面必须正方形：构造 4x2 cube 应被拒绝
            ow::gfx::Ktx2Image bad_cube;
            bad_cube.format_ = TextureFormat::Rgba8Unorm;
            bad_cube.width_ = 4;
            bad_cube.height_ = 2;
            bad_cube.cube_ = true;
            ow::gfx::Ktx2Level bad_level;
            bad_level.width_ = 4;
            bad_level.height_ = 2;
            bad_level.data_.resize(4U * 2U * 4U * 6U);
            bad_cube.levels_.push_back(std::move(bad_level));
            bool threw = false;
            try {
                (void)ow::gfx::encodeKtx2(bad_cube);
            } catch (const std::invalid_argument&) {
                threw = true;
            }
            check(threw, "非正方形 cube 编码拒绝");
        }
        {
            std::vector<std::byte> bad = good;
            putU32(bad, 44U, 1U);
            check(rejected(bad), "超压缩拒绝");
        }
        {
            std::vector<std::byte> bad = good;
            putU32(bad, 40U, 0U);
            check(rejected(bad), "零 mip 拒绝");
        }
        {
            std::vector<std::byte> bad = good;
            putU32(bad, 40U, 33U);
            check(rejected(bad), "超 32 级拒绝");
        }
        {
            // 8x8 完整链 4 级；改成 5 级应被链长校验拒绝
            std::vector<std::byte> bad = good;
            putU32(bad, 40U, 5U);
            check(rejected(bad), "levelCount 超过完整 mip 链拒绝");
        }
        {
            std::vector<std::byte> bad = good;
            putU32(bad, 48U, 0U);
            check(rejected(bad), "DFD 偏移越界拒绝");
        }
        {
            std::vector<std::byte> bad = good;
            putU32(bad, 52U, 10U);
            check(rejected(bad), "DFD 长度过小拒绝");
        }
        {
            std::vector<std::byte> bad = good;
            bad[dfd_offset + 12U] = std::byte{99};
            check(rejected(bad), "DFD colorModel 不匹配拒绝");
        }
        {
            std::vector<std::byte> bad = good;
            bad[dfd_offset + 14U] = std::byte{2};
            check(rejected(bad), "DFD transfer 不匹配拒绝");
        }
        {
            std::vector<std::byte> bad = good;
            bad[dfd_offset + 20U] = std::byte{8};
            check(rejected(bad), "DFD bytesPlane 不匹配拒绝");
        }
        {
            std::vector<std::byte> bad = good;
            putU32(bad, 64U, 1U);
            check(rejected(bad), "SGD 非零拒绝");
        }
        {
            std::vector<std::byte> bad = good;
            putU64(bad, 80U, static_cast<std::uint64_t>(good.size() - 4U));
            check(rejected(bad), "KVD 越界拒绝");
        }
        {
            std::vector<std::byte> bad = good;
            putU32(bad, 56U, 100U);
            check(rejected(bad), "KVD offset 非零但长度为 0 拒绝");
        }
        {
            std::vector<std::byte> bad = good;
            putU32(bad, 48U, 80U);
            check(rejected(bad), "DFD 与 level 索引区重叠拒绝");
        }
        {
            // uint64 回绕：byte_offset + byte_length 溢出为 0，必须仍未通过校验
            std::vector<std::byte> bad = good;
            putU64(bad, 80U, std::numeric_limits<std::uint64_t>::max() - 63U);
            putU64(bad, 88U, 64U);
            check(rejected(bad), "level 偏移 uint64 回绕拒绝");
        }
        {
            std::vector<std::byte> bad = good;
            putU64(bad, 80U, 0U);
            check(rejected(bad), "level 偏移指向头部拒绝");
        }
        {
            std::vector<std::byte> bad = good;
            const std::uint64_t offset = static_cast<std::uint64_t>(
                std::to_integer<std::uint32_t>(good[80U]) |
                (std::to_integer<std::uint32_t>(good[81U]) << 8U));
            putU64(bad, 88U, offset + 1U);
            check(rejected(bad), "level 偏移与长度不符拒绝");
        }
        {
            std::vector<std::byte> bad = good;
            putU64(bad, 88U, static_cast<std::uint64_t>(good.size()));
            check(rejected(bad), "level 长度越界拒绝");
        }
    }

    // 4. 编码参数校验
    {
        const auto expectThrow = [](const Ktx2Image& image, const char* what) {
            bool threw = false;
            try {
                (void)ow::gfx::encodeKtx2(image);
            } catch (const std::invalid_argument&) {
                threw = true;
            }
            check(threw, what);
        };

        Ktx2Image empty;
        empty.width_ = 4;
        empty.height_ = 4;
        expectThrow(empty, "空 mip 链拒绝");

        Ktx2Image zero;
        zero.format_ = TextureFormat::Bc7Unorm;
        zero.width_ = 0;
        zero.height_ = 4;
        zero.levels_.push_back({0, 4, 1, std::vector<std::byte>(16)});
        expectThrow(zero, "零尺寸拒绝");

        Ktx2Image unsupported = makeImage(TextureFormat::Bc7Unorm, 4, 4, 1);
        unsupported.format_ = TextureFormat::Bgra8Srgb;
        expectThrow(unsupported, "不支持的格式拒绝");

        Ktx2Image short_data = makeImage(TextureFormat::Bc7Unorm, 4, 4, 1);
        short_data.levels_[0].data_.pop_back();
        expectThrow(short_data, "数据长度不符拒绝");

        Ktx2Image broken_chain = makeImage(TextureFormat::Bc7Unorm, 8, 8, 3);
        broken_chain.levels_[1].width_ = 3;
        expectThrow(broken_chain, "级别尺寸不连续拒绝");

        Ktx2Image too_many = makeImage(TextureFormat::Bc7Unorm, 4, 4, 1);
        too_many.levels_.resize(33, too_many.levels_[0]);
        expectThrow(too_many, "超过 32 级拒绝");

        Ktx2Image over_chain = makeImage(TextureFormat::Bc7Unorm, 8, 8, 5);
        expectThrow(over_chain, "超过完整 mip 链拒绝");
    }

    if (g_failures == 0) {
        std::printf("[OK] KTX2：三格式往返/mip 链/布局/畸形拒绝\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项失败\n", g_failures);
    return 1;
}
