// 字体与文本绘制实现。

#include "ow/gfx/font.hpp"

#include "ow/gfx/sprite_batch.hpp"
#include "ow/gfx/texture.hpp"

#include <algorithm>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

// 单 TU 生成 stb_truetype 实现
#define STB_TRUETYPE_IMPLEMENTATION
#include <stb_truetype.h>

namespace ow::gfx {
namespace {

std::vector<unsigned char> readFileBytes(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input.is_open()) {
        throw std::runtime_error("无法打开字体文件：" + path);
    }
    return std::vector<unsigned char>((std::istreambuf_iterator<char>(input)),
                                      std::istreambuf_iterator<char>());
}

std::vector<char32_t> decodeAll(std::string_view text) {
    std::vector<char32_t> result;
    std::size_t offset = 0;
    char32_t codepoint = 0;
    while (decodeUtf8(text, offset, codepoint)) {
        result.push_back(codepoint);
    }
    return result;
}

} // namespace

bool decodeUtf8(std::string_view text, std::size_t& offset, char32_t& out) {
    if (offset >= text.size()) {
        return false;
    }
    const auto byte = [&](std::size_t index) {
        return static_cast<unsigned char>(text[index]);
    };
    const unsigned char first = byte(offset);
    if (first < 0x80U) {
        out = first;
        ++offset;
        return true;
    }
    std::size_t length = 0;
    char32_t value = 0;
    if ((first & 0xE0U) == 0xC0U) {
        length = 2;
        value = first & 0x1FU;
    } else if ((first & 0xF0U) == 0xE0U) {
        length = 3;
        value = first & 0x0FU;
    } else if ((first & 0xF8U) == 0xF0U) {
        length = 4;
        value = first & 0x07U;
    } else {
        out = 0xFFFDU;
        ++offset;
        return true;
    }
    if (offset + length > text.size()) {
        out = 0xFFFDU;
        ++offset;
        return true;
    }
    for (std::size_t i = 1; i < length; ++i) {
        const unsigned char next = byte(offset + i);
        if ((next & 0xC0U) != 0x80U) {
            out = 0xFFFDU;
            ++offset;
            return true;
        }
        value = (value << 6U) | (next & 0x3FU);
    }
    out = value;
    offset += length;
    return true;
}

Font::Font(rhi::Device& device, std::string_view path, float pixel_height,
           std::uint32_t atlas_size, std::string_view extra_utf8, int ttc_index) {
    if (pixel_height <= 0.0f || atlas_size == 0) {
        throw std::invalid_argument("字体像素高度与图集尺寸必须大于 0");
    }
    const std::vector<unsigned char> font_data = readFileBytes(std::string(path));
    if (font_data.empty()) {
        throw std::runtime_error("字体文件为空：" + std::string(path));
    }
    const int offset = stbtt_GetFontOffsetForIndex(font_data.data(), ttc_index);
    if (offset < 0) {
        throw std::runtime_error("字体集合中不存在指定索引：" + std::string(path) +
                                 "（" + std::to_string(ttc_index) + "）");
    }
    stbtt_fontinfo info{};
    if (stbtt_InitFont(&info, font_data.data(), offset) == 0) {
        throw std::runtime_error("字体解析失败：" + std::string(path));
    }

    // 待烘焙字符：ASCII 可打印字符 + extra_utf8
    std::vector<char32_t> codepoints;
    for (char32_t codepoint = 32; codepoint <= 126; ++codepoint) {
        codepoints.push_back(codepoint);
    }
    for (const char32_t codepoint : decodeAll(extra_utf8)) {
        if (std::find(codepoints.begin(), codepoints.end(), codepoint) ==
            codepoints.end()) {
            codepoints.push_back(codepoint);
        }
    }

    // 每个字符一个 pack range；ASCII 段用一个连续 range 减少 range 数量
    const std::size_t extra_count = codepoints.size() - 95;
    std::vector<stbtt_packedchar> packed(codepoints.size());
    std::vector<stbtt_pack_range> ranges;
    ranges.reserve(1 + extra_count);
    stbtt_pack_range ascii_range{};
    ascii_range.font_size = pixel_height;
    ascii_range.first_unicode_codepoint_in_range = 32;
    ascii_range.array_of_unicode_codepoints = nullptr;
    ascii_range.num_chars = 95;
    ascii_range.chardata_for_range = packed.data();
    ascii_range.h_oversample = 1;
    ascii_range.v_oversample = 1;
    ranges.push_back(ascii_range);
    for (std::size_t i = 0; i < extra_count; ++i) {
        stbtt_pack_range range{};
        range.font_size = pixel_height;
        range.first_unicode_codepoint_in_range = static_cast<int>(codepoints[95 + i]);
        range.array_of_unicode_codepoints = nullptr;
        range.num_chars = 1;
        range.chardata_for_range = packed.data() + 95 + i;
        range.h_oversample = 1;
        range.v_oversample = 1;
        ranges.push_back(range);
    }

    std::vector<unsigned char> bitmap(static_cast<std::size_t>(atlas_size) * atlas_size,
                                      0);
    stbtt_pack_context pack{};
    if (stbtt_PackBegin(&pack, bitmap.data(), static_cast<int>(atlas_size),
                        static_cast<int>(atlas_size), 0, 1, nullptr) == 0) {
        throw std::runtime_error("字体图集打包初始化失败");
    }
    // PackFontRanges 的第三参数是字体索引（TTC 序号），不是字节偏移
    const int packed_ok = stbtt_PackFontRanges(&pack, font_data.data(), ttc_index,
                                               ranges.data(),
                                               static_cast<int>(ranges.size()));
    stbtt_PackEnd(&pack);
    if (packed_ok == 0) {
        throw std::runtime_error("字体图集放不下全部字形，请增大 atlas_size 或减小像素高度");
    }

    int ascent = 0;
    int descent = 0;
    int line_gap = 0;
    stbtt_GetFontVMetrics(&info, &ascent, &descent, &line_gap);
    const float scale = stbtt_ScaleForPixelHeight(&info, pixel_height);
    pixel_height_ = pixel_height;
    ascent_ = static_cast<float>(ascent) * scale;
    line_height_ =
        static_cast<float>(ascent - descent + line_gap) * scale;

    // 图集：RGB 白色，A 为覆盖度；非 sRGB（遮罩数据）
    std::vector<std::byte> rgba(static_cast<std::size_t>(atlas_size) * atlas_size * 4);
    for (std::size_t i = 0; i < bitmap.size(); ++i) {
        rgba[i * 4 + 0] = std::byte{255};
        rgba[i * 4 + 1] = std::byte{255};
        rgba[i * 4 + 2] = std::byte{255};
        rgba[i * 4 + 3] = static_cast<std::byte>(bitmap[i]);
    }
    atlas_ = Texture::create(device, std::span<const std::byte>(rgba), atlas_size,
                             atlas_size, /*srgb=*/false);

    const float atlas_extent = static_cast<float>(atlas_size);
    for (std::size_t i = 0; i < codepoints.size(); ++i) {
        const stbtt_packedchar& glyph = packed[i];
        Glyph result;
        result.uv_ = glm::vec4(static_cast<float>(glyph.x0) / atlas_extent,
                               static_cast<float>(glyph.y0) / atlas_extent,
                               static_cast<float>(glyph.x1) / atlas_extent,
                               static_cast<float>(glyph.y1) / atlas_extent);
        result.size_ = glm::vec2(static_cast<float>(glyph.x1 - glyph.x0),
                                 static_cast<float>(glyph.y1 - glyph.y0));
        result.offset_ = glm::vec2(glyph.xoff, glyph.yoff);
        result.advance_ = glyph.xadvance;
        glyphs_.emplace(codepoints[i], result);
    }
}

