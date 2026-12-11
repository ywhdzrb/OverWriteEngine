// OverWriteEngine 第一人称完整示例：窗口 + 物理 + 纹理/光照/透明 + 音频 + 脚本 + 调试 UI + 场景存读。
// 运行：ow_first_person [--frames N] [--no-validation]
//   --frames N        渲染 N 帧后自动退出（默认 0=一直运行）；冒烟验证用
//   --no-validation   关闭 Vulkan 验证层
// 操作：
//   左键点击窗口   捕获鼠标（第一人称视角；调试面板可见时不捕获）
//   WASD / Space / Ctrl / Shift   移动 / 升降 / 冲刺
//   滚轮           调整视场角
//   F1             开关调试面板（打开时自动释放鼠标）
//   F5 / F9        保存 / 加载场景（/tmp/ow_first_person_scene.json）
//   F              播放提示音（同时脚本会打印日志）
//   ESC            关闭面板 → 释放鼠标 → 退出
// 退出码：验证层上报 error 时为 1，干净退出为 0（可用于自动化检查）。

#include <ow/asset/asset_manager.hpp>
#include <ow/audio/audio.hpp>
#include <ow/debug/overlay.hpp>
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
#include <ow/plugin/plugin.hpp>
#include <ow/physics/world.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>
#include <ow/scene/serialize.hpp>
#include <ow/script/script_engine.hpp>
#include <ow_engine.hpp>

#include "physics_body.hpp"
#include "physics_query.hpp"
#include "spin_component.hpp"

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
            std::printf("用法：ow_first_person [--frames N] [--no-validation]\n");
            std::exit(0);
        }
    }
    return options;
}

std::string assetPath(std::string_view relative) {
    return std::format("{}/{}", OW_ASSET_DIR, relative);
}

// 材质工厂：减少场景搭建样板
std::shared_ptr<ow::gfx::Material> makeMaterial(std::shared_ptr<ow::gfx::Texture> albedo,
                                                const glm::vec3& base_color, float specular,
                                                float shininess, float alpha = 1.0f,
                                                const glm::vec2& uv_scale = {1.0f, 1.0f}) {
    auto material = std::make_shared<ow::gfx::Material>();
    material->albedo_ = std::move(albedo);
    material->base_color_ = base_color;
    material->specular_ = specular;
    material->shininess_ = shininess;
    material->alpha_ = alpha;
    material->uv_scale_ = uv_scale;
    return material;
}

} // namespace

