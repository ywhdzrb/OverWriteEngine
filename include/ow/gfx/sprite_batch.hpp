// 2D 精灵批处理：图集 UV、锚点、旋转、层级排序，一次实例化绘制。
// 依赖：RHI 图形管线（实例缓冲 + set1 采样纹理）、gfx::Texture、Camera 正交投影。
// 生命周期：SpriteBatch 须先于 Device 销毁；begin/end 只在当前帧录制期间调用。

#pragma once

#include <ow/gfx/camera.hpp>
#include <ow/rhi/rhi.hpp>

#include <glm/glm.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace ow::gfx {

class Texture;

// 单个精灵：位置/尺寸用世界单位，锚点取 0..1，UV 为图集子矩形
struct Sprite {
    glm::vec2 position_{0.0f};
    glm::vec2 size_{1.0f};
    glm::vec2 anchor_{0.5f};
    float rotation_ = 0.0f;  // 弧度，逆时针
    int layer_ = 0;          // 小的先画，大的覆盖在上面
    glm::vec4 color_{1.0f};
    glm::vec4 uv_{0.0f, 0.0f, 1.0f, 1.0f};  // u0/v0/u1/v1
};

class SpriteBatch {
public:
    // shader_dir 指向 sprite.vert.spv / sprite.frag.spv 所在目录。
    // color_format 为空时跟随交换链；离屏测试必须显式指定与附件一致的格式。
    SpriteBatch(rhi::Device& device, std::string_view shader_dir,
                std::uint32_t max_sprites = 4096,
                std::optional<rhi::RenderTargetFormat> color_format = std::nullopt,
                std::uint32_t sample_count = 0);
    ~SpriteBatch();

    SpriteBatch(const SpriteBatch&) = delete;
    SpriteBatch& operator=(const SpriteBatch&) = delete;

    // 开始一批：清空待绘制列表，记录投影与默认图集纹理
    void begin(rhi::CommandList& commands, const Camera& camera, Texture& texture);
    // 世界坐标裁剪矩形：x/y 为左下角，z/w 为宽高；宽或高 <= 0 表示关闭。
    // 每批一个裁剪区，嵌套裁剪通过多次 begin/end 实现。
    void setClipRect(const glm::vec4& rect) noexcept;
    [[nodiscard]] const glm::vec4& clipRect() const noexcept { return clip_rect_; }
    // 加入一个精灵，使用 begin 时的默认纹理
    void draw(const Sprite& sprite);
    // 加入一个精灵并覆盖纹理；按 layer 排序后，相邻同纹理精灵合批，
    // 纹理切换会拆成多次实例化绘制（保持层序）
    void draw(const Sprite& sprite, Texture& texture);
    // 排序、上传实例并提交一次实例化绘制
    void end();

    [[nodiscard]] std::uint32_t spriteCount() const noexcept;
    [[nodiscard]] std::uint32_t capacity() const noexcept { return max_sprites_; }

private:
    struct Instance {
        glm::vec2 position_;
        glm::vec2 size_;
        glm::vec2 anchor_;
        float rotation_;
        float padding_ = 0.0f;
        glm::vec4 color_;
        glm::vec4 uv_;
    };
    static_assert(sizeof(Instance) == 64, "精灵实例布局必须与着色器一致");

    struct Entry {
        Sprite sprite_;
        Texture* texture_ = nullptr;
    };

    rhi::Device& device_;
    std::unique_ptr<rhi::Pipeline> pipeline_;
    std::unique_ptr<rhi::Buffer> vertex_buffer_;
    std::unique_ptr<rhi::Buffer> index_buffer_;
    std::unique_ptr<rhi::Buffer> instance_buffer_;
    std::vector<Entry> entries_;
    std::vector<Instance> instances_;
    rhi::CommandList* commands_ = nullptr;
    Texture* default_texture_ = nullptr;
    glm::mat4 projection_{1.0f};
    glm::vec4 clip_rect_{0.0f};
    std::uint32_t max_sprites_ = 0;
    bool active_ = false;
};

} // namespace ow::gfx
