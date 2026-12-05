// OW 射击场：用引擎现有能力搭的小 demo 游戏。
// 玩法：第一人称角色，左键发射无重力重球，把平台上的 6 个瓶子全部撞倒。
//   弹药 10 发；每倒一个 +100，全部击倒 +500；R 重置。
// 展示项：角色控制器（CharacterVirtual）、刚体/平台、SPH 水池、音频、Lua 装饰脚本、
//         调试面板与常驻 HUD、ImGui 准星。
// 运行：ow_shooter [--frames N] [--no-validation]
// 操作：左键点击窗口捕获鼠标；左键发射；WASD 移动；Space 跳跃；Shift 冲刺；
//       F1 调试面板；R 重置；F 提示；ESC 释放鼠标/退出。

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
#include <ow/physics/world.hpp>
#include <ow/plugin/plugin.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>
#include <ow/script/script_engine.hpp>
#include <ow_engine.hpp>

#include "character_body.hpp"
#include "physics_body.hpp"
#include "water_component.hpp"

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
            std::printf("用法：ow_shooter [--frames N] [--no-validation]\n");
            std::exit(0);
        }
    }
    return options;
}

std::string assetPath(std::string_view relative) {
    return std::format("{}/{}", OW_ASSET_DIR, relative);
}

// 瓶子：记录初始位姿用于计分；knocked 后不再参与判定
struct Bottle {
    ow::life::Handle<ow::scene::Entity> handle_{};
    glm::vec3 initial_position_{0.0f};
    glm::quat initial_rotation_{1.0f, 0.0f, 0.0f, 0.0f};
    bool knocked_ = false;
};

struct GameState {
    std::vector<Bottle> bottles_;
    std::vector<ow::life::Handle<ow::scene::Entity>> balls_;
    int score_ = 0;
    int ammo_ = 10;
    bool round_done_ = false;
    float cooldown_ = 0.0f;
    ow::life::Handle<ow::scene::Entity> buoy_{};
};

} // namespace

