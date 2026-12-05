// OverWriteEngine 最小示例：按标准流程跑通"初始化引擎 → 窗口 → 摄像机 → 主循环 → 渲染"。
// 场景里只有一个贴了砖纹、受方向光照射的自转立方体。
// 更完整的示例（第一人称、物理、脚本、音频、调试 UI）见 examples/first_person。
// 运行：ow_sandbox [--frames N] [--no-validation]
//   --frames N        渲染 N 帧后自动退出（默认 0=一直运行）；冒烟验证用
//   --no-validation   关闭 Vulkan 验证层
// 退出码：验证层上报 error 时为 1，干净退出为 0（可用于自动化检查）。

#include <ow/asset/asset_manager.hpp>
#include <ow/gfx/camera.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/texture.hpp>
#include <ow/gfx/window.hpp>
#include <ow/input.hpp>
#include <ow/log.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>
#include <ow_engine.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建（着色器路径由构建系统注入）"
#endif

#ifndef OW_ASSET_DIR
#error "OW_ASSET_DIR 未定义：请通过 CMake 构建（示例资产路径由构建系统注入）"
#endif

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
            std::printf("用法：ow_sandbox [--frames N] [--no-validation]\n");
            std::exit(0);
        }
    }
    return options;
}

std::string assetPath(std::string_view relative) {
    return std::format("{}/{}", OW_ASSET_DIR, relative);
}

} // namespace

int main(int argc, char** argv) {
    const Options options = parseOptions(argc, argv);

    // 1. 初始化引擎（平台层）
    ow::gfx::Platform platform;

    // 2. 创建窗口与渲染后端（当前唯一后端：Vulkan）
    ow::gfx::Window window("OverWriteEngine 最小示例", 1280, 720);
    const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = options.validation,
    });
    device->setClearColor({.red_ = 0.06f, .green_ = 0.07f, .blue_ = 0.10f, .alpha_ = 1.0f});

    // 3. 创建虚拟摄像机
    ow::gfx::Camera camera;
    camera.setPerspective(60.0f, 0.1f, 100.0f);
    camera.setPosition({0.0f, 1.2f, 3.0f});

    // 4. 绑定虚拟摄像机到窗口（投影宽高比随窗口尺寸自动变化）
    camera.bindToWindow(window);

    // 5. 场景与资产：立方体贴砖纹材质（网格/材质/纹理都是共享资产）
    const std::shared_ptr<ow::gfx::Mesh> cube_mesh = ow::gfx::Mesh::createCube(*device);
    const std::shared_ptr<ow::gfx::Texture> brick_texture =
        ow::gfx::Texture::load(*device, assetPath("brick.png"));

    auto brick_material = std::make_shared<ow::gfx::Material>();
    brick_material->albedo_ = brick_texture;
    brick_material->specular_ = 0.12f;
    brick_material->shininess_ = 20.0f;

    ow::asset::AssetManager assets;
    assets.add("cube", cube_mesh);
    assets.add("brick", brick_material);

    ow::scene::Scene scene;
    const auto cube = scene.createEntity();
    {
        auto* entity = scene.getEntity(cube);
        entity->add<ow::gfx::MeshComponent>(cube_mesh, brick_material, "cube", "brick");
        entity->transform().position_ = {0.0f, 1.0f, 0.0f};
    }

    ow::gfx::Renderer renderer(*device, OW_SHADER_DIR);
    renderer.setSunDirection(glm::normalize(glm::vec3{-0.4f, 1.0f, 0.35f}));
    renderer.setSunColor({1.0f, 0.95f, 0.86f}, 1.15f);
    renderer.setAmbient({0.16f, 0.19f, 0.24f});

    // 6. 主循环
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

        // 7. 其他：物体自转
        const float seconds =
            std::chrono::duration<float>(std::chrono::steady_clock::now() - start_time).count();
        if (ow::scene::Entity* entity = scene.getEntity(cube)) {
            entity->transform().rotation_ = glm::angleAxis(
                seconds * 0.8f, glm::normalize(glm::vec3(0.3f, 1.0f, 0.2f)));
        }

        // 8. 渲染
        if (!device->beginFrame()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));  // 最小化或重建中
            continue;
        }
        renderer.prepareClusterCulling(device->commandList(), scene, camera);
        device->beginSwapchainPass();
        (void)renderer.render(device->commandList(), device->extent(), scene, camera);
        device->endSwapchainPass();
        device->endFrame();

        ++frame;
        if (options.frames > 0 && frame >= options.frames) {
            break;
        }
    }

    // 退出：等待在途帧完成，检查验证层
    device->waitIdle();
    if (device->validationErrorCount() > 0) {
        OW_LOG_ERROR("验证层上报 {} 条错误", device->validationErrorCount());
        return 1;
    }
    OW_LOG_INFO("干净退出：共渲染 {} 帧", frame);
    return 0;
}