Font::~Font() = default;

const Glyph* Font::glyph(char32_t codepoint) const noexcept {
    const auto it = glyphs_.find(codepoint);
    return it != glyphs_.end() ? &it->second : nullptr;
}

Texture& Font::atlas() noexcept {
    return *atlas_;
}

glm::vec2 Font::measure(std::string_view utf8, float wrap_width) const {
    float line_width = 0.0f;
    float widest = 0.0f;
    float height = line_height_;
    std::size_t offset = 0;
    char32_t codepoint = 0;
    while (decodeUtf8(utf8, offset, codepoint)) {
        if (codepoint == '\n') {
            widest = std::max(widest, line_width);
            line_width = 0.0f;
            height += line_height_;
            continue;
        }
        const Glyph* glyph_info = glyph(codepoint);
        const float advance = glyph_info != nullptr ? glyph_info->advance_
                                                    : pixel_height_ * 0.5f;
        // 逐字符换行：下一字符会超出宽度时折行（不拆分单词）
        if (wrap_width > 0.0f && line_width + advance > wrap_width && line_width > 0.0f) {
            widest = std::max(widest, line_width);
            line_width = 0.0f;
            height += line_height_;
        }
        line_width += advance;
    }
    widest = std::max(widest, line_width);
    return glm::vec2(widest, height);
}

glm::vec2 drawText(SpriteBatch& batch, Font& font, std::string_view text,
                   const glm::vec2& position, const glm::vec4& color, float wrap_width,
                   float scale) {
    const float line_height = font.lineHeight() * scale;
    const float ascent = font.ascent() * scale;
    glm::vec2 pen{position.x, position.y - ascent};  // 首行基线
    float line_width = 0.0f;
    float widest = 0.0f;
    int lines = 1;
    std::size_t offset = 0;
    char32_t codepoint = 0;
    while (decodeUtf8(text, offset, codepoint)) {
        if (codepoint == '\n') {
            widest = std::max(widest, line_width);
            pen.x = position.x;
            pen.y -= line_height;
            line_width = 0.0f;
            ++lines;
            continue;
        }
        const Glyph* glyph_info = font.glyph(codepoint);
        const float advance =
            glyph_info != nullptr ? glyph_info->advance_ * scale : font.pixelHeight() * 0.5f * scale;
        if (wrap_width > 0.0f && line_width + advance > wrap_width && line_width > 0.0f) {
            widest = std::max(widest, line_width);
            pen.x = position.x;
            pen.y -= line_height;
            line_width = 0.0f;
            ++lines;
        }
        if (glyph_info != nullptr) {
            // 屏幕坐标（y 向下）的左上角偏移转世界坐标（y 向上）的中心点
            const glm::vec2 size = glyph_info->size_ * scale;
            const glm::vec2 offset = glyph_info->offset_ * scale;
            Sprite sprite;
            sprite.position_ =
                glm::vec2(pen.x + offset.x + size.x * 0.5f,
                          pen.y - offset.y - size.y * 0.5f);
            sprite.size_ = size;
            sprite.anchor_ = glm::vec2(0.5f);
            sprite.color_ = color;
            // 精灵 UV 约定：uv.xy = 精灵左下角，uv.zw = 右上角；stb 字形的
            // uv 是(y 向下)左上/右下，这里交换 v 让文字正立
            sprite.uv_ = glm::vec4(glyph_info->uv_.x, glyph_info->uv_.w,
                                   glyph_info->uv_.z, glyph_info->uv_.y);
            batch.draw(sprite, font.atlas());
        }
        pen.x += advance;
        line_width += advance;
    }
    widest = std::max(widest, line_width);
    return glm::vec2(widest, static_cast<float>(lines) * line_height);
}

} // namespace ow::gfx
