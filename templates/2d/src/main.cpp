// 2D 模板：正交相机 + SpriteBatch，程序生成图集，旋转/锚点/层级与半透明叠加。
// 运行：2d [--frames N] [--no-validation]
//   --frames N  渲染 N 帧后退出（0 = 一直运行）
// 退出码：验证层上报错误时为 1。

#include <ow/gfx/camera.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/sprite_batch.hpp>
#include <ow/gfx/texture.hpp>
#include <ow/gfx/window.hpp>
#include <ow/input.hpp>
#include <ow/log.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>

#include <glm/glm.hpp>

#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <thread>
#include <vector>

namespace {

struct Options {
    int frames = 0;
    bool validation = true;
};

Options parseOptions(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--frames" && i + 1 < argc) {
            options.frames = std::atoi(argv[++i]);
        } else if (arg == "--no-validation") {
            options.validation = false;
        } else if (arg == "--help") {
            std::printf("用法：2d [--frames N] [--no-validation]\n");
            std::exit(0);
        }
    }
    return options;
}

// 4x4 图集：四象限红/绿/蓝/黄
std::vector<std::byte> makeAtlasPixels() {
    std::vector<std::byte> pixels(4 * 4 * 4);
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            const std::size_t i = (static_cast<std::size_t>(y) * 4 + x) * 4;
            const bool right = x >= 2;
            const bool bottom = y >= 2;
            auto set = [&](int r, int g, int b) {
                pixels[i + 0] = static_cast<std::byte>(r);
                pixels[i + 1] = static_cast<std::byte>(g);
                pixels[i + 2] = static_cast<std::byte>(b);
            };
            if (!right && !bottom) {
                set(255, 80, 80);
            } else if (right && !bottom) {
                set(80, 255, 120);
            } else if (!right && bottom) {
                set(90, 140, 255);
            } else {
                set(255, 220, 90);
            }
            pixels[i + 3] = std::byte{255};
        }
    }
    return pixels;
}

} // namespace

int main(int argc, char** argv) {
    const Options options = parseOptions(argc, argv);

    ow::gfx::Platform platform;
    ow::gfx::Window window("OverWriteEngine 2D", 1280, 720);
    const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = options.validation,
    });

    ow::gfx::Camera camera;
    camera.setOrthographic(10.0f, 16.0f / 9.0f);
    camera.bindToWindow(window);

    const std::shared_ptr<ow::gfx::Texture> background = ow::gfx::Texture::createSolid(
        *device, glm::vec4{0.08f, 0.09f, 0.13f, 1.0f}, true);
    const std::vector<std::byte> atlas_pixels = makeAtlasPixels();
    const std::shared_ptr<ow::gfx::Texture> atlas = ow::gfx::Texture::create(
        *device, std::as_bytes(std::span(atlas_pixels)), 4, 4, true, 1.0f,
        ow::rhi::TextureFormat::Rgba8Srgb);

    ow::gfx::SpriteBatch batch(*device, OW_SHADER_DIR);

    ow::input::Input input;
    const auto start_time = std::chrono::steady_clock::now();
    int frame = 0;

    while (!window.closeRequested()) {
        input.beginFrame();
        ow::gfx::WindowEvent event;
        while (window.pollEvent(event)) {
            input.processEvent(event);
        }
        if (input.keyPressed(ow::input::Key::Escape)) {
            window.requestClose();
        }
        if (window.closeRequested()) {
            break;
        }

        const float seconds =
            std::chrono::duration<float>(std::chrono::steady_clock::now() - start_time).count();
        if (!device->beginFrame()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            continue;
        }
        ow::rhi::CommandList& commands = device->commandList();
        device->beginSwapchainPass();

        // 背景：覆盖整个正交视口（高度 10，宽度按窗口宽高比）
        const float view_height = 10.0f;
        const float view_width = view_height * camera.aspectRatio();
        {
            batch.begin(commands, camera, *background);
            ow::gfx::Sprite sprite;
            sprite.position_ = {0.0f, 0.0f};
            sprite.size_ = {view_width, view_height};
            sprite.layer_ = 0;
            batch.draw(sprite);
            batch.end();
        }

        // 前景：围绕中心的旋转方块 + 半透明叠加
        {
            batch.begin(commands, camera, *atlas);
            const glm::vec4 uv_colors[4] = {
                {0.0f, 0.0f, 0.5f, 0.5f},
                {0.5f, 0.0f, 1.0f, 0.5f},
                {0.0f, 0.5f, 0.5f, 1.0f},
                {0.5f, 0.5f, 1.0f, 1.0f},
            };
            for (int i = 0; i < 8; ++i) {
                const float angle = static_cast<float>(i) * 0.785398f + seconds * 0.4f;
                ow::gfx::Sprite sprite;
                sprite.position_ = {std::cos(angle) * 3.2f, std::sin(angle) * 2.2f};
                sprite.size_ = {1.2f, 1.2f};
                sprite.rotation_ = seconds * 0.8f + static_cast<float>(i);
                sprite.layer_ = i % 4;
                sprite.uv_ = uv_colors[i % 4];
                batch.draw(sprite);
            }
            // 中心半透明叠加，验证 alpha 混合
            ow::gfx::Sprite glow;
            glow.position_ = {0.0f, 0.0f};
            glow.size_ = {4.0f, 4.0f};
            glow.rotation_ = seconds * 0.3f;
            glow.color_ = {1.0f, 1.0f, 1.0f, 0.35f};
            glow.layer_ = 10;
            glow.uv_ = {0.5f, 0.5f, 1.0f, 1.0f};
            batch.draw(glow);
            batch.end();
        }

        device->endSwapchainPass();
        device->endFrame();

        ++frame;
        if (options.frames > 0 && frame >= options.frames) {
            break;
        }
    }

    device->waitIdle();
    if (device->validationErrorCount() > 0) {
        OW_LOG_ERROR("验证层上报 {} 条错误", device->validationErrorCount());
        return 1;
    }
    OW_LOG_INFO("干净退出：共渲染 {} 帧", frame);
    return 0;
}
