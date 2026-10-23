// 模型格式示例：同一场景加载 OBJ / GLB / FBX（Monkey 带节点变换）。
// 运行：ow_model_viewer [--frames N] [--no-validation]
// 操作：ESC 退出；相机缓慢环绕。
// 说明：模型由 examples/assets/models 提供（Blender 导出），OBJ 复用 torus.obj。

#include <ow/asset/asset_manager.hpp>
#include <ow/debug/overlay.hpp>
#include <ow/gfx/camera.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/mesh_loader.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/texture.hpp>
#include <ow/gfx/window.hpp>
#include <ow/input.hpp>
#include <ow/log.hpp>
#include <ow/plugin/plugin.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>
#include <ow_engine.hpp>

#include <imgui.h>

#include <glm/glm.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建"
#endif

#ifndef OW_ASSET_DIR
#error "OW_ASSET_DIR 未定义：请通过 CMake 构建"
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
            std::printf("用法：ow_model_viewer [--frames N] [--no-validation]\n");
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

    ow::gfx::Platform platform;
    ow::gfx::Window window("OverWriteEngine 模型格式", 1280, 720);
    const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = options.validation,
    });
    device->setClearColor({.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f, .alpha_ = 1.0f});

    ow::gfx::Camera camera;
    camera.setPerspective(55.0f, 0.1f, 200.0f);
    camera.bindToWindow(window);

    const auto tiles_texture = ow::gfx::Texture::load(*device, assetPath("tiles.png"));
    const auto metal_texture = ow::gfx::Texture::load(*device, assetPath("metal.png"));
    const auto ground_mesh = ow::gfx::Mesh::createPlane(*device, 40.0f);

    const auto floor_material = std::make_shared<ow::gfx::Material>();
    floor_material->albedo_ = tiles_texture;
    floor_material->specular_ = 0.1f;
    floor_material->shininess_ = 24.0f;
    floor_material->uv_scale_ = {10.0f, 10.0f};

    const auto metal_material = std::make_shared<ow::gfx::Material>();
    metal_material->albedo_ = metal_texture;
    metal_material->base_color_ = {0.85f, 0.9f, 1.0f};
    metal_material->specular_ = 1.0f;
    metal_material->shininess_ = 80.0f;

    const auto orange_material = std::make_shared<ow::gfx::Material>();
    orange_material->base_color_ = {0.95f, 0.5f, 0.15f};
    orange_material->specular_ = 0.6f;
    orange_material->shininess_ = 40.0f;

    const auto blue_material = std::make_shared<ow::gfx::Material>();
    blue_material->base_color_ = {0.2f, 0.55f, 0.9f};
    blue_material->specular_ = 0.6f;
    blue_material->shininess_ = 40.0f;

    ow::scene::Scene scene;
    const auto ground = scene.createEntity();
    scene.getEntity(ground)->add<ow::gfx::MeshComponent>(ground_mesh, floor_material, "ground",
                                                         "floor");

    // 加载模型：loadMeshData 先给 AABB（用于贴地），再由 Mesh 上传
    const auto addModel = [&](const std::string& path,
                              const std::shared_ptr<ow::gfx::Material>& material, float x) {
        const ow::gfx::MeshData data = ow::gfx::loadMeshData(path);
        float min_y = std::numeric_limits<float>::max();
        for (const auto& vertex : data.vertices_) {
            min_y = std::min(min_y, vertex.position_.y);
        }
        auto mesh = std::make_shared<ow::gfx::Mesh>(*device, data.vertices_, data.indices_);
        const auto handle = scene.createEntity();
        auto* entity = scene.getEntity(handle);
        entity->transform().position_ = {x, -min_y + 0.02f, 8.0f};
        entity->add<ow::gfx::MeshComponent>(mesh, material, path, "metal");
        return handle;
    };

    const auto torus = addModel(assetPath("torus.obj"), metal_material, -6.0f);
    addModel(assetPath("models/Box.glb"), blue_material, -2.0f);
    addModel(assetPath("models/Monkey.glb"), orange_material, 2.0f);
    addModel(assetPath("models/Monkey.fbx"), orange_material, 6.0f);

    ow::gfx::Renderer renderer(*device, OW_SHADER_DIR);
    renderer.setSunDirection(glm::normalize(glm::vec3{-0.35f, 0.9f, 0.4f}));
    renderer.setSunColor({1.0f, 0.95f, 0.87f}, 1.25f);
    renderer.setAmbient({0.17f, 0.20f, 0.26f});

    ow::input::Input input;
    ow::plugin::Context plugin_context{};
    plugin_context.scene = &scene;
    plugin_context.camera = &camera;
    plugin_context.window = &window;
    plugin_context.device = device.get();
    plugin_context.renderer = &renderer;
    plugin_context.input = &input;
    ow::plugin::PluginHost plugins(plugin_context);
    plugins.start();

    std::unique_ptr<ow::debug::DebugOverlay> overlay;
    try {
        overlay = std::make_unique<ow::debug::DebugOverlay>(*device, window);
        overlay->setVisible(false);
        overlay->setHud([]() {
            auto* draw = ImGui::GetBackgroundDrawList();
            draw->AddText({20.0f, 18.0f}, IM_COL32(255, 255, 255, 235),
                          "左：FBX Monkey / GLB Monkey    中：GLB Box    右：OBJ Torus");
            draw->AddText({20.0f, 44.0f}, IM_COL32(190, 200, 215, 210),
                          "Mesh::load 按扩展名分发 .obj / .gltf / .glb / .fbx（Esc 退出）");
        });
    } catch (const std::exception& error) {
        OW_LOG_WARN("调试 UI 不可用：{}", error.what());
    }

    const auto start_time = std::chrono::steady_clock::now();
    auto last_time = start_time;
    auto fps_window = start_time;
    int frames_since_log = 0;
    int frame = 0;

    while (!window.closeRequested()) {
        input.beginFrame();
        ow::gfx::WindowEvent event;
        while (window.pollEvent(event)) {
            input.processEvent(event);
        }
        if (input.keyPressed(ow::input::Key::Escape)) {
            window.requestClose();
            break;
        }

        const auto now = std::chrono::steady_clock::now();
        float delta_seconds = std::chrono::duration<float>(now - last_time).count();
        last_time = now;
        delta_seconds = std::clamp(delta_seconds, 0.0f, 0.1f);

        plugins.update(delta_seconds);

        const float seconds = std::chrono::duration<float>(now - start_time).count();
        const float sway = std::sin(seconds * 0.22f) * 0.5f;
        camera.setPosition({std::sin(sway) * 13.5f, 3.8f, 8.0f - std::cos(sway) * 13.0f});
        camera.setTarget({0.0f, 1.2f, 8.0f});

        // OBJ 环面中心在原点，可安全自转
        if (ow::scene::Entity* entity = scene.getEntity(torus); entity != nullptr) {
            entity->transform().rotation_ =
                glm::angleAxis(seconds * 0.5f, glm::vec3(0.0f, 1.0f, 0.0f));
        }

        if (!device->beginFrame()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            continue;
        }
        if (overlay) {
            overlay->beginFrame();
        }
        const ow::gfx::RendererStats stats =
            renderer.render(device->commandList(), device->extent(), scene, camera);
        if (overlay) {
            const float elapsed = std::chrono::duration<float>(now - fps_window).count();
            overlay->setStats({.fps_ = elapsed > 0.0f ? frames_since_log / elapsed : 0.0f,
                               .frame_ms_ = delta_seconds * 1000.0f,
                               .draw_calls_ = stats.draw_calls_,
                               .entity_count_ = static_cast<std::uint32_t>(scene.entityCount())});
            overlay->endFrame(device->commandList());
        }
        device->endFrame();

        ++frame;
        ++frames_since_log;
        const float elapsed = std::chrono::duration<float>(now - fps_window).count();
        if (elapsed >= 2.0f) {
            OW_LOG_INFO("FPS {:.1f}（实体 {}，draw {}）", frames_since_log / elapsed,
                        scene.entityCount(), stats.draw_calls_);
            fps_window = now;
            frames_since_log = 0;
        }

        if (options.frames > 0 && frame >= options.frames) {
            break;
        }
    }

    overlay.reset();
    plugins.stop();
    device->waitIdle();
    if (device->validationErrorCount() > 0) {
        OW_LOG_ERROR("验证层上报 {} 条错误", device->validationErrorCount());
        return 1;
    }
    OW_LOG_INFO("干净退出：共渲染 {} 帧", frame);
    return 0;
}
