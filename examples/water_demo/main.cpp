// 水体 SPH 示例：PBF 粒子流体 + Surface Nets 等值面。
// 运行：ow_water_demo [--frames N] [--no-validation]
// 场景：瓷砖地面 + 石砌水池 + 1000 粒子水柱落入池中；相机缓慢环绕以便观察水面高光。
// 操作：ESC 退出；--frames N 用于冒烟验证。
// 退出码：验证层上报 error 时为 1，干净退出为 0。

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
#include <ow/physics/world.hpp>
#include <ow/plugin/plugin.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>
#include <ow_engine.hpp>

#include "water_component.hpp"

#include <glm/glm.hpp>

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
            std::printf("用法：ow_water_demo [--frames N] [--no-validation]\n");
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
    ow::gfx::Window window("OverWriteEngine 水体 SPH", 1280, 720);
    const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = options.validation,
    });
    device->setClearColor({.red_ = 0.055f, .green_ = 0.07f, .blue_ = 0.10f, .alpha_ = 1.0f});

    ow::gfx::Camera camera;
    camera.setPerspective(50.0f, 0.1f, 100.0f);
    camera.bindToWindow(window);

    ow::asset::AssetManager assets;
    const auto tiles_texture = ow::gfx::Texture::load(*device, assetPath("tiles.png"));
    const auto metal_texture = ow::gfx::Texture::load(*device, assetPath("metal.png"));

    const auto ground_mesh = ow::gfx::Mesh::createPlane(*device, 40.0f);
    const auto cube_mesh = ow::gfx::Mesh::createCube(*device);

    const auto tiles_material = std::make_shared<ow::gfx::Material>();
    tiles_material->albedo_ = tiles_texture;
    tiles_material->specular_ = 0.1f;
    tiles_material->shininess_ = 24.0f;
    tiles_material->uv_scale_ = {10.0f, 10.0f};

    const auto stone_material = std::make_shared<ow::gfx::Material>();
    stone_material->albedo_ = metal_texture;
    stone_material->base_color_ = {0.75f, 0.78f, 0.82f};
    stone_material->specular_ = 0.4f;
    stone_material->shininess_ = 48.0f;

    ow::scene::Scene scene;
    const auto ground = scene.createEntity();
    scene.getEntity(ground)->add<ow::gfx::MeshComponent>(ground_mesh, tiles_material, "ground",
                                                         "tiles");

    // 水池：池心 (0, 0, 4)，内边半宽 0.8，池壁高 0.8
    constexpr glm::vec3 POOL_CENTER{0.0f, 0.0f, 4.0f};
    constexpr float POOL_INNER = 0.8f;
    constexpr float WALL_HEIGHT = 0.8f;
    const auto add_wall = [&](const glm::vec3& position, const glm::vec3& scale) {
        const auto handle = scene.createEntity();
        auto* entity = scene.getEntity(handle);
        entity->transform().position_ = position;
        entity->transform().scale_ = scale;
        entity->add<ow::gfx::MeshComponent>(cube_mesh, stone_material, "cube", "stone");
    };
    add_wall({POOL_CENTER.x, WALL_HEIGHT * 0.5f, POOL_CENTER.z + POOL_INNER + 0.1f},
             {POOL_INNER * 2.0f + 0.4f, WALL_HEIGHT, 0.2f});
    add_wall({POOL_CENTER.x, WALL_HEIGHT * 0.5f, POOL_CENTER.z - POOL_INNER - 0.1f},
             {POOL_INNER * 2.0f + 0.4f, WALL_HEIGHT, 0.2f});
    add_wall({POOL_CENTER.x + POOL_INNER + 0.1f, WALL_HEIGHT * 0.5f, POOL_CENTER.z},
             {0.2f, WALL_HEIGHT, POOL_INNER * 2.0f});
    add_wall({POOL_CENTER.x - POOL_INNER - 0.1f, WALL_HEIGHT * 0.5f, POOL_CENTER.z},
             {0.2f, WALL_HEIGHT, POOL_INNER * 2.0f});

    // 水体：模拟坐标即世界坐标（实体保持在原点）
    const auto water_entity = scene.createEntity();
    auto& water = scene.getEntity(water_entity)->add<water_plugin::Water>();
    water.spawn_center_ = {POOL_CENTER.x, 1.15f, POOL_CENTER.z};
    water.particles_per_axis_ = 10;
    water.particle_spacing_ = 0.1f;
    water.boundary_extent_ = 0.78f;  // 池内边 0.8，留 2cm 间隙
    water.kernel_radius_ = 0.22f;
    water.solver_iterations_ = 2;
    water.viscosity_ = 0.12f;
    water.field_extent_xz_ = 2.0f;
    water.field_cells_xz_ = 32;
    water.field_cells_y_ = 14;
    water.field_extent_y_ = 1.2f;
    water.iso_threshold_ = 0.55f;

    // 物理世界：地面 + 池壁静态体，供角色游泳演示使用
    ow::physics::WorldDesc world_desc{};
    world_desc.create_ground_plane_ = true;
    world_desc.job_threads_ = 0;
    ow::physics::World physics_world(world_desc);
    const auto add_static_box = [&](glm::vec3 position, glm::vec3 half_extent) {
        ow::physics::BodyDesc desc{};
        desc.shape_.type_ = ow::physics::ShapeType::Box;
        desc.shape_.half_extent_ = half_extent;
        desc.position_ = position;
        desc.dynamic_ = false;
        return physics_world.createBody(desc);
    };
    add_static_box({POOL_CENTER.x, WALL_HEIGHT * 0.5f, POOL_CENTER.z + POOL_INNER + 0.1f},
                   {POOL_INNER + 0.2f, WALL_HEIGHT * 0.5f, 0.1f});
    add_static_box({POOL_CENTER.x, WALL_HEIGHT * 0.5f, POOL_CENTER.z - POOL_INNER - 0.1f},
                   {POOL_INNER + 0.2f, WALL_HEIGHT * 0.5f, 0.1f});
    add_static_box({POOL_CENTER.x + POOL_INNER + 0.1f, WALL_HEIGHT * 0.5f, POOL_CENTER.z},
                   {0.1f, WALL_HEIGHT * 0.5f, POOL_INNER + 0.2f});
    add_static_box({POOL_CENTER.x - POOL_INNER - 0.1f, WALL_HEIGHT * 0.5f, POOL_CENTER.z},
                   {0.1f, WALL_HEIGHT * 0.5f, POOL_INNER + 0.2f});

    // 游泳角色：脚底位置在池底，WASD 移动、Space 上浮、Ctrl 下潜
    ow::physics::CharacterDesc character_desc{};
    character_desc.position_ = {POOL_CENTER.x, 0.05f, POOL_CENTER.z};
    const std::unique_ptr<ow::physics::Character> character =
        physics_world.createCharacter(character_desc);
    const auto swimmer_entity = scene.createEntity();
    {
        auto* swimmer = scene.getEntity(swimmer_entity);
        swimmer->transform().scale_ = {0.5f, 1.2f, 0.5f};
        swimmer->add<ow::gfx::MeshComponent>(cube_mesh, stone_material, "cube", "swimmer");
    }

    ow::gfx::Renderer renderer(*device, OW_SHADER_DIR);
    renderer.setSunDirection(glm::normalize(glm::vec3{-0.3f, 0.85f, 0.45f}));
    renderer.setSunColor({1.0f, 0.96f, 0.9f}, 1.25f);
    renderer.setAmbient({0.16f, 0.20f, 0.26f});

    ow::input::Input input;
    ow::plugin::Context plugin_context{};
    plugin_context.scene = &scene;
    plugin_context.camera = &camera;
    plugin_context.window = &window;
    plugin_context.device = device.get();
    plugin_context.renderer = &renderer;
    plugin_context.input = &input;
    plugin_context.physics = &physics_world;
    ow::plugin::PluginHost plugins(plugin_context);
    plugins.start();

    const auto start_time = std::chrono::steady_clock::now();
    auto last_time = start_time;
    auto fps_window = start_time;
    int frames_since_log = 0;
    int frame = 0;
    float ripple_timer = 0.0f;
    float update_ms_sum = 0.0f;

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

        // 角色游泳：胸腔在水下时关闭重力并允许垂直移动，出水后恢复重力
        if (character != nullptr) {
            const glm::vec3 chest = character->position() + glm::vec3(0.0f, 0.9f, 0.0f);
            const bool swimming = water_plugin::isUnderwater(water, chest, 0.25f);
            character->setGravityScale(swimming ? 0.0f : 1.0f);
            glm::vec3 move{0.0f};
            if (input.keyDown(ow::input::Key::W)) {
                move.z -= 1.0f;
            }
            if (input.keyDown(ow::input::Key::S)) {
                move.z += 1.0f;
            }
            if (input.keyDown(ow::input::Key::A)) {
                move.x -= 1.0f;
            }
            if (input.keyDown(ow::input::Key::D)) {
                move.x += 1.0f;
            }
            if (glm::length(move) > 0.0f) {
                move = glm::normalize(move) * 2.0f;
            }
            character->setVelocity(move);
            if (swimming) {
                float vertical = 0.15f;
                if (input.keyDown(ow::input::Key::Space)) {
                    vertical = 1.8f;
                } else if (input.keyDown(ow::input::Key::LeftCtrl)) {
                    vertical = -1.5f;
                }
                character->setVerticalVelocity(vertical);
            } else if (input.keyPressed(ow::input::Key::Space)) {
                character->requestJump(4.0f);
            }
            character->update(delta_seconds);
            if (auto* swimmer = scene.getEntity(swimmer_entity)) {
                swimmer->transform().position_ =
                    character->position() + glm::vec3(0.0f, 0.6f, 0.0f);
            }
        }

        // 演示用扰动：每 0.6 秒在池心水面最高处向下压一下，制造涟漪
        ripple_timer += delta_seconds;
        if (ripple_timer >= 0.6f && !water.particles_.empty()) {
            ripple_timer = 0.0f;
            float best_height = -1e9f;
            std::size_t best_particle = 0;
            for (std::size_t i = 0; i < water.particles_.size(); ++i) {
                const glm::vec3& position = water.particles_[i].position_;
                const float dx = position.x - POOL_CENTER.x;
                const float dz = position.z - POOL_CENTER.z;
                if (dx * dx + dz * dz < 0.35f * 0.35f && position.y > best_height) {
                    best_height = position.y;
                    best_particle = i;
                }
            }
            water.particles_[best_particle].velocity_.y -= 2.2f;
        }
        const float update_ms = std::chrono::duration<float>(
                                    std::chrono::steady_clock::now() - now)
                                    .count() *
                                1000.0f;
        update_ms_sum += update_ms;

        // 相机缓慢环绕水池，方便观察水面高光与波动
        const float seconds =
            std::chrono::duration<float>(now - start_time).count();
        const float angle = seconds * 0.22f;
        camera.setPosition({POOL_CENTER.x + std::cos(angle) * 2.7f, 2.2f,
                            POOL_CENTER.z + std::sin(angle) * 2.7f});
        camera.setTarget({POOL_CENTER.x, 0.35f, POOL_CENTER.z});

        if (!device->beginFrame()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            continue;
        }
        renderer.prepareClusterCulling(device->commandList(), scene, camera);
        device->beginSwapchainPass();
        const ow::gfx::RendererStats render_stats =
            renderer.render(device->commandList(), device->extent(), scene, camera);
        (void)render_stats;
        device->endSwapchainPass();
        device->endFrame();

        ++frame;
        ++frames_since_log;
        const float elapsed = std::chrono::duration<float>(now - fps_window).count();
        if (elapsed >= 2.0f) {
            OW_LOG_INFO("FPS {:.1f}（水体粒子 {}，等值面 {} 索引，插件平均更新 {:.1f} ms）",
                        frames_since_log / elapsed, water.particles_.size(),
                        water.mesh_ != nullptr ? water.mesh_->indexCount() : 0u,
                        update_ms_sum / static_cast<float>(frames_since_log));
            fps_window = now;
            frames_since_log = 0;
            update_ms_sum = 0.0f;
        }

        if (options.frames > 0 && frame >= options.frames) {
            break;
        }
    }

    plugins.stop();
    device->waitIdle();
    if (device->validationErrorCount() > 0) {
        OW_LOG_ERROR("验证层上报 {} 条错误", device->validationErrorCount());
        return 1;
    }
    OW_LOG_INFO("干净退出：共渲染 {} 帧", frame);
    return 0;
}
