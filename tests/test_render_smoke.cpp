// 自动化渲染冒烟测试：离屏渲染 → 读回像素 → 断言画面内容。
// 覆盖：窗口/设备创建、离屏 pass、Renderer 绘制、深度附件、读回路径。
// 无显示环境（无 WAYLAND_DISPLAY/DISPLAY）时跳过并返回成功。
// 运行方式：ctest --test-dir build -R test_render_smoke --output-on-failure

#include <ow/gfx/camera.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>

#include <glm/glm.hpp>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <vector>

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建"
#endif

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

} // namespace

int main() {
    if (std::getenv("WAYLAND_DISPLAY") == nullptr && std::getenv("DISPLAY") == nullptr) {
        std::printf("[SKIP] 无显示环境，跳过渲染冒烟测试\n");
        return 0;
    }

    try {
        ow::gfx::Platform platform;
        ow::gfx::Window window("OW 渲染冒烟", 320, 240);
        const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,  // 离屏目标为单采样，关闭 MSAA 才能用同一批管线
        });
        device->setClearColor({.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f, .alpha_ = 1.0f});

        ow::gfx::Camera camera;
        camera.setPerspective(45.0f, 0.1f, 100.0f);
        camera.setAspectRatio(1.0f);
        camera.setPosition({0.0f, 0.0f, 3.0f});
        camera.setTarget({0.0f, 0.0f, 0.0f});

        const auto cube = ow::gfx::Mesh::createCube(*device);
        const auto material = std::make_shared<ow::gfx::Material>();
        material->base_color_ = glm::vec3(0.8f, 0.05f, 0.05f);
        material->specular_ = 0.2f;
        material->shininess_ = 8.0f;

        ow::scene::Scene scene;
        const auto entity = scene.createEntity();
        scene.getEntity(entity)->add<ow::gfx::MeshComponent>(cube, material, "cube", "red");

        ow::gfx::Renderer renderer(*device, OW_SHADER_DIR,
                                   ow::rhi::RenderTargetFormat::Bgra8Srgb);
        renderer.setSunDirection(glm::vec3(0.0f, 0.0f, 1.0f));
        renderer.setSunColor({1.0f, 1.0f, 1.0f}, 1.6f);
        renderer.setAmbient({0.3f, 0.3f, 0.3f});

        ow::rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = {256, 256};
        color_desc.format_ = ow::rhi::RenderTargetFormat::Bgra8Srgb;
        const auto color_target = device->createRenderTarget(color_desc);

        ow::rhi::RenderTargetDesc depth_desc{};
        depth_desc.size_ = {256, 256};
        depth_desc.format_ = ow::rhi::RenderTargetFormat::Depth32Float;
        const auto depth_target = device->createRenderTarget(depth_desc);

        device->beginFrame();
        ow::rhi::RenderTarget* color_targets[] = {color_target.get()};
        ow::rhi::RenderPassDesc pass{};
        pass.color_targets_ = color_targets;
        pass.depth_target_ = depth_target.get();
        pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f, .alpha_ = 1.0f};
        device->commandList().beginPass(pass);
        const ow::gfx::RendererStats stats =
            renderer.render(device->commandList(), {256, 256}, scene, camera);
        device->commandList().endPass();
        device->endFrame();
        device->waitIdle();

        std::vector<std::byte> pixels;
        device->readTexture(*color_target, pixels);
        check(pixels.size() == 256 * 256 * 4, "读回像素尺寸正确");

        const auto pixel = [&](int x, int y) {
            const std::size_t index =
                (static_cast<std::size_t>(y) * 256 + static_cast<std::size_t>(x)) * 4;
            return std::array<int, 4>{static_cast<int>(pixels[index]),
                                      static_cast<int>(pixels[index + 1]),
                                      static_cast<int>(pixels[index + 2]),
                                      static_cast<int>(pixels[index + 3])};
        };

        // 中心应为红色立方体（太阳光从相机方向照正面）
        const auto center = pixel(128, 128);
        check(center[0] > 150, "中心像素红色通道高");
        check(center[0] > center[1] + 60, "中心红色明显高于绿色");
        check(center[0] > center[2] + 60, "中心红色明显高于蓝色");

        // 角落应为背景清屏色（深蓝灰）
        const auto corner = pixel(4, 4);
        check(corner[0] < 120, "角落背景红色通道低");
        check(corner[2] >= corner[0], "角落背景偏蓝");

        // 中心与角落必须不同（证明物体确实被绘制）
        check(center != corner, "中心与背景像素不同");

        // 至少一次绘制调用
        check(stats.draw_calls_ >= 1, "渲染器产生绘制调用");

        std::printf("[OK] render_smoke：中心像素 R=%d G=%d B=%d，背景 R=%d G=%d B=%d，"
                    "draw calls=%u\n",
                    center[0], center[1], center[2], corner[0], corner[1], corner[2],
                    stats.draw_calls_);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "[FAIL] 渲染冒烟异常：%s\n", error.what());
        return 1;
    }

    if (g_failures == 0) {
        std::printf("[OK] render_smoke 全部用例通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] %d 项失败\n", g_failures);
    return 1;
}