int main(int argc, char** argv) {
    const Options options = parseOptions(argc, argv);

    ow::gfx::Platform platform;
    ow::gfx::Window window("OverWriteEngine 射击场", 1280, 720);
    const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = options.validation,
    });
    device->setClearColor({.red_ = 0.045f, .green_ = 0.055f, .blue_ = 0.075f, .alpha_ = 1.0f});

    ow::gfx::Camera camera;
    camera.setPerspective(70.0f, 0.1f, 200.0f);
    camera.bindToWindow(window);

    // ===== 资产 =====
    ow::asset::AssetManager assets;
    const auto tiles_texture = ow::gfx::Texture::load(*device, assetPath("tiles.png"));
    const auto brick_texture = ow::gfx::Texture::load(*device, assetPath("brick.png"));
    const auto metal_texture = ow::gfx::Texture::load(*device, assetPath("metal.png"));

    const auto ground_mesh = ow::gfx::Mesh::createPlane(*device, 40.0f);
    const auto cube_mesh = ow::gfx::Mesh::createCube(*device);
    const auto sphere_mesh = ow::gfx::Mesh::createSphere(*device, 0.5f, 24, 12);

    const auto floor_material = std::make_shared<ow::gfx::Material>();
    floor_material->albedo_ = tiles_texture;
    floor_material->specular_ = 0.1f;
    floor_material->shininess_ = 24.0f;
    floor_material->uv_scale_ = {10.0f, 10.0f};

    const auto brick_material = std::make_shared<ow::gfx::Material>();
    brick_material->albedo_ = brick_texture;
    brick_material->specular_ = 0.12f;
    brick_material->shininess_ = 20.0f;

    const auto metal_material = std::make_shared<ow::gfx::Material>();
    metal_material->albedo_ = metal_texture;
    metal_material->base_color_ = {0.85f, 0.9f, 1.0f};
    metal_material->specular_ = 1.1f;
    metal_material->shininess_ = 96.0f;

    const auto lamp_material = std::make_shared<ow::gfx::Material>();
    lamp_material->albedo_ = metal_texture;
    lamp_material->base_color_ = {2.6f, 1.4f, 0.35f};
    lamp_material->specular_ = 1.5f;
    lamp_material->shininess_ = 160.0f;

    // ===== 静态场景 =====
    ow::scene::Scene scene;

    const auto ground = scene.createEntity();
    scene.getEntity(ground)->add<ow::gfx::MeshComponent>(ground_mesh, floor_material, "ground",
                                                         "floor");

    const auto add_static_box = [&](const glm::vec3& position, const glm::vec3& scale,
                                    const std::shared_ptr<ow::gfx::Material>& material) {
        const auto handle = scene.createEntity();
        auto* entity = scene.getEntity(handle);
        entity->transform().position_ = position;
        entity->transform().scale_ = scale;
        entity->add<ow::gfx::MeshComponent>(cube_mesh, material, "cube", "metal");
        auto& body = entity->add<physics_plugin::RigidBody>();
        body.dynamic_ = false;
        body.half_extent_ = scale * 0.5f;
        return handle;
    };

    // 靶台与后墙
    add_static_box({0.0f, 0.5f, 10.0f}, {6.0f, 1.0f, 1.2f}, metal_material);
    add_static_box({0.0f, 2.0f, 14.0f}, {12.0f, 4.0f, 0.4f}, brick_material);

    // 水池（装饰 + 玩家不可进入，池壁是静态刚体）
    constexpr glm::vec3 POOL_CENTER{4.3f, 0.0f, 9.8f};
    constexpr float POOL_INNER = 1.05f;
    constexpr float POOL_WALL_HEIGHT = 0.3f;
    add_static_box({POOL_CENTER.x, POOL_WALL_HEIGHT * 0.5f, POOL_CENTER.z + POOL_INNER + 0.08f},
                   {POOL_INNER * 2.0f + 0.32f, POOL_WALL_HEIGHT, 0.16f}, metal_material);
    add_static_box({POOL_CENTER.x, POOL_WALL_HEIGHT * 0.5f, POOL_CENTER.z - POOL_INNER - 0.08f},
                   {POOL_INNER * 2.0f + 0.32f, POOL_WALL_HEIGHT, 0.16f}, metal_material);
    add_static_box({POOL_CENTER.x + POOL_INNER + 0.08f, POOL_WALL_HEIGHT * 0.5f, POOL_CENTER.z},
                   {0.16f, POOL_WALL_HEIGHT, POOL_INNER * 2.0f}, metal_material);
    add_static_box({POOL_CENTER.x - POOL_INNER - 0.08f, POOL_WALL_HEIGHT * 0.5f, POOL_CENTER.z},
                   {0.16f, POOL_WALL_HEIGHT, POOL_INNER * 2.0f}, metal_material);

    const auto water_entity = scene.createEntity();
    auto& water = scene.getEntity(water_entity)->add<water_plugin::Water>();
    water.spawn_center_ = {POOL_CENTER.x, 1.05f, POOL_CENTER.z};
    water.particles_per_axis_ = 10;
    water.boundary_extent_ = 1.02f;
    water.kernel_radius_ = 0.22f;
    water.solver_iterations_ = 2;
    water.viscosity_ = 0.12f;
    water.field_extent_xz_ = 2.5f;
    water.field_cells_xz_ = 32;
    water.field_cells_y_ = 14;
    water.field_extent_y_ = 1.3f;
    water.iso_threshold_ = 0.55f;

    // 警示灯（Lua 每帧旋转）
    const auto warning_lamp = scene.createEntity();
    {
        auto* entity = scene.getEntity(warning_lamp);
        entity->transform().position_ = {0.0f, 5.0f, 8.0f};
        entity->transform().scale_ = glm::vec3(0.5f);
        entity->add<ow::gfx::MeshComponent>(cube_mesh, lamp_material, "cube", "lamp");
    }

    // ===== 物理世界与插件 =====
    ow::physics::World physics_world;
    ow::input::Input input;
    ow::gfx::Renderer renderer(*device, OW_SHADER_DIR);
    renderer.setSunDirection(glm::normalize(glm::vec3{-0.35f, 0.9f, 0.4f}));
    renderer.setSunColor({1.0f, 0.95f, 0.87f}, 1.2f);
    renderer.setAmbient({0.16f, 0.19f, 0.25f});

    ow::plugin::Context plugin_context{};
    plugin_context.scene = &scene;
    plugin_context.camera = &camera;
    plugin_context.window = &window;
    plugin_context.device = device.get();
    plugin_context.renderer = &renderer;
    plugin_context.input = &input;
    plugin_context.physics = &physics_world;
    ow::plugin::PluginHost plugins(plugin_context);

    // ===== 玩家角色 =====
    const auto player = scene.createEntity();
    {
        auto* entity = scene.getEntity(player);
        entity->transform().position_ = {0.0f, 0.0f, 2.0f};
        auto& character = entity->add<physics_plugin::CharacterBody>();
        character.radius_ = 0.32f;
        character.height_ = 1.7f;
        character.jump_speed_ = 4.6f;
    }

    // ===== 音频 =====
    std::unique_ptr<ow::audio::AudioEngine> audio;
    try {
        audio = std::make_unique<ow::audio::AudioEngine>();
        audio->setMasterVolume(0.65f);
    } catch (const std::exception& error) {
        OW_LOG_WARN("音频不可用：{}", error.what());
    }

    // ===== 脚本（警示灯装饰 + 提示） =====
    ow::script::ScriptEngine scripts;
    scripts.bindScene(scene);
    scripts.bindInput(input);
    scripts.setEntityHandle("warning_lamp", warning_lamp);
    if (!scripts.runFile(assetPath("scripts/shooter.lua"))) {
        OW_LOG_ERROR("脚本加载失败：{}", scripts.lastError());
    }

    // ===== 调试 UI / HUD =====
    std::unique_ptr<ow::debug::DebugOverlay> overlay;
    try {
        overlay = std::make_unique<ow::debug::DebugOverlay>(*device, window);
        overlay->setVisible(false);
    } catch (const std::exception& error) {
        OW_LOG_WARN("调试 UI 不可用：{}", error.what());
    }

    // ===== 游戏状态与重置 =====
    GameState game;
    float launch_speed = 30.0f;

    const auto spawnBottle = [&](float x, float z) {
        const auto handle = scene.createEntity();
        auto* entity = scene.getEntity(handle);
        entity->transform().position_ = {x, 1.46f, z};  // 平台顶 y=1 + 半高 0.46
        entity->transform().scale_ = {0.22f, 0.92f, 0.22f};
        entity->add<ow::gfx::MeshComponent>(sphere_mesh, brick_material, "sphere", "brick");
        auto& body = entity->add<physics_plugin::RigidBody>();
        body.shape_ = physics_plugin::RigidBody::Shape::Capsule;
        body.radius_ = 0.11f;
        body.half_height_ = 0.35f;
        body.restitution_ = 0.1f;
        body.friction_ = 0.6f;
        game.bottles_.push_back(
            Bottle{handle, entity->transform().position_, entity->transform().rotation_, false});
    };

    // 水池浮标：从空中落入池中，靠浮力浮在水面（展示水-刚体交互）
    const auto spawnBuoy = [&]() {
        const auto handle = scene.createEntity();
        auto* entity = scene.getEntity(handle);
        entity->transform().position_ = {POOL_CENTER.x, 2.2f, POOL_CENTER.z};
        entity->transform().scale_ = glm::vec3(0.24f);
        entity->add<ow::gfx::MeshComponent>(sphere_mesh, metal_material, "sphere", "metal");
        auto& body = entity->add<physics_plugin::RigidBody>();
        body.shape_ = physics_plugin::RigidBody::Shape::Sphere;
        body.radius_ = 0.12f;
        body.restitution_ = 0.2f;
        game.buoy_ = handle;
    };

    const auto resetRound = [&]() {
        for (const Bottle& bottle : game.bottles_) {
            scene.destroyEntity(bottle.handle_);
        }
        for (const auto& ball : game.balls_) {
            scene.destroyEntity(ball);
        }
        game.bottles_.clear();
        game.balls_.clear();
        game.score_ = 0;
        game.ammo_ = 10;
        game.round_done_ = false;
        game.cooldown_ = 0.0f;

        if (game.buoy_.generation != 0) {
            scene.destroyEntity(game.buoy_);
            game.buoy_ = {};
        }
        spawnBuoy();

        for (int row = 0; row < 2; ++row) {
            for (int column = 0; column < 3; ++column) {
                // 两排交错，后排不被前排完全遮挡
                const float x = (static_cast<float>(column) - 1.0f) * 1.6f +
                                (row == 1 ? 0.8f : 0.0f);
                spawnBottle(x, 9.7f + static_cast<float>(row) * 0.7f);
            }
        }
        OW_LOG_INFO("回合重置：{} 个瓶子，{} 发弹药", game.bottles_.size(), game.ammo_);
    };

    resetRound();
    plugins.start();

    const auto spawnBall = [&](const glm::vec3& position, const glm::vec3& velocity) {
        const auto handle = scene.createEntity();
        auto* entity = scene.getEntity(handle);
        entity->transform().position_ = position;
        entity->transform().scale_ = glm::vec3(0.24f);
        entity->add<ow::gfx::MeshComponent>(sphere_mesh, metal_material, "sphere", "metal");
        auto& body = entity->add<physics_plugin::RigidBody>();
        body.shape_ = physics_plugin::RigidBody::Shape::Sphere;
        body.radius_ = 0.12f;
        body.gravity_ = false;  // 直线飞行，手感更接近射击
        body.restitution_ = 0.25f;
        body.initial_velocity_ = velocity;
        game.balls_.push_back(handle);
        if (game.balls_.size() > 12) {
            scene.destroyEntity(game.balls_.front());
            game.balls_.erase(game.balls_.begin());
        }
    };

    if (overlay) {
        overlay->setPanel([&]() {
            ImGui::Text("得分 %d", game.score_);
            ImGui::Text("弹药 %d / 10", game.ammo_);
            ImGui::Text("瓶子 %d / %zu", static_cast<int>(std::count_if(
                                             game.bottles_.begin(), game.bottles_.end(),
                                             [](const Bottle& bottle) { return bottle.knocked_; })),
                        game.bottles_.size());
            ImGui::SeparatorText("手感");
            ImGui::SliderFloat("发射初速", &launch_speed, 15.0f, 45.0f, "%.0f m/s");
            if (audio) {
                float volume = audio->masterVolume();
                if (ImGui::SliderFloat("主音量", &volume, 0.0f, 1.0f)) {
                    audio->setMasterVolume(volume);
                }
            }
            ImGui::SeparatorText("操作");
            ImGui::BulletText("左键发射（需先捕获鼠标）");
            ImGui::BulletText("WASD / Space / Shift");
            ImGui::BulletText("R 重置 / F1 关闭面板 / ESC");
            ImGui::BulletText("水池会托起落水物体（浮力 + 入水波纹）");
            if (ImGui::Button("重置回合 (R)")) {
                resetRound();
            }
        });

        overlay->setHud([&]() {
            const ImVec2 display = ImGui::GetIO().DisplaySize;
            auto* draw = ImGui::GetBackgroundDrawList();
            const int knocked = static_cast<int>(std::count_if(
                game.bottles_.begin(), game.bottles_.end(),
                [](const Bottle& bottle) { return bottle.knocked_; }));
            char text[160];
            std::snprintf(text, sizeof(text), "得分 %d    弹药 %d/10    瓶子 %d/%zu", game.score_,
                          game.ammo_, knocked, game.bottles_.size());
            draw->AddText({20.0f, 18.0f}, IM_COL32(255, 255, 255, 235), text);

            if (window.relativeMouseMode()) {
                const glm::vec2 center{display.x * 0.5f, display.y * 0.5f};
                const ImU32 color = IM_COL32(255, 255, 255, 200);
                draw->AddLine({center.x - 9.0f, center.y}, {center.x + 9.0f, center.y}, color,
                              1.5f);
                draw->AddLine({center.x, center.y - 9.0f}, {center.x, center.y + 9.0f}, color,
                              1.5f);
                draw->AddCircle({center.x, center.y}, 2.0f, color, 12, 1.0f);
            } else {
                draw->AddText({display.x * 0.5f - 120.0f, display.y * 0.5f + 40.0f},
                              IM_COL32(255, 255, 255, 210), "点击窗口捕获鼠标");
            }

            if (game.round_done_) {
                draw->AddText({display.x * 0.5f - 120.0f, display.y * 0.5f - 20.0f},
                              IM_COL32(120, 255, 160, 235), "全部击倒！按 R 重新开始");
            } else if (game.ammo_ <= 0) {
                draw->AddText({display.x * 0.5f - 100.0f, display.y * 0.5f - 20.0f},
                              IM_COL32(255, 180, 90, 235), "弹药耗尽：按 R 重置");
            }
        });
    }

    const auto start_time = std::chrono::steady_clock::now();
    auto last_time = start_time;
    auto fps_window = start_time;
    int frames_since_log = 0;
    int frame = 0;
    float camera_yaw = 0.0f;
    float camera_pitch = 0.0f;
    glm::vec3 player_position{0.0f, 0.0f, 2.0f};

    while (!window.closeRequested()) {
        input.beginFrame();
        ow::gfx::WindowEvent event;
        while (window.pollEvent(event)) {
            input.processEvent(event);
        }

        // 全局快捷键
        if (overlay && input.keyPressed(ow::input::Key::F1)) {
            overlay->toggleVisible();
            if (overlay->visible()) {
                window.setRelativeMouseMode(false);
            }
        }
        if (input.keyPressed(ow::input::Key::Escape)) {
            if (overlay && overlay->visible()) {
                overlay->setVisible(false);
            } else if (window.relativeMouseMode()) {
                window.setRelativeMouseMode(false);
            } else {
                window.requestClose();
            }
        }
        if (input.keyPressed(ow::input::Key::R)) {
            resetRound();
        }

        // 点击捕获鼠标（面板可见或鼠标在 UI 上时不抢）
        const bool gui_mouse = overlay && overlay->wantsMouse();
        bool just_captured = false;
        if (!window.relativeMouseMode() && !gui_mouse && !(overlay && overlay->visible()) &&
            input.mouseButtonPressed(ow::input::MouseButton::Left)) {
            window.setRelativeMouseMode(true);
            just_captured = true;
        }

        const auto now = std::chrono::steady_clock::now();
        float delta_seconds = std::chrono::duration<float>(now - last_time).count();
        last_time = now;
        delta_seconds = std::clamp(delta_seconds, 0.0f, 0.1f);

        if (window.relativeMouseMode()) {
            camera_yaw += input.mouseDelta().x * 0.0025f;
            camera_pitch -= input.mouseDelta().y * 0.0025f;
        }
        camera_pitch = std::clamp(camera_pitch, -1.5f, 1.5f);

        const glm::vec3 flat_forward{std::sin(camera_yaw), 0.0f, std::cos(camera_yaw)};
        const glm::vec3 flat_right = glm::cross(flat_forward, glm::vec3{0.0f, 1.0f, 0.0f});
        const glm::vec3 forward{std::cos(camera_pitch) * std::sin(camera_yaw),
                                std::sin(camera_pitch),
                                std::cos(camera_pitch) * std::cos(camera_yaw)};

        // 角色输入（面板打开时让位）
        auto* player_entity = scene.getEntity(player);
        auto* character = player_entity != nullptr
                              ? player_entity->get<physics_plugin::CharacterBody>()
                              : nullptr;
        if (character != nullptr) {
            glm::vec3 move{0.0f};
            if (!(overlay && overlay->visible())) {
                if (input.keyDown(ow::input::Key::W)) {
                    move += flat_forward;
                }
                if (input.keyDown(ow::input::Key::S)) {
                    move -= flat_forward;
                }
                if (input.keyDown(ow::input::Key::D)) {
                    move += flat_right;
                }
                if (input.keyDown(ow::input::Key::A)) {
                    move -= flat_right;
                }
                if (input.keyPressed(ow::input::Key::Space)) {
                    character->jump_requested_ = true;
                }
            }
            const float speed = input.keyDown(ow::input::Key::LeftShift) ? 6.5f : 4.5f;
            character->velocity_ =
                glm::length(move) > 0.0f ? glm::normalize(move) * speed : glm::vec3{0.0f};
        }

        // 发射
        game.cooldown_ = std::max(game.cooldown_ - delta_seconds, 0.0f);
        if (window.relativeMouseMode() && !just_captured && !gui_mouse &&
            input.mouseButtonPressed(ow::input::MouseButton::Left) && game.cooldown_ <= 0.0f &&
            game.ammo_ > 0 && !game.round_done_) {
            const glm::vec3 eye = player_position + glm::vec3{0.0f, 1.62f, 0.0f};
            const glm::vec3 spawn_position = eye + forward * 0.7f;
            const glm::vec3 velocity =
                forward * launch_speed + glm::vec3{character != nullptr ? character->velocity_.x : 0.0f,
                                                  0.0f,
                                                  character != nullptr ? character->velocity_.z : 0.0f};
            spawnBall(spawn_position, velocity);
            --game.ammo_;
            game.cooldown_ = 0.22f;
            if (audio) {
                audio->playOneShot(assetPath("shot.wav"));
            }
        }

        // 物理 / 脚本 / 回收
        plugins.update(delta_seconds);
        scene.collect();
        scripts.update(delta_seconds);

        // 计分：瓶子倾倒或离开初始位置
        int knocked_count = 0;
        for (Bottle& bottle : game.bottles_) {
            ow::scene::Entity* entity = scene.getEntity(bottle.handle_);
            if (entity == nullptr) {
                continue;
            }
            const glm::vec3 up = entity->transform().rotation_ * glm::vec3{0.0f, 1.0f, 0.0f};
            const float displacement =
                glm::length(entity->transform().position_ - bottle.initial_position_);
            if (!bottle.knocked_ && (up.y < 0.65f || displacement > 0.45f)) {
                bottle.knocked_ = true;
                game.score_ += 100;
                if (audio) {
                    audio->playOneShot(assetPath("hit.wav"));
                }
            }
            if (bottle.knocked_) {
                ++knocked_count;
            }
        }
        if (!game.round_done_ && knocked_count == static_cast<int>(game.bottles_.size()) &&
            !game.bottles_.empty()) {
            game.round_done_ = true;
            game.score_ += 500;
            OW_LOG_INFO("回合完成：全部瓶子击倒，得分 {}", game.score_);
            if (audio) {
                audio->playOneShot(assetPath("hit.wav"));
            }
        }

        // 相机跟随角色（脚底 + 眼高）
        if (player_entity != nullptr) {
            player_position = player_entity->transform().position_;
        }
        const glm::vec3 eye = player_position + glm::vec3{0.0f, 1.62f, 0.0f};
        camera.setPosition(eye);
        camera.setTarget(eye + forward);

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
        if (overlay) {
            const float elapsed = std::chrono::duration<float>(now - fps_window).count();
            overlay->setStats({.fps_ = elapsed > 0.0f ? frames_since_log / elapsed : 0.0f,
                               .frame_ms_ = delta_seconds * 1000.0f,
                               .draw_calls_ = stats.draw_calls_,
                               .entity_count_ = static_cast<std::uint32_t>(scene.entityCount())});
            overlay->endFrame(device->commandList());
        }
        device->endSwapchainPass();
        device->endFrame();

        ++frame;
        ++frames_since_log;
        const float elapsed = std::chrono::duration<float>(now - fps_window).count();
        if (elapsed >= 2.0f) {
            const ow::scene::Entity* buoy = scene.getEntity(game.buoy_);
            const glm::vec3 buoy_position =
                buoy != nullptr ? buoy->transform().position_ : glm::vec3{-999.0f};
            OW_LOG_INFO("FPS {:.1f}（实体 {}，draw {}，得分 {}，弹药 {}，浮标 {:.2f},{:.2f},{:.2f}，水面 {:.2f}）",
                        frames_since_log / elapsed, scene.entityCount(), stats.draw_calls_,
                        game.score_, game.ammo_, buoy_position.x, buoy_position.y,
                        buoy_position.z, water.surface_height_);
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
    OW_LOG_INFO("干净退出：共渲染 {} 帧，最终得分 {}", frame, game.score_);
    return 0;
}
