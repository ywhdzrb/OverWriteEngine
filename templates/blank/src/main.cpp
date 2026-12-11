// 空白模板：窗口 + Vulkan 后端 + 一个自转立方体。
// 运行：blank [--frames N] [--no-validation]
//   --frames N  渲染 N 帧后退出（0 = 一直运行）
// 退出码：验证层上报错误时为 1。

#include <ow/gfx/camera.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/window.hpp>
#include <ow/input.hpp>
#include <ow/log.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <thread>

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
            std::printf("用法：blank [--frames N] [--no-validation]\n");
            std::exit(0);
        }
    }
    return options;
}

} // namespace

int main(int argc, char** argv) {
    const Options options = parseOptions(argc, argv);

    ow::gfx::Platform platform;
    ow::gfx::Window window("OverWriteEngine Blank", 1280, 720);
    const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = options.validation,
    });
    device->setClearColor({.red_ = 0.06f, .green_ = 0.07f, .blue_ = 0.10f, .alpha_ = 1.0f});

    ow::gfx::Camera camera;
    camera.setPerspective(60.0f, 0.1f, 100.0f);
    camera.setPosition({0.0f, 1.2f, 3.0f});
    camera.setTarget({0.0f, 0.8f, 0.0f});
    camera.bindToWindow(window);

    const std::shared_ptr<ow::gfx::Mesh> cube_mesh = ow::gfx::Mesh::createCube(*device);
    auto material = std::make_shared<ow::gfx::Material>();

    ow::scene::Scene scene;
    const auto cube = scene.createEntity();
    if (auto* entity = scene.getEntity(cube)) {
        entity->add<ow::gfx::MeshComponent>(cube_mesh, material, "cube", "default");
        entity->transform().position_ = {0.0f, 1.0f, 0.0f};
    }

    ow::gfx::Renderer renderer(*device, OW_SHADER_DIR);
    renderer.setSunDirection(glm::normalize(glm::vec3{-0.4f, 1.0f, 0.35f}));
    renderer.setSunColor({1.0f, 0.95f, 0.86f}, 1.15f);
    renderer.setAmbient({0.16f, 0.19f, 0.24f});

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
        if (auto* entity = scene.getEntity(cube)) {
            entity->transform().rotation_ = glm::angleAxis(
                seconds * 0.8f, glm::normalize(glm::vec3(0.3f, 1.0f, 0.2f)));
        }

        if (!device->beginFrame()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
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

    device->waitIdle();
    if (device->validationErrorCount() > 0) {
        OW_LOG_ERROR("验证层上报 {} 条错误", device->validationErrorCount());
        return 1;
    }
    OW_LOG_INFO("干净退出：共渲染 {} 帧", frame);
    return 0;
}
