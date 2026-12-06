// 渲染风格对比示例：同一场景里左侧 PBR（写实）、右侧 NPR/Toon（风格化）。
// 材质由 render_pbr / render_npr 插件创建，管线由引擎 Renderer 提供。
// 运行：ow_render_styles [--frames N] [--no-validation]
// 操作：ESC 退出；相机缓慢环绕观察金属高光与色阶/边缘光差异。

#include <ow/asset/asset_manager.hpp>
#include <ow/debug/overlay.hpp>
#include <ow/gfx/camera.hpp>
#include <ow/gfx/environment.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/post_process.hpp>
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

#include "render_npr.hpp"
#include "render_pbr.hpp"

#include <imgui.h>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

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
            std::printf("用法：ow_render_styles [--frames N] [--no-validation]\n");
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
    ow::gfx::Window window("OverWriteEngine 渲染风格", 1280, 720);
    const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = options.validation,
        .sample_count_ = 1,  // 后处理链使用 1x 离屏目标（MSAA 与离屏组合见 RHI 约束）
    });
    device->setClearColor({.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f, .alpha_ = 1.0f});

    ow::gfx::Camera camera;
    camera.setPerspective(50.0f, 0.1f, 200.0f);
    camera.bindToWindow(window);

    // 资产
    const auto tiles_texture = ow::gfx::Texture::load(*device, assetPath("tiles.png"));
    const auto brick_texture = ow::gfx::Texture::load(*device, assetPath("brick.png"));
    const auto ground_mesh = ow::gfx::Mesh::createPlane(*device, 40.0f);
    const auto sphere_mesh = ow::gfx::Mesh::createSphere(*device, 0.5f, 48, 24);
    const auto cube_mesh = ow::gfx::Mesh::createCube(*device);
    const auto torus_mesh = ow::gfx::Mesh::loadObj(*device, assetPath("torus.obj"));

    // ===== 材质：左侧 PBR，右侧 Toon =====
    const auto ground_material = render_pbr::makeMaterial(
        {.base_color_ = {0.75f, 0.78f, 0.86f}, .metallic_ = 0.0f, .roughness_ = 0.85f,
         .ao_ = 1.0f, .alpha_ = 1.0f, .uv_scale_ = {10.0f, 10.0f}},
        tiles_texture);
    const auto pbr_metal = render_pbr::makeMaterial(
        {.base_color_ = {0.92f, 0.94f, 1.0f}, .metallic_ = 1.0f, .roughness_ = 0.12f});
    const auto pbr_brushed = render_pbr::makeMaterial(
        {.base_color_ = {0.85f, 0.72f, 0.55f}, .metallic_ = 1.0f, .roughness_ = 0.55f});
    const auto pbr_plastic = render_pbr::makeMaterial(
        {.base_color_ = {0.9f, 0.25f, 0.2f}, .metallic_ = 0.0f, .roughness_ = 0.25f});
    const auto pbr_glass = render_pbr::makeMaterial(
        {.base_color_ = {0.55f, 0.8f, 1.0f}, .metallic_ = 0.0f, .roughness_ = 0.05f,
         .ao_ = 1.0f, .alpha_ = 0.38f});

    const auto toon_orange = render_npr::makeMaterial(
        {.base_color_ = {0.95f, 0.38f, 0.12f}, .toon_steps_ = 3.0f, .rim_ = 0.6f,
         .specular_ = 0.7f});
    const auto toon_cyan = render_npr::makeMaterial(
        {.base_color_ = {0.15f, 0.62f, 0.75f}, .toon_steps_ = 4.0f, .rim_ = 0.45f,
         .specular_ = 0.5f},
        tiles_texture);
    const auto toon_yellow = render_npr::makeMaterial(
        {.base_color_ = {0.95f, 0.78f, 0.2f}, .toon_steps_ = 2.0f, .rim_ = 0.55f,
         .specular_ = 0.8f});

    // ===== 场景 =====
    ow::scene::Scene scene;
    const auto ground = scene.createEntity();
    scene.getEntity(ground)->add<ow::gfx::MeshComponent>(ground_mesh, ground_material, "ground",
                                                         "ground");

    const auto add_mesh = [&](const std::shared_ptr<ow::gfx::Mesh>& mesh,
                              const std::shared_ptr<ow::gfx::Material>& material,
                              const glm::vec3& position, const glm::vec3& scale) {
        const auto handle = scene.createEntity();
        auto* entity = scene.getEntity(handle);
        entity->transform().position_ = position;
        entity->transform().scale_ = scale;
        entity->add<ow::gfx::MeshComponent>(mesh, material, "mesh", "material");
        return handle;
    };

    // 世界 -X 在屏幕右侧：PBR 放 x<0（屏幕右），NPR 放 x>0（屏幕左）
    // PBR 三球（金属 / 粗糙金属 / 塑料）+ 玻璃球
    add_mesh(sphere_mesh, pbr_metal, {-4.2f, 0.9f, 8.0f}, glm::vec3(1.4f));
    add_mesh(sphere_mesh, pbr_brushed, {-2.8f, 0.9f, 8.0f}, glm::vec3(1.4f));
    add_mesh(sphere_mesh, pbr_plastic, {-1.4f, 0.9f, 8.0f}, glm::vec3(1.4f));
    add_mesh(sphere_mesh, pbr_glass, {-2.8f, 1.3f, 10.8f}, glm::vec3(1.6f));

    // NPR：Toon 球 / 立方体 / 环面
    add_mesh(sphere_mesh, toon_orange, {1.4f, 0.9f, 8.0f}, glm::vec3(1.4f));
    const auto toon_cube = add_mesh(cube_mesh, toon_cyan, {2.9f, 0.8f, 8.0f},
                                    glm::vec3(1.5f));
    add_mesh(torus_mesh, toon_yellow, {4.4f, 1.0f, 8.0f}, glm::vec3(1.2f));
    scene.getEntity(toon_cube)->transform().rotation_ =
        glm::angleAxis(glm::radians(25.0f), glm::vec3(0.0f, 1.0f, 0.0f));

    // 后侧中央金属环面（PBR）：旋转展示高光
    const auto center_torus =
        add_mesh(torus_mesh, pbr_metal, {0.0f, 2.0f, 11.2f}, glm::vec3(1.1f));

    ow::gfx::Renderer renderer(*device, OW_SHADER_DIR);
    render_pbr::configure(renderer);  // 写实光照基线（Toon 共用同一光照）

    // 场景离屏目标 + 后处理链（Bloom/ACES/暗角）
    ow::rhi::Extent2D scene_extent = device->extent();
    auto scene_color = device->createRenderTarget(
        {.size_ = scene_extent, .format_ = device->swapchainFormat()});
    auto scene_depth = device->createRenderTarget(
        {.size_ = scene_extent, .format_ = ow::rhi::RenderTargetFormat::Depth32Float});
    ow::gfx::PostProcess post_process(*device, OW_SHADER_DIR, scene_extent);

    // IBL 环境（HDRI）与 PBR 材质贴图
    const auto environment =
        ow::gfx::Environment::load(*device, assetPath("hdri/forest_slope_2k.hdr"));
    renderer.setEnvironment(environment->radiance(), environment->irradiance(),
                            environment->prefiltered());
    if (environment->sunIntensity() > 0.0f) {
        renderer.setSunDirection(environment->sunDirection());
        renderer.setSunColor(environment->sunColor(),
                             std::clamp(environment->sunIntensity(), 1.0f, 3.0f));
    }
    post_process.setExposure(environment->recommendedExposure());
    const auto brass_normal =
        ow::gfx::Texture::load(*device, assetPath("pbr/brass_normal.jpg"), /*srgb=*/false);
    const auto brass_arm =
        ow::gfx::Texture::load(*device, assetPath("pbr/brass_arm.jpg"), /*srgb=*/false);
    pbr_metal->normal_ = brass_normal;
    pbr_metal->metallic_roughness_ = brass_arm;
    pbr_brushed->normal_ = brass_normal;
    pbr_brushed->metallic_roughness_ = brass_arm;

    // 插件：渲染风格插件（材质预设已直接使用；PluginHost 展示插件生命周期）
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

    // HUD
    std::unique_ptr<ow::debug::DebugOverlay> overlay;
    try {
        overlay = std::make_unique<ow::debug::DebugOverlay>(*device, window);
        overlay->setVisible(false);
        overlay->setHud([]() {
            const ImVec2 display = ImGui::GetIO().DisplaySize;
            auto* draw = ImGui::GetBackgroundDrawList();
            draw->AddText({20.0f, 18.0f}, IM_COL32(255, 255, 255, 235),
                          "左：NPR（色阶 + 边缘光）    右：PBR（metallic/roughness + GGX）");
            draw->AddText({20.0f, display.y - 32.0f}, IM_COL32(200, 205, 215, 210),
                          "Esc 退出 / 相机自动环绕");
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
        // 正面小幅左右摆动：始终能看清左侧 PBR / 右侧 NPR 的布局
        const float sway = std::sin(seconds * 0.25f) * 0.45f;
        camera.setPosition({std::sin(sway) * 14.0f, 3.8f, 8.0f - std::cos(sway) * 13.5f});
        camera.setTarget({0.0f, 1.2f, 8.0f});

        if (ow::scene::Entity* torus = scene.getEntity(center_torus); torus != nullptr) {
            torus->transform().rotation_ =
                glm::angleAxis(seconds * 0.7f, glm::vec3(0.2f, 1.0f, 0.1f));
        }

        if (!device->beginFrame()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            continue;
        }
        const ow::rhi::Extent2D extent = device->extent();
        if (extent.width_ != scene_extent.width_ || extent.height_ != scene_extent.height_) {
            device->waitIdle();
            scene_extent = extent;
            scene_color = device->createRenderTarget(
                {.size_ = scene_extent, .format_ = device->swapchainFormat()});
            scene_depth = device->createRenderTarget(
                {.size_ = scene_extent, .format_ = ow::rhi::RenderTargetFormat::Depth32Float});
            post_process.resize(scene_extent);
        }

        ow::rhi::CommandList& commands = device->commandList();
        // 方向光阴影（内部 begin/end 深度 pass，必须在场景 pass 之前）
        renderer.renderShadow(commands, scene, camera);

        // 场景离屏 pass
        std::array<ow::rhi::RenderTarget*, 1> scene_targets{scene_color.get()};
        ow::rhi::RenderPassDesc scene_pass{};
        scene_pass.color_targets_ = scene_targets;
        scene_pass.depth_target_ = scene_depth.get();
        scene_pass.clear_color_enabled_ = true;
        scene_pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f, .alpha_ = 1.0f};
        renderer.prepareClusterCulling(commands, scene, camera);
        commands.beginPass(scene_pass);
        const ow::gfx::RendererStats stats = renderer.render(commands, extent, scene, camera);
        commands.endPass();

        // Bloom 链（内部离屏 pass）
        post_process.prepare(commands, *scene_color);

        // 交换链 pass：合成
        device->beginSwapchainPass();
        post_process.composite(commands, *scene_color);
        if (overlay) {
            overlay->beginFrame();
            const float elapsed = std::chrono::duration<float>(now - fps_window).count();
            overlay->setStats({.fps_ = elapsed > 0.0f ? frames_since_log / elapsed : 0.0f,
                               .frame_ms_ = delta_seconds * 1000.0f,
                               .draw_calls_ = stats.draw_calls_,
                               .entity_count_ = static_cast<std::uint32_t>(scene.entityCount())});
            overlay->endFrame(commands);
        }
        device->endSwapchainPass();
        device->endFrame();

        ++frame;
        ++frames_since_log;
        const float elapsed = std::chrono::duration<float>(now - fps_window).count();
        if (elapsed >= 2.0f) {
            OW_LOG_INFO("FPS {:.1f}（draw {}：不透明 {} / 透明 {}）", frames_since_log / elapsed,
                        stats.draw_calls_, stats.opaque_, stats.transparent_);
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
