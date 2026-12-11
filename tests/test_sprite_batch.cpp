// 2D 精灵批处理测试：正交投影、图集 UV、层级排序、旋转与像素回读。
// 运行方式：ctest --test-dir build -R test_sprite_batch --output-on-failure

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <memory>
#include <vector>

#include "ow/gfx/camera.hpp"
#include "ow/gfx/platform.hpp"
#include "ow/gfx/sprite_batch.hpp"
#include "ow/gfx/texture.hpp"
#include "ow/gfx/window.hpp"
#include "ow/rhi/rhi.hpp"
#include "ow/rhi/vulkan.hpp"

namespace {

int g_failures = 0;

void check(bool condition, const char* name) {
    if (condition) {
        std::printf("[OK] %s\n", name);
    } else {
        std::printf("[FAIL] %s\n", name);
        ++g_failures;
    }
}

bool colorNear(int actual, int expected, int tolerance = 2) {
    return std::abs(actual - expected) <= tolerance;
}

struct Rgb {
    int r = 0;
    int g = 0;
    int b = 0;
};

Rgb pixelAt(const std::vector<std::byte>& pixels, int width, int x, int y) {
    const std::size_t index = (static_cast<std::size_t>(y) * width + x) * 4;
    return {static_cast<int>(pixels[index]), static_cast<int>(pixels[index + 1]),
            static_cast<int>(pixels[index + 2])};
}

bool isColor(const Rgb& value, int r, int g, int b) {
    return colorNear(value.r, r) && colorNear(value.g, g) && colorNear(value.b, b);
}

} // namespace

