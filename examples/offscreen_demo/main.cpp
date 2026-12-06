// 离屏渲染 + 全屏后处理示例（RHI 多 pass 验证）。
// 场景先渲染到离屏颜色/深度目标，再以全屏三角形做灰度+暗角合成到交换链。
// 运行：ow_offscreen [--frames N] [--no-validation]；ESC 退出。

#include <ow/asset/asset_manager.hpp>
#include <ow/debug/overlay.hpp>
#include <ow/gfx/camera.hpp>
#include <ow/gfx/fullscreen_pass.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_batcher.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/mesh_loader.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/ssr.hpp>
#include <ow/gfx/taa.hpp>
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
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <format>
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
            std::printf("用法：ow_offscreen [--frames N] [--no-validation]\n");
            std::exit(0);
        }
    }
    return options;
}

std::string assetPath(std::string_view relative) {
    return std::format("{}/{}", OW_ASSET_DIR, relative);
}

ow::rhi::RenderTargetDesc targetDesc(ow::rhi::Extent2D extent, ow::rhi::RenderTargetFormat format) {
    ow::rhi::RenderTargetDesc desc{};
    desc.size_ = extent;
    desc.format_ = format;
    return desc;
}

} // namespace

int main(int argc, char** argv) {
    const Options options = parseOptions(argc, argv);

    ow::gfx::Platform platform;
    ow::gfx::Window window("OverWriteEngine 离屏后处理", 1280, 720);
    const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = options.validation,
        .sample_count_ = 1,  // 本示例验证离屏/多 pass，不需要 MSAA（省显存）
    });
    device->setClearColor({.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f, .alpha_ = 1.0f});

    ow::gfx::Camera camera;
    camera.setPerspective(55.0f, 0.1f, 100.0f);
    camera.bindToWindow(window);

    // 资产
    const auto tiles_texture = ow::gfx::Texture::load(*device, assetPath("tiles.png"));
    const auto brick_texture = ow::gfx::Texture::load(*device, assetPath("brick.png"));
    const auto metal_texture = ow::gfx::Texture::load(*device, assetPath("metal.png"));
    const auto ground_mesh = ow::gfx::Mesh::createPlane(*device, 40.0f);
    const auto cube_mesh = ow::gfx::Mesh::createCube(*device);
    const auto sphere_mesh = ow::gfx::Mesh::createSphere(*device, 0.5f, 32, 16);

    auto ground_material = std::make_shared<ow::gfx::Material>();
    ground_material->albedo_ = tiles_texture;
    ground_material->uv_scale_ = {10.0f, 10.0f};
    // 地面用 PBR 金属，SSR 才能看到立方体/球的反射
    ground_material->shading_ = ow::gfx::ShadingModel::Pbr;
    ground_material->metallic_ = 1.0f;
    ground_material->roughness_ = 0.16f;
    ground_material->reflectivity_ = 1.0f;

    auto brick_material = std::make_shared<ow::gfx::Material>();
    brick_material->albedo_ = brick_texture;
    brick_material->specular_ = 0.12f;
    brick_material->shininess_ = 20.0f;

    auto metal_material = std::make_shared<ow::gfx::Material>();
    metal_material->albedo_ = metal_texture;
    metal_material->shading_ = ow::gfx::ShadingModel::Pbr;
    metal_material->base_color_ = {0.85f, 0.9f, 1.0f};
    metal_material->metallic_ = 1.0f;
    metal_material->roughness_ = 0.08f;
    metal_material->reflectivity_ = 1.0f;

    auto glass_material = std::make_shared<ow::gfx::Material>();
    glass_material->base_color_ = {0.35f, 0.72f, 0.95f};
    glass_material->alpha_ = 0.42f;
    glass_material->specular_ = 1.2f;
    glass_material->shininess_ = 120.0f;

    ow::scene::Scene scene;
    const auto ground = scene.createEntity();
    scene.getEntity(ground)->add<ow::gfx::MeshComponent>(ground_mesh, ground_material, "ground",
                                                         "floor");

    const auto cube = scene.createEntity();
    scene.getEntity(cube)->add<ow::gfx::MeshComponent>(cube_mesh, brick_material, "cube", "brick");
    scene.getEntity(cube)->transform().position_ = {-1.6f, 0.8f, 0.0f};

    const auto ball = scene.createEntity();
    scene.getEntity(ball)->add<ow::gfx::MeshComponent>(sphere_mesh, metal_material, "sphere",
                                                       "metal");
    scene.getEntity(ball)->transform().position_ = {1.4f, 0.9f, 0.0f};

    const auto glass = scene.createEntity();
    scene.getEntity(glass)->add<ow::gfx::MeshComponent>(sphere_mesh, glass_material, "sphere",
                                                        "glass");
    scene.getEntity(glass)->transform().position_ = {0.0f, 1.3f, 2.6f};
    scene.getEntity(glass)->transform().scale_ = glm::vec3(2.0f);

    // 批量绘制：36 个小立方体合并成一个网格（1 draw call）
    const auto box_data = ow::gfx::loadMeshData(assetPath("models/Box.glb"));
    ow::gfx::MeshBatcher batcher;
    for (int z = 0; z < 6; ++z) {
        for (int x = 0; x < 6; ++x) {
            glm::mat4 transform = glm::translate(
                glm::mat4(1.0f),
                {static_cast<float>(x) * 0.7f - 2.1f, 0.0f, static_cast<float>(z) * 0.7f - 6.5f});
            transform = glm::scale(transform, glm::vec3(0.25f));
            batcher.add(box_data, transform);
        }
    }
    const std::size_t batch_instances = batcher.instanceCount();
    auto batch_data = batcher.take();
    auto batch_mesh = std::make_shared<ow::gfx::Mesh>(*device, batch_data.vertices_,
                                                      batch_data.indices_);
    const auto batch_entity = scene.createEntity();
    scene.getEntity(batch_entity)->add<ow::gfx::MeshComponent>(batch_mesh, brick_material,
                                                               "batch", "brick");
    OW_LOG_INFO("批量绘制：{} 个实例合并为 1 个网格（{} 顶点）", batch_instances,
                batch_data.vertices_.size());

    ow::gfx::Renderer renderer(*device, OW_SHADER_DIR);
    renderer.setSunDirection(glm::normalize(glm::vec3{-0.35f, 0.9f, 0.35f}));
    renderer.setSunColor({1.0f, 0.95f, 0.87f}, 1.25f);
    renderer.setAmbient({0.18f, 0.21f, 0.27f});

    // 离屏目标：场景颜色（sRGB）+ 深度
    ow::rhi::Extent2D target_extent = device->extent();
    auto scene_color = device->createRenderTarget(
        targetDesc(target_extent, device->swapchainFormat()));
    auto scene_depth = device->createRenderTarget(
        targetDesc(target_extent, ow::rhi::RenderTargetFormat::Depth32Float));
    ow::gfx::FullscreenPass post_process(*device, OW_SHADER_DIR, "post");
    // TAA：场景颜色/深度先渲染到离屏目标，再 resolve 到历史缓冲
    ow::gfx::TaaPass taa(*device, OW_SHADER_DIR, target_extent, device->swapchainFormat());
    // SSR：采样上一帧 TAA 输出/场景深度，PBR 材质按屏幕 UV 取反射
    ow::gfx::SsrPass ssr(*device, OW_SHADER_DIR, target_extent,
                         ow::rhi::RenderTargetFormat::Rgba16Float);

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
                          "多 pass 后处理：灰度 + 暗角（验证 RHI pass）");
            draw->AddText({20.0f, 44.0f}, IM_COL32(190, 200, 215, 210),
                          "36 个立方体合并为 1 个 draw（MeshBatcher）；Esc 退出");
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
        const float angle = seconds * 0.25f;
        camera.setPosition({std::sin(angle) * 7.0f, 2.6f, std::cos(angle) * 7.0f});
        camera.setTarget({0.0f, 1.0f, 0.0f});
        // 让立方体和金属球轻微旋转
        if (ow::scene::Entity* entity = scene.getEntity(cube); entity != nullptr) {
            entity->transform().rotation_ =
                glm::angleAxis(seconds * 0.6f, glm::vec3(0.0f, 1.0f, 0.0f));
        }

        if (!device->beginFrame()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            continue;
        }

        // 窗口尺寸变化时重建离屏目标（示例简化：帧间等待空闲）
        const ow::rhi::Extent2D extent = device->extent();
        if (extent.width_ == 0 || extent.height_ == 0) {
            device->endFrame();
            continue;
        }
        if (extent.width_ != target_extent.width_ || extent.height_ != target_extent.height_) {
            device->waitIdle();
            target_extent = extent;
            scene_color = device->createRenderTarget(
                targetDesc(target_extent, device->swapchainFormat()));
            scene_depth = device->createRenderTarget(
                targetDesc(target_extent, ow::rhi::RenderTargetFormat::Depth32Float));
            taa.resize(target_extent);
            ssr.resize(target_extent);
        }

        // 1. 场景离屏 pass
        ow::rhi::CommandList& commands = device->commandList();
        std::array<ow::rhi::RenderTarget*, 1> color_targets{scene_color.get()};
        ow::rhi::RenderPassDesc scene_pass{};
        scene_pass.color_targets_ = color_targets;
        scene_pass.depth_target_ = scene_depth.get();
        scene_pass.clear_color_enabled_ = true;
        scene_pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f, .alpha_ = 1.0f};
        taa.beginFrame(camera);
        // SSR 使用上一帧颜色/深度（taa.result 在 resolve 前仍是上一帧），
        // 记录当前相机 VP 供下一帧使用；首帧自动走透明占位。
        ow::rhi::RenderTarget& reflection = ssr.resolve(commands, taa.result(), *scene_depth);
        renderer.setSsrTexture(&reflection);
        ssr.setCurrentView(camera);
        renderer.prepareClusterCulling(commands, scene, camera);
        commands.beginPass(scene_pass);
        (void)renderer.render(commands, extent, scene, camera);
        commands.endPass();
        // 场景颜色/深度此时已转为可采样布局；resolve 输出累积结果
        ow::rhi::RenderTarget& resolved = taa.resolve(commands, *scene_color, *scene_depth, camera);

        // 2. 交换链 pass：全屏合成
        device->beginSwapchainPass();
        post_process.draw(commands, resolved);
        if (overlay) {
            overlay->beginFrame();
            const float elapsed = std::chrono::duration<float>(now - fps_window).count();
            overlay->setStats({.fps_ = elapsed > 0.0f ? frames_since_log / elapsed : 0.0f,
                               .frame_ms_ = delta_seconds * 1000.0f,
                               .draw_calls_ = 1,
                               .entity_count_ = static_cast<std::uint32_t>(scene.entityCount())});
            overlay->endFrame(commands);
        }
        device->endSwapchainPass();
        device->endFrame();

        ++frame;
        ++frames_since_log;
        const float elapsed = std::chrono::duration<float>(now - fps_window).count();
        if (elapsed >= 2.0f) {
            OW_LOG_INFO("FPS {:.1f}（离屏目标 {}x{}）", frames_since_log / elapsed,
                        target_extent.width_, target_extent.height_);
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
