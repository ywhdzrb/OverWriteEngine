// 第一人称模板：鼠标视角 + WASD 移动 + 一组立方体场景。
// 运行：first_person [--frames N] [--no-validation]
//   --frames N  渲染 N 帧后退出（0 = 一直运行）
// 操作：左键捕获鼠标，WASD/Shift/Space/Ctrl 移动，ESC 释放鼠标或退出。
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

#include <algorithm>
#include <chrono>
#include <cmath>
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
            std::printf("用法：first_person [--frames N] [--no-validation]\n");
            std::exit(0);
        }
    }
    return options;
}

} // namespace

int main(int argc, char** argv) {
    const Options options = parseOptions(argc, argv);

    ow::gfx::Platform platform;
    ow::gfx::Window window("OverWriteEngine First Person", 1280, 720);
    const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = options.validation,
    });
    device->setClearColor({.red_ = 0.06f, .green_ = 0.07f, .blue_ = 0.10f, .alpha_ = 1.0f});

    ow::gfx::Camera camera;
    camera.setPerspective(60.0f, 0.1f, 200.0f);
    glm::vec3 camera_position{0.0f, 1.7f, 8.0f};
    camera.setPosition(camera_position);
    camera.bindToWindow(window);

    const std::shared_ptr<ow::gfx::Mesh> cube_mesh = ow::gfx::Mesh::createCube(*device);
    ow::scene::Scene scene;

    auto add_box = [&](glm::vec3 position, glm::vec3 scale, glm::vec3 color) {
        auto material = std::make_shared<ow::gfx::Material>();
        material->base_color_ = color;
        material->roughness_ = 0.75f;
        const auto entity = scene.createEntity();
        if (auto* node = scene.getEntity(entity)) {
            node->add<ow::gfx::MeshComponent>(cube_mesh, material, "cube", "box");
            node->transform().position_ = position;
            node->transform().scale_ = scale;
        }
    };

    add_box({0.0f, -0.1f, 0.0f}, {30.0f, 0.2f, 30.0f}, {0.22f, 0.24f, 0.28f});
    for (int i = 0; i < 8; ++i) {
        const float angle = static_cast<float>(i) * 0.785398f;
        const float radius = 5.0f;
        const float height = 1.0f + 0.4f * static_cast<float>(i % 3);
        add_box({std::sin(angle) * radius, height * 0.5f, std::cos(angle) * radius},
                {0.7f, height, 0.7f},
                {0.55f + 0.05f * static_cast<float>(i % 2), 0.42f, 0.30f});
    }

    ow::gfx::Renderer renderer(*device, OW_SHADER_DIR);
    renderer.setSunDirection(glm::normalize(glm::vec3{-0.4f, 1.0f, 0.35f}));
    renderer.setSunColor({1.0f, 0.95f, 0.86f}, 1.15f);
    renderer.setAmbient({0.16f, 0.19f, 0.24f});

    ow::input::Input input;
    const auto start_time = std::chrono::steady_clock::now();
    float last_seconds = 0.0f;
    float yaw = 3.14159265f;  // 面向 -Z 的柱子群
    float pitch = 0.0f;
    int frame = 0;

    while (!window.closeRequested()) {
        input.beginFrame();
        ow::gfx::WindowEvent event;
        while (window.pollEvent(event)) {
            input.processEvent(event);
        }

        if (input.keyPressed(ow::input::Key::Escape)) {
            if (window.relativeMouseMode()) {
                window.setRelativeMouseMode(false);
            } else {
                window.requestClose();
            }
        }
        if (!window.relativeMouseMode() &&
            input.mouseButtonPressed(ow::input::MouseButton::Left)) {
            window.setRelativeMouseMode(true);
        }
        if (window.closeRequested()) {
            break;
        }

        const auto now = std::chrono::steady_clock::now();
        const float seconds = std::chrono::duration<float>(now - start_time).count();
        const float delta_seconds =
            std::clamp(seconds - last_seconds, 0.0f, 0.1f);
        last_seconds = seconds;

        if (window.relativeMouseMode()) {
            yaw += input.mouseDelta().x * 0.0025f;
            pitch -= input.mouseDelta().y * 0.0025f;
        }
        pitch = std::clamp(pitch, -1.55f, 1.55f);

        const glm::vec3 forward{std::cos(pitch) * std::sin(yaw),
                                std::sin(pitch),
                                std::cos(pitch) * std::cos(yaw)};
        const glm::vec3 forward_flat =
            glm::normalize(glm::vec3{std::sin(yaw), 0.0f, std::cos(yaw)});
        const glm::vec3 right_flat =
            glm::cross(forward_flat, glm::vec3{0.0f, 1.0f, 0.0f});

        glm::vec3 move{0.0f};
        if (input.keyDown(ow::input::Key::W)) {
            move += forward_flat;
        }
        if (input.keyDown(ow::input::Key::S)) {
            move -= forward_flat;
        }
        if (input.keyDown(ow::input::Key::D)) {
            move += right_flat;
        }
        if (input.keyDown(ow::input::Key::A)) {
            move -= right_flat;
        }
        if (input.keyDown(ow::input::Key::Space)) {
            move += glm::vec3{0.0f, 1.0f, 0.0f};
        }
        if (input.keyDown(ow::input::Key::LeftCtrl)) {
            move -= glm::vec3{0.0f, 1.0f, 0.0f};
        }
        float speed = 5.0f;
        if (input.keyDown(ow::input::Key::LeftShift)) {
            speed *= 3.0f;
        }
        if (glm::length(move) > 0.0f) {
            camera_position += glm::normalize(move) * speed * delta_seconds;
        }
        camera.setPosition(camera_position);
        camera.setTarget(camera_position + forward);
        camera.setPerspective(60.0f, 0.1f, 200.0f);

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
