// 字体：TTF/TTC 字形烘焙到单张图集，提供字形度量、UTF-8 测量与换行。
// 职责：把系统字体或资产字体转成引擎可绘制的位图字形表。
// 设计：
//   - 构造时一次性烘焙 ASCII 32..126 与 extra_utf8 中的字符，运行期零分配查询
//   - 图集为 Rgba8Unorm：RGB 恒为白色，A 通道存字形覆盖度，绘制时乘顶点色
//   - 文本排版以左上角为原点、+Y 向上（与 Camera::setOrthographic 一致），
//     glyph 度量按屏幕坐标（y 向下）存储，绘制时翻转
// 依赖：stb_truetype（vendored）、gfx::Texture。
// 线程安全：构造限主线程；查询只读。

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>

#include <glm/glm.hpp>

#include "ow/rhi/rhi.hpp"

namespace ow::gfx {

class Texture;
class SpriteBatch;

// 单个字形：图集 UV、像素尺寸、相对基线的偏移（y 向下）与前进量
struct Glyph {
    glm::vec4 uv_{0.0f};    // u0/v0/u1/v1
    glm::vec2 size_{0.0f};  // 像素尺寸
    glm::vec2 offset_{0.0f};  // 相对笔位置（基线）的左上角偏移，y 向下
    float advance_ = 0.0f;
};

class Font {
public:
    // path 支持 .ttf/.ttc；ttc 取 index 指定的字体。
    // pixel_height 为字形栅格高度；图集放不下时抛异常。
    Font(rhi::Device& device, std::string_view path, float pixel_height,
         std::uint32_t atlas_size = 1024, std::string_view extra_utf8 = {},
         int ttc_index = 0);
    ~Font();
    Font(const Font&) = delete;
    Font& operator=(const Font&) = delete;
    Font(Font&&) = delete;
    Font& operator=(Font&&) = delete;

    [[nodiscard]] const Glyph* glyph(char32_t codepoint) const noexcept;
    [[nodiscard]] Texture& atlas() noexcept;

    // 排版尺寸：单行宽度与行数 * lineHeight。wrap_width > 0 时逐字符换行
    // （在空格后优先断行，见实现）。
    [[nodiscard]] glm::vec2 measure(std::string_view utf8, float wrap_width = 0.0f) const;

    [[nodiscard]] float pixelHeight() const noexcept { return pixel_height_; }
    [[nodiscard]] float ascent() const noexcept { return ascent_; }
    [[nodiscard]] float lineHeight() const noexcept { return line_height_; }
    [[nodiscard]] std::size_t glyphCount() const noexcept { return glyphs_.size(); }

private:
    std::unordered_map<char32_t, Glyph> glyphs_;
    std::shared_ptr<Texture> atlas_;
    float pixel_height_ = 0.0f;
    float ascent_ = 0.0f;
    float line_height_ = 0.0f;
};

// 在已 begin 的 SpriteBatch 批次里绘制 UTF-8 文本（自动使用字体图集纹理）。
// position 为文本左上角（世界坐标，+Y 向上）；支持 \n 与 wrap_width 换行。
// 返回实际排版尺寸（宽、高）。
[[nodiscard]] glm::vec2 drawText(SpriteBatch& batch, Font& font,
                                 std::string_view text, const glm::vec2& position,
                                 const glm::vec4& color = glm::vec4(1.0f),
                                 float wrap_width = 0.0f, float scale = 1.0f);

// 简单 UTF-8 解码：非法序列返回 U+FFFD；字符串结束时 out 不改变
bool decodeUtf8(std::string_view text, std::size_t& offset, char32_t& out);

} // namespace ow::gfx