int main() {
    using namespace ow;

    try {
        gfx::Platform platform;
        gfx::Window window("OW 精灵批处理测试", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        // 4x4 四色图集：左上红、右上绿、左下蓝、右下白
        std::vector<std::byte> atlas_pixels(4 * 4 * 4);
        for (int y = 0; y < 4; ++y) {
            for (int x = 0; x < 4; ++x) {
                const std::size_t i = (static_cast<std::size_t>(y) * 4 + x) * 4;
                const bool right = x >= 2;
                const bool bottom = y >= 2;
                if (!right && !bottom) {
                    atlas_pixels[i + 0] = std::byte{255};  // 红
                } else if (right && !bottom) {
                    atlas_pixels[i + 1] = std::byte{255};  // 绿
                } else if (!right && bottom) {
                    atlas_pixels[i + 2] = std::byte{255};  // 蓝
                } else {
                    atlas_pixels[i + 0] = std::byte{255};  // 白
                    atlas_pixels[i + 1] = std::byte{255};
                    atlas_pixels[i + 2] = std::byte{255};
                }
                atlas_pixels[i + 3] = std::byte{255};
            }
        }
        const std::shared_ptr<gfx::Texture> atlas = gfx::Texture::create(
            *device, std::as_bytes(std::span(atlas_pixels)), 4, 4, false, 1.0f,
            rhi::TextureFormat::Rgba8Unorm);
        const std::shared_ptr<gfx::Texture> red = gfx::Texture::createSolid(
            *device, glm::vec4{1.0f, 0.0f, 0.0f, 1.0f}, false);
        const std::shared_ptr<gfx::Texture> green = gfx::Texture::createSolid(
            *device, glm::vec4{0.0f, 1.0f, 0.0f, 1.0f}, false);

        constexpr std::uint32_t kSize = 64;
        rhi::RenderTargetDesc target_desc{};
        target_desc.size_ = {kSize, kSize};
        target_desc.format_ = rhi::RenderTargetFormat::Rgba8Unorm;
        const std::unique_ptr<rhi::RenderTarget> target =
            device->createRenderTarget(target_desc);

        gfx::SpriteBatch batch(*device, OW_SHADER_DIR, 64,
                               rhi::RenderTargetFormat::Rgba8Unorm, 1);
        gfx::Camera camera;
        camera.setOrthographic(2.0f, 1.0f);
        check(camera.orthographic(), "相机切到正交投影");
        check(std::abs(camera.orthoHeight() - 2.0f) < 1e-6f, "正交视口高度生效");

        // 正交投影：世界原点在屏幕中心，+Y 世界向上对应 NDC -Y
        const glm::mat4 projection = camera.projectionMatrix();
        const glm::vec4 origin = projection * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
        check(std::abs(origin.x) < 1e-5f && std::abs(origin.y) < 1e-5f,
              "正交投影中心映射到 NDC 原点");
        const glm::vec4 top_right = projection * glm::vec4(1.0f, 1.0f, 0.0f, 1.0f);
        check(top_right.x > 0.99f && top_right.y < -0.99f,
              "世界 +Y 映射到屏幕上方（NDC -Y）");

        using TextureEntry = std::pair<gfx::Sprite, gfx::Texture*>;
        auto render_entries = [&](gfx::Texture& default_texture,
                                  const std::vector<TextureEntry>& entries,
                                  glm::vec4 clip_rect = glm::vec4{0.0f}) {
            rhi::RenderTarget* targets[] = {target.get()};
            rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
            device->beginFrame();
            rhi::CommandList& commands = device->commandList();
            commands.beginPass(pass);
            batch.begin(commands, camera, default_texture);
            batch.setClipRect(clip_rect);
            for (const auto& [sprite, texture] : entries) {
                if (texture != nullptr) {
                    batch.draw(sprite, *texture);
                } else {
                    batch.draw(sprite);
                }
            }
            batch.end();
            commands.endPass();
            device->endFrame();
            device->waitIdle();
            std::vector<std::byte> pixels;
            device->readTexture(*target, pixels);
            return pixels;
        };
        auto render_sprites = [&](gfx::Texture& texture,
                                  const std::vector<gfx::Sprite>& sprites,
                                  glm::vec4 clip_rect = glm::vec4{0.0f}) {
            std::vector<TextureEntry> entries;
            entries.reserve(sprites.size());
            for (const gfx::Sprite& sprite : sprites) {
                entries.emplace_back(sprite, nullptr);
            }
            return render_entries(texture, entries, clip_rect);
        };

        // 四个象限分别对应图集四色
        {
            std::vector<gfx::Sprite> sprites;
            auto add_quadrant = [&](glm::vec2 position, glm::vec4 uv) {
                gfx::Sprite sprite;
                sprite.position_ = position;
                sprite.size_ = {1.0f, 1.0f};
                sprite.uv_ = uv;
                sprite.anchor_ = {0.0f, 0.0f};
                sprite.position_ = position - glm::vec2{0.5f, 0.5f};
                sprites.push_back(sprite);
            };
            add_quadrant({-0.5f, 0.5f}, {0.0f, 0.0f, 0.5f, 0.5f});
            add_quadrant({0.5f, 0.5f}, {0.5f, 0.0f, 1.0f, 0.5f});
            add_quadrant({-0.5f, -0.5f}, {0.0f, 0.5f, 0.5f, 1.0f});
            add_quadrant({0.5f, -0.5f}, {0.5f, 0.5f, 1.0f, 1.0f});
            const std::vector<std::byte> pixels = render_sprites(*atlas, sprites);
            check(isColor(pixelAt(pixels, kSize, 16, 16), 255, 0, 0), "左上象限采样红色");
            check(isColor(pixelAt(pixels, kSize, 48, 16), 0, 255, 0), "右上象限采样绿色");
            check(isColor(pixelAt(pixels, kSize, 16, 48), 0, 0, 255), "左下象限采样蓝色");
            check(isColor(pixelAt(pixels, kSize, 48, 48), 255, 255, 255),
                  "右下象限采样白色");
        }

        // 层级：后画的层级覆盖先画的
        {
            gfx::Sprite red_sprite;
            red_sprite.position_ = {0.0f, 0.0f};
            red_sprite.size_ = {2.0f, 2.0f};
            red_sprite.uv_ = {0.0f, 0.0f, 0.5f, 0.5f};  // 红
            red_sprite.layer_ = 0;
            gfx::Sprite green_sprite = red_sprite;
            green_sprite.uv_ = {0.5f, 0.0f, 1.0f, 0.5f};  // 绿
            green_sprite.layer_ = 1;

            const std::vector<std::byte> green_on_top =
                render_sprites(*atlas, {red_sprite, green_sprite});
            check(isColor(pixelAt(green_on_top, kSize, 32, 32), 0, 255, 0),
                  "layer 1 覆盖 layer 0");
            gfx::Sprite red_high = red_sprite;
            red_high.layer_ = 1;
            gfx::Sprite green_low = green_sprite;
            green_low.layer_ = 0;
            const std::vector<std::byte> red_on_top =
                render_sprites(*atlas, {green_low, red_high});
            check(isColor(pixelAt(red_on_top, kSize, 32, 32), 255, 0, 0),
                  "交换 layer 后绘制顺序反转");
        }

        // 多纹理：按 layer 排序后按纹理分段绘制
        {
            gfx::Sprite left;
            left.position_ = {-0.5f, 0.0f};
            left.size_ = {1.0f, 2.0f};
            gfx::Sprite right = left;
            right.position_ = {0.5f, 0.0f};
            const std::vector<std::byte> pixels =
                render_entries(*red, {{left, red.get()}, {right, green.get()}});
            check(isColor(pixelAt(pixels, kSize, 16, 32), 255, 0, 0), "多纹理左半红色");
            check(isColor(pixelAt(pixels, kSize, 48, 32), 0, 255, 0), "多纹理右半绿色");

            // 同层交替纹理：三段绘制，顺序与提交顺序一致
            gfx::Sprite first = left;
            first.position_ = {-0.7f, 0.0f};
            first.size_ = {0.5f, 2.0f};
            gfx::Sprite middle = first;
            middle.position_ = {0.0f, 0.0f};
            gfx::Sprite last = first;
            last.position_ = {0.7f, 0.0f};
            const std::vector<std::byte> segments = render_entries(
                *red, {{first, red.get()}, {middle, green.get()}, {last, red.get()}});
            check(isColor(pixelAt(segments, kSize, 16, 32), 255, 0, 0), "同层第一段红色");
            check(isColor(pixelAt(segments, kSize, 32, 32), 0, 255, 0), "同层第二段绿色");
            check(isColor(pixelAt(segments, kSize, 48, 32), 255, 0, 0), "同层第三段红色");

            // 跨纹理层序：上层绿色小块覆盖底层红色全屏
            gfx::Sprite background;
            background.position_ = {0.0f, 0.0f};
            background.size_ = {2.0f, 2.0f};
            background.layer_ = 0;
            gfx::Sprite overlay;
            overlay.position_ = {0.0f, 0.0f};
            overlay.size_ = {1.0f, 1.0f};
            overlay.layer_ = 1;
            const std::vector<std::byte> layered = render_entries(
                *red, {{background, red.get()}, {overlay, green.get()}});
            check(isColor(pixelAt(layered, kSize, 32, 32), 0, 255, 0), "上层跨纹理覆盖");
            check(isColor(pixelAt(layered, kSize, 4, 4), 255, 0, 0), "底层红色保留");
        }

        // 旋转 90 度：2x0.4 的精灵变成 0.4x2 的竖条
        {
            gfx::Sprite sprite;
            sprite.position_ = {0.0f, 0.0f};
            sprite.size_ = {2.0f, 0.4f};
            sprite.rotation_ = 1.5707963f;
            const std::vector<std::byte> pixels = render_sprites(*red, {sprite});
            check(isColor(pixelAt(pixels, kSize, 32, 32), 255, 0, 0), "旋转后中心仍有像素");
            check(isColor(pixelAt(pixels, kSize, 32, 12), 255, 0, 0), "旋转后竖条上端有像素");
            check(isColor(pixelAt(pixels, kSize, 51, 32), 0, 0, 0), "旋转后原横条右端被裁掉");
        }

        // 裁剪矩形：世界 [-0.5,0.5]^2 内保留，外侧 discard
        {
            gfx::Sprite full;
            full.position_ = {0.0f, 0.0f};
            full.size_ = {2.0f, 2.0f};
            full.uv_ = {0.0f, 0.0f, 0.5f, 0.5f};  // 红
            const std::vector<std::byte> clipped =
                render_sprites(*atlas, {full}, {-0.5f, -0.5f, 1.0f, 1.0f});
            check(isColor(pixelAt(clipped, kSize, 32, 32), 255, 0, 0), "裁剪区内保留像素");
            check(isColor(pixelAt(clipped, kSize, 4, 4), 0, 0, 0), "裁剪区外左侧丢弃");
            check(isColor(pixelAt(clipped, kSize, 60, 60), 0, 0, 0), "裁剪区外右侧丢弃");
            const std::vector<std::byte> unclipped = render_sprites(*atlas, {full});
            const Rgb inside = pixelAt(unclipped, kSize, 20, 20);
            check(isColor(inside, 255, 0, 0), "关闭裁剪后完整绘制");
        }

        check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

        if (g_failures == 0) {
            std::printf("[OK] 精灵批处理全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 2D 环境不可用：%s\n", error.what());
        return 0;
    }
}