int main(int argc, char** argv) {
    const Options options = parseOptions(argc, argv);

    // 1. 初始化引擎（平台层）
    ow::gfx::Platform platform;

    // 2. 创建窗口与渲染后端（当前唯一后端：Vulkan）
    ow::gfx::Window window("OverWriteEngine 第一人称", 1280, 720);
    const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = options.validation,
    });
    device->setClearColor({.red_ = 0.055f, .green_ = 0.065f, .blue_ = 0.095f, .alpha_ = 1.0f});

    // 3. 创建虚拟摄像机（人眼高度，初始注视 +Z）
    ow::gfx::Camera camera;
    camera.setPerspective(60.0f, 0.1f, 200.0f);
    camera.setPosition({0.0f, 1.7f, 0.0f});
    camera.bindToWindow(window);

    // 4. 资产：纹理 → 材质 → 网格；全部登记进 AssetManager（场景存读按名字解析）
    ow::asset::AssetManager assets;
    const auto tiles_texture = ow::gfx::Texture::load(*device, assetPath("tiles.png"));
    const auto brick_texture = ow::gfx::Texture::load(*device, assetPath("brick.png"));
    const auto metal_texture = ow::gfx::Texture::load(*device, assetPath("metal.png"));

    const auto ground_mesh = ow::gfx::Mesh::createPlane(*device, 40.0f);
    const auto cube_mesh = ow::gfx::Mesh::createCube(*device);
    const auto sphere_mesh = ow::gfx::Mesh::createSphere(*device, 0.5f, 48, 24);
    const auto torus_mesh = ow::gfx::Mesh::loadObj(*device, assetPath("torus.obj"));

    const auto tiles_material =
        makeMaterial(tiles_texture, glm::vec3{1.0f}, 0.10f, 24.0f, 1.0f, {10.0f, 10.0f});
    const auto brick_material = makeMaterial(brick_texture, glm::vec3{1.0f}, 0.08f, 16.0f);
    const auto metal_material = makeMaterial(metal_texture, glm::vec3{0.85f, 0.90f, 1.0f}, 1.1f,
                                             96.0f);
    const auto glass_material =
        makeMaterial(nullptr, glm::vec3{0.35f, 0.72f, 0.95f}, 1.2f, 128.0f, 0.34f);

    assets.add("ground", ground_mesh);
    assets.add("cube", cube_mesh);
    assets.add("sphere", sphere_mesh);
    assets.add("torus", torus_mesh);
    assets.add("tiles", tiles_material);
    assets.add("brick", brick_material);
    assets.add("metal", metal_material);
    assets.add("glass", glass_material);

    // 5. 场景：地面 + 物理立方体 + 旋转环面 + 透明球 + 脚本控制立方体
    ow::scene::Scene scene;

    const auto ground = scene.createEntity();
    {
        auto* entity = scene.getEntity(ground);
        entity->add<ow::gfx::MeshComponent>(ground_mesh, tiles_material, "ground", "tiles");
    }

    const glm::vec3 cube_positions[] = {
        {-3.0f, 4.0f, 4.0f},  {3.0f, 6.5f, 4.0f},  {-5.0f, 0.5f, 9.0f},  {5.0f, 0.5f, 9.0f},
        {-2.0f, 0.5f, 14.0f}, {2.0f, 0.5f, 14.0f}, {-7.0f, 0.5f, 16.0f}, {7.0f, 0.5f, 16.0f},
    };
    for (const glm::vec3& position : cube_positions) {
        const auto handle = scene.createEntity();
        auto* entity = scene.getEntity(handle);
        entity->add<ow::gfx::MeshComponent>(cube_mesh, brick_material, "cube", "brick");
        entity->transform().position_ = position;
        (void)entity->add<physics_plugin::RigidBody>();
    }

    // 中心环面：旋转插件驱动（不参与物理）
    const auto spinning = scene.createEntity();
    {
        auto* entity = scene.getEntity(spinning);
        entity->add<ow::gfx::MeshComponent>(torus_mesh, metal_material, "torus", "metal");
        entity->transform().position_ = {0.0f, 1.6f, 9.0f};
        entity->transform().scale_ = {1.3f, 1.3f, 1.3f};
        entity->transform().rotation_ = glm::angleAxis(glm::radians(25.0f), glm::vec3(1, 0, 0));
        auto& spin = entity->add<spin_plugin::SpinComponent>();
        spin.angular_velocity_ = {0.15f, 0.9f, 0.25f};
    }

    // 透明球：演示 alpha 混合（透明 pass 按距离排序、双面、不写深度）
    const auto glass_ball = scene.createEntity();
    {
        auto* entity = scene.getEntity(glass_ball);
        entity->add<ow::gfx::MeshComponent>(sphere_mesh, glass_material, "sphere", "glass");
        entity->transform().position_ = {-4.0f, 1.4f, 11.0f};
        entity->transform().scale_ = {2.2f, 2.2f, 2.2f};
    }

    // 脚本立方体：Lua 每帧修改它的位置与朝向
    const auto script_cube = scene.createEntity();
    {
        auto* entity = scene.getEntity(script_cube);
        entity->add<ow::gfx::MeshComponent>(cube_mesh, brick_material, "cube", "brick");
        entity->transform().position_ = {4.0f, 1.4f, 11.0f};
        entity->transform().scale_ = {0.8f, 0.8f, 0.8f};
    }

    ow::gfx::Renderer renderer(*device, OW_SHADER_DIR);
    renderer.setSunDirection(glm::normalize(glm::vec3{-0.4f, 1.0f, 0.35f}));
    renderer.setSunColor({1.0f, 0.95f, 0.86f}, 1.2f);
    renderer.setAmbient({0.17f, 0.20f, 0.26f});

    // 6. 调试 UI（Vulkan 后端专用；失败时降级为无面板）
    std::unique_ptr<ow::debug::DebugOverlay> overlay;
    try {
        overlay = std::make_unique<ow::debug::DebugOverlay>(*device, window);
        overlay->setVisible(false);
    } catch (const std::exception& error) {
        OW_LOG_WARN("调试面板不可用：{}", error.what());
    }

    // 7. 音频（无声设备时降级为静音，不影响主流程）
    std::unique_ptr<ow::audio::AudioEngine> audio;
    try {
        audio = std::make_unique<ow::audio::AudioEngine>();
        audio->setMasterVolume(0.6f);
    } catch (const std::exception& error) {
        OW_LOG_WARN("音频不可用：{}", error.what());
    }

    // 8. 脚本：绑定场景/输入/资产，加载示例脚本
    ow::input::Input input;
    ow::script::ScriptEngine scripts;
    scripts.bindScene(scene);
    scripts.bindInput(input);
    scripts.bindAssets(assets);
    scripts.setEntityHandle("script_cube", script_cube);
    if (!scripts.runFile(assetPath("scripts/demo.lua"))) {
        OW_LOG_ERROR("示例脚本加载失败：{}", scripts.lastError());
    }

    OW_LOG_INFO("引擎启动完成：OverWriteEngine {}（{} 个实体）", ow::version(),
                scene.entityCount());

    // 场景存读：只保存数据，加载后从 AssetManager 解析网格/材质
    const std::string scene_path = "/tmp/ow_first_person_scene.json";
    ow::gfx::RendererStats last_stats{};
    const auto save_scene = [&]() {
        try {
            ow::scene::saveSceneFile(scene, scene_path);
        } catch (const std::exception& error) {
            OW_LOG_ERROR("场景保存失败：{}", error.what());
        }
    };
    const auto load_scene = [&]() {
        try {
            ow::scene::loadSceneFile(scene, scene_path);
            ow::gfx::resolveSceneAssets(scene, assets, *device);
        } catch (const std::exception& error) {
            OW_LOG_ERROR("场景加载失败：{}", error.what());
        }
    };

    if (overlay) {
        overlay->setPanel([&]() {
            ImGui::Text("摄像机 %.2f, %.2f, %.2f", camera.position().x, camera.position().y,
                        camera.position().z);
            ImGui::SeparatorText("光照");
            static float sun[3] = {-0.4f, 1.0f, 0.35f};
            if (ImGui::SliderFloat3("太阳方向", sun, -1.0f, 1.0f)) {
                renderer.setSunDirection({sun[0], sun[1], sun[2]});
            }
            float intensity = renderer.sunIntensity();
            if (ImGui::SliderFloat("太阳强度", &intensity, 0.0f, 3.0f)) {
                renderer.setSunColor(renderer.sunColor(), intensity);
            }
            static float ambient[3] = {0.17f, 0.20f, 0.26f};
            if (ImGui::ColorEdit3("环境光", ambient)) {
                renderer.setAmbient({ambient[0], ambient[1], ambient[2]});
            }
            ImGui::SeparatorText("场景");
            if (ImGui::Button("保存 (F5)")) {
                save_scene();
            }
            ImGui::SameLine();
            if (ImGui::Button("加载 (F9)")) {
                load_scene();
            }
            ImGui::Text("实体 %zu，draw calls %u", scene.entityCount(),
                        last_stats.draw_calls_);
            ImGui::SeparatorText("脚本");
            ImGui::Text("回调 %zu，错误 %zu", scripts.updateCallbackCount(),
                        scripts.errorCount());
            if (audio) {
                ImGui::SeparatorText("声音");
                float volume = audio->masterVolume();
                if (ImGui::SliderFloat("主音量", &volume, 0.0f, 1.0f)) {
                    audio->setMasterVolume(volume);
                }
            }
        });
    }

    // 9. 主循环
    ow::physics::World physics_world;
    ow::plugin::Context plugin_context{
        .scene = &scene,
        .camera = &camera,
        .window = &window,
        .device = device.get(),
        .renderer = &renderer,
        .input = &input,
        .physics = &physics_world,
    };
    ow::plugin::PluginHost plugins(plugin_context);
    plugins.start();

    const auto start_time = std::chrono::steady_clock::now();
    auto fps_window_start = start_time;
    int frames_since_log = 0;
    int frame = 0;

    glm::vec3 camera_position{0.0f, 1.7f, 0.0f};
    float camera_yaw = 0.0f;
    float camera_pitch = 0.0f;
    float camera_fov = 60.0f;
    float smoothed_fps = 60.0f;
    float last_seconds = 0.0f;

    while (!window.closeRequested()) {
        input.beginFrame();
        ow::gfx::WindowEvent event;
        while (window.pollEvent(event)) {
            input.processEvent(event);
        }

        // 调试面板可见时键盘/鼠标归 UI，ESC 先关面板
        const bool gui_keyboard = overlay && (overlay->visible() || overlay->wantsKeyboard());
        if (overlay && input.keyPressed(ow::input::Key::F1)) {
            overlay->toggleVisible();
            if (overlay->visible()) {
                window.setRelativeMouseMode(false);
            }
        }
        // 全局快捷键不受 ImGui 键盘捕获影响（避免面板悬停时功能失效）
        if (input.keyPressed(ow::input::Key::Escape)) {
            if (overlay && overlay->visible()) {
                overlay->setVisible(false);
            } else if (window.relativeMouseMode()) {
                window.setRelativeMouseMode(false);
            } else {
                window.requestClose();
            }
        }
        if (input.keyPressed(ow::input::Key::F5)) {
            save_scene();
        }
        if (input.keyPressed(ow::input::Key::F9)) {
            load_scene();
        }
        if (input.keyPressed(ow::input::Key::F) && audio) {
            audio->playOneShot(assetPath("blip.wav"));
        }
        // 左键点击窗口：进入第一人称鼠标捕获（面板可见或鼠标在 UI 上时不抢）
        const bool gui_mouse = overlay && overlay->wantsMouse();
        if (!window.relativeMouseMode() && !gui_mouse && !(overlay && overlay->visible()) &&
            input.mouseButtonPressed(ow::input::MouseButton::Left)) {
            window.setRelativeMouseMode(true);
        }
        if (window.closeRequested()) {
            break;
        }

        // 帧时间
        const auto now_time = std::chrono::steady_clock::now();
        const float seconds = std::chrono::duration<float>(now_time - start_time).count();
        float delta_seconds = seconds - last_seconds;
        last_seconds = seconds;
        delta_seconds = std::clamp(delta_seconds, 0.0f, 0.1f);  // 断点/加载后的长帧夹紧

        // 插件与脚本更新
        plugins.update(delta_seconds);
        scripts.update(delta_seconds);

        // 视角：仅在鼠标捕获状态下跟随鼠标
        if (window.relativeMouseMode()) {
            camera_yaw += input.mouseDelta().x * 0.0025f;   // 鼠标右移 → 右转
            camera_pitch -= input.mouseDelta().y * 0.0025f; // 鼠标下移 → 俯视
        }
        camera_pitch = std::clamp(camera_pitch, -1.55f, 1.55f);

        const glm::vec3 forward{std::cos(camera_pitch) * std::sin(camera_yaw),
                                std::sin(camera_pitch),
                                std::cos(camera_pitch) * std::cos(camera_yaw)};
        const glm::vec3 forward_flat =
            glm::normalize(glm::vec3{std::sin(camera_yaw), 0.0f, std::cos(camera_yaw)});
        // 屏幕右方向 = cross(forward, up)（GLM lookAt 的右轴；+Z 朝向时为 -X）
        const glm::vec3 right_flat =
            glm::cross(forward_flat, glm::vec3{0.0f, 1.0f, 0.0f});

        glm::vec3 move{0.0f};
        if (!gui_keyboard) {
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
        }
        float speed = 5.0f;
        if (input.keyDown(ow::input::Key::LeftShift)) {
            speed *= 3.0f;
        }
        constexpr float CAMERA_RADIUS = 0.35f;
        if (glm::length(move) > 0.0f) {
            const glm::vec3 delta = glm::normalize(move) * speed * delta_seconds;
            if (!physics_plugin::overlapSphere(
                    {camera_position.x + delta.x, camera_position.y, camera_position.z},
                    CAMERA_RADIUS)) {
                camera_position.x += delta.x;
            }
            if (!physics_plugin::overlapSphere(
                    {camera_position.x, camera_position.y, camera_position.z + delta.z},
                    CAMERA_RADIUS)) {
                camera_position.z += delta.z;
            }
            if (!physics_plugin::overlapSphere(
                    {camera_position.x, camera_position.y + delta.y, camera_position.z},
                    CAMERA_RADIUS)) {
                camera_position.y += delta.y;
            }
        }
        camera_position.y = std::max(camera_position.y, 0.2f);

        camera_fov -= input.wheelDelta() * 2.0f;
        camera_fov = std::clamp(camera_fov, 25.0f, 90.0f);

        camera.setPosition(camera_position);
        camera.setTarget(camera_position + forward);
        camera.setPerspective(camera_fov, 0.1f, 200.0f);

        // 10. 渲染（调试面板在场景之后绘制，覆盖在最上层）
        if (!device->beginFrame()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            continue;
        }
        renderer.prepareClusterCulling(device->commandList(), scene, camera);
        device->beginSwapchainPass();
        if (overlay) {
            overlay->beginFrame();
        }
        const ow::gfx::RendererStats stats =
            renderer.render(device->commandList(), device->extent(), scene, camera);
        last_stats = stats;
        if (overlay) {
            const float instant_fps =
                delta_seconds > 1e-5f ? 1.0f / delta_seconds : 0.0f;
            smoothed_fps = smoothed_fps * 0.9f + instant_fps * 0.1f;
            overlay->setStats({.fps_ = smoothed_fps,
                               .frame_ms_ = delta_seconds * 1000.0f,
                               .draw_calls_ = stats.draw_calls_,
                               .entity_count_ = static_cast<std::uint32_t>(scene.entityCount())});
            overlay->endFrame(device->commandList());
        }
        device->endSwapchainPass();
        device->endFrame();

        ++frame;
        ++frames_since_log;
        const auto now = std::chrono::steady_clock::now();
        const float elapsed = std::chrono::duration<float>(now - fps_window_start).count();
        if (elapsed >= 1.0f) {
            OW_LOG_INFO("FPS {:.1f}（分辨率 {}x{}，实体 {}，draw {}）",
                        frames_since_log / elapsed, device->extent().width_,
                        device->extent().height_, scene.entityCount(), stats.draw_calls_);
            fps_window_start = now;
            frames_since_log = 0;
        }

        if (options.frames > 0 && frame >= options.frames) {
            break;
        }
    }

    // 退出：UI → 插件 → 脚本 → 设备（脚本在场景之前销毁，句柄不悬垂）
    overlay.reset();
    plugins.stop();
    device->waitIdle();

    const std::uint32_t validation_errors = device->validationErrorCount();
    if (validation_errors > 0) {
        OW_LOG_ERROR("验证层上报 {} 条错误", validation_errors);
        return 1;
    }
    OW_LOG_INFO("干净退出：本次共渲染 {} 帧", frame);
    return 0;
}
