// 物理游乐场示例：集中演示物理插件族（刚体形状 / 距离约束 / 铰链 / 触发区 / 角色）。
// 运行：ow_physics_playground [--frames N] [--no-validation]
// 操作：
//   W / A / S / D   移动角色（第三人称）
//   Space           跳跃
//   ESC             退出
// 场景：地面、四个球、胶囊、摆锤（距离约束）、铰链门、触发区域、角色控制器。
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

#include "character_body.hpp"
#include "joint_components.hpp"
#include "physics_body.hpp"
#include "trigger_box.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <chrono>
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
            std::printf("用法：ow_physics_playground [--frames N] [--no-validation]\n");
            std::exit(0);
        }
    }
    return options;
}

std::string assetPath(std::string_view relative) {
    return std::format("{}/{}", OW_ASSET_DIR, relative);
}

std::shared_ptr<ow::gfx::Material> makeMaterial(std::shared_ptr<ow::gfx::Texture> albedo,
                                                const glm::vec3& color, float specular,
                                                float shininess, float alpha = 1.0f,
                                                const glm::vec2& uv_scale = {1.0f, 1.0f}) {
    auto material = std::make_shared<ow::gfx::Material>();
    material->albedo_ = std::move(albedo);
    material->base_color_ = color;
    material->specular_ = specular;
    material->shininess_ = shininess;
    material->alpha_ = alpha;
    material->uv_scale_ = uv_scale;
    return material;
}

} // namespace

int main(int argc, char** argv) {
    const Options options = parseOptions(argc, argv);

    ow::gfx::Platform platform;
    ow::gfx::Window window("OverWriteEngine 物理游乐场", 1280, 720);
    const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = options.validation,
    });
    device->setClearColor({.red_ = 0.055f, .green_ = 0.07f, .blue_ = 0.10f, .alpha_ = 1.0f});

    ow::gfx::Camera camera;
    camera.setPerspective(55.0f, 0.1f, 200.0f);
    camera.bindToWindow(window);

    // 资产：地面/砖/金属/玻璃
    ow::asset::AssetManager assets;
    const auto tiles_texture = ow::gfx::Texture::load(*device, assetPath("tiles.png"));
    const auto brick_texture = ow::gfx::Texture::load(*device, assetPath("brick.png"));
    const auto metal_texture = ow::gfx::Texture::load(*device, assetPath("metal.png"));
    const auto ground_mesh = ow::gfx::Mesh::createPlane(*device, 40.0f);
    const auto cube_mesh = ow::gfx::Mesh::createCube(*device);
    const auto sphere_mesh = ow::gfx::Mesh::createSphere(*device, 0.5f, 32, 16);

    const auto tiles_material =
        makeMaterial(tiles_texture, glm::vec3{1.0f}, 0.1f, 24.0f, 1.0f, {10.0f, 10.0f});
    const auto brick_material = makeMaterial(brick_texture, glm::vec3{1.0f}, 0.08f, 16.0f);
    const auto metal_material = makeMaterial(metal_texture, glm::vec3{0.9f, 0.95f, 1.0f}, 1.0f,
                                             80.0f);
    const auto glass_material =
        makeMaterial(nullptr, glm::vec3{0.35f, 0.72f, 0.95f}, 1.1f, 120.0f, 0.3f);

    ow::scene::Scene scene;
    const auto ground = scene.createEntity();
    scene.getEntity(ground)->add<ow::gfx::MeshComponent>(ground_mesh, tiles_material, "ground",
                                                         "tiles");

    // 球体刚体：从空中落下、互相碰撞
    const glm::vec3 ball_positions[] = {
        {-3.0f, 2.0f, 10.0f}, {-1.0f, 4.0f, 10.0f}, {1.0f, 3.0f, 10.0f}, {3.0f, 2.0f, 10.0f}};
    for (const glm::vec3& position : ball_positions) {
        const auto handle = scene.createEntity();
        auto* entity = scene.getEntity(handle);
        entity->transform().position_ = position;
        entity->transform().scale_ = glm::vec3(0.8f);
        entity->add<ow::gfx::MeshComponent>(sphere_mesh, metal_material, "sphere", "metal");
        auto& body = entity->add<physics_plugin::RigidBody>();
        body.shape_ = physics_plugin::RigidBody::Shape::Sphere;
        body.radius_ = 0.4f;
        body.restitution_ = 0.4f;
    }

    // 胶囊刚体（用拉长的球体近似渲染）
    {
        const auto handle = scene.createEntity();
        auto* entity = scene.getEntity(handle);
        entity->transform().position_ = {6.0f, 2.0f, 11.0f};
        entity->transform().scale_ = {0.8f, 1.8f, 0.8f};
        entity->add<ow::gfx::MeshComponent>(sphere_mesh, brick_material, "sphere", "brick");
        auto& body = entity->add<physics_plugin::RigidBody>();
        body.shape_ = physics_plugin::RigidBody::Shape::Capsule;
        body.radius_ = 0.4f;
        body.half_height_ = 0.5f;
    }

    // 摆锤：静态锚点 + 距离约束球
    const auto pendulum_anchor = scene.createEntity();
    {
        auto* entity = scene.getEntity(pendulum_anchor);
        entity->transform().position_ = {4.0f, 5.0f, 13.0f};
        entity->transform().scale_ = glm::vec3(0.25f);
        entity->add<ow::gfx::MeshComponent>(cube_mesh, metal_material, "cube", "metal");
        auto& body = entity->add<physics_plugin::RigidBody>();
        body.dynamic_ = false;
        body.half_extent_ = glm::vec3(0.15f);
    }
    {
        const auto handle = scene.createEntity();
        auto* entity = scene.getEntity(handle);
        entity->transform().position_ = {5.2f, 4.4f, 13.0f};
        entity->transform().scale_ = glm::vec3(0.7f);
        entity->add<ow::gfx::MeshComponent>(sphere_mesh, metal_material, "sphere", "metal");
        auto& body = entity->add<physics_plugin::RigidBody>();
        body.shape_ = physics_plugin::RigidBody::Shape::Sphere;
        body.radius_ = 0.35f;
        auto& joint = entity->add<physics_plugin::DistanceJoint>();
        joint.other_ = pendulum_anchor;
        joint.max_distance_ = 1.3f;
    }

    // 铰链门：静态门框 + 门板，轴向 Y，给门板一个切向初速度让它摆动
    const auto door_frame = scene.createEntity();
    {
        auto* entity = scene.getEntity(door_frame);
        entity->transform().position_ = {-6.0f, 1.5f, 13.0f};
        entity->transform().scale_ = {0.3f, 3.0f, 3.0f};
        entity->add<ow::gfx::MeshComponent>(cube_mesh, metal_material, "cube", "metal");
        auto& body = entity->add<physics_plugin::RigidBody>();
        body.dynamic_ = false;
        body.half_extent_ = glm::vec3(0.15f, 1.5f, 1.5f);
    }
    {
        const auto handle = scene.createEntity();
        auto* entity = scene.getEntity(handle);
        entity->transform().position_ = {-5.5f, 1.5f, 13.0f};
        entity->transform().scale_ = {0.16f, 2.8f, 2.4f};
        entity->add<ow::gfx::MeshComponent>(cube_mesh, brick_material, "cube", "brick");
        auto& body = entity->add<physics_plugin::RigidBody>();
        body.half_extent_ = glm::vec3(0.08f, 1.4f, 1.2f);
        body.initial_velocity_ = {0.0f, 0.0f, 1.8f};
        auto& hinge = entity->add<physics_plugin::HingeJoint>();
        hinge.other_ = door_frame;
        hinge.anchor_ = {-0.5f, 0.0f, 0.0f};  // 门板和门框相接的一侧
        hinge.axis_ = {0.0f, 1.0f, 0.0f};
        hinge.min_angle_degrees_ = -80.0f;
        hinge.max_angle_degrees_ = 80.0f;
    }

    // 触发区域：玻璃盒子，角色或刚体进入时 occupied_
    const auto trigger = scene.createEntity();
    {
        auto* entity = scene.getEntity(trigger);
        entity->transform().position_ = {0.0f, 1.2f, 16.0f};
        entity->transform().scale_ = {3.0f, 2.4f, 3.0f};
        entity->add<ow::gfx::MeshComponent>(cube_mesh, glass_material, "cube", "glass");
        auto& box = entity->add<physics_plugin::TriggerBox>();
        box.half_extent_ = {1.5f, 1.2f, 1.5f};
    }

    // 角色：脚底位置 + 视觉近似胶囊
    const auto player = scene.createEntity();
    {
        auto* entity = scene.getEntity(player);
        entity->transform().position_ = {0.0f, 0.0f, 7.0f};
        auto& character = entity->add<physics_plugin::CharacterBody>();
        character.radius_ = 0.35f;
        character.height_ = 1.7f;
        character.jump_speed_ = 4.6f;
    }
    const auto player_visual = scene.createEntity();
    {
        auto* entity = scene.getEntity(player_visual);
        entity->transform().scale_ = {0.75f, 1.7f, 0.75f};
        entity->add<ow::gfx::MeshComponent>(sphere_mesh, brick_material, "sphere", "brick");
    }

    ow::gfx::Renderer renderer(*device, OW_SHADER_DIR);
    renderer.setSunDirection(glm::normalize(glm::vec3{-0.35f, 1.0f, 0.4f}));
    renderer.setSunColor({1.0f, 0.95f, 0.86f}, 1.15f);
    renderer.setAmbient({0.17f, 0.20f, 0.26f});

    // 物理世界 + 插件（physics 先同步刚体，character/joints/sensor 随后使用）
    ow::physics::World physics_world;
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
    bool trigger_was_occupied = false;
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

        // 角色输入（世界坐标：W 向 +Z；屏幕右侧是世界 -X，见 Camera::viewMatrix）
        glm::vec3 move{0.0f};
        if (input.keyDown(ow::input::Key::W)) {
            move.z += 1.0f;
        }
        if (input.keyDown(ow::input::Key::S)) {
            move.z -= 1.0f;
        }
        if (input.keyDown(ow::input::Key::D)) {
            move.x -= 1.0f;
        }
        if (input.keyDown(ow::input::Key::A)) {
            move.x += 1.0f;
        }
        auto* player_entity = scene.getEntity(player);
        auto* character = player_entity != nullptr
                              ? player_entity->get<physics_plugin::CharacterBody>()
                              : nullptr;
        if (character != nullptr) {
            const float speed = 4.0f;
            character->velocity_ =
                glm::length(move) > 0.0f ? glm::normalize(move) * speed : glm::vec3{0.0f};
            if (input.keyPressed(ow::input::Key::Space)) {
                character->jump_requested_ = true;
            }
        }

        const auto now = std::chrono::steady_clock::now();
        float delta_seconds =
            std::chrono::duration<float>(now - last_time).count();
        last_time = now;
        delta_seconds = std::clamp(delta_seconds, 0.0f, 0.1f);

        plugins.update(delta_seconds);

        // 角色视觉跟随（脚底 → 胶囊中心）
        if (player_entity != nullptr) {
            ow::scene::Entity* visual = scene.getEntity(player_visual);
            if (visual != nullptr) {
                visual->transform().position_ =
                    player_entity->transform().position_ + glm::vec3{0.0f, 0.85f, 0.0f};
            }
        }

        // 触发区状态变化
        if (const auto* trigger_entity = scene.getEntity(trigger);
            trigger_entity != nullptr) {
            if (const auto* box = trigger_entity->get<physics_plugin::TriggerBox>();
                box != nullptr && box->occupied_ != trigger_was_occupied) {
                trigger_was_occupied = box->occupied_;
                OW_LOG_INFO("触发区：{}（重叠对象 {}）", box->occupied_ ? "进入" : "离开",
                            box->overlap_count_);
            }
        }

        // 第三人称相机：角色后上方，视野覆盖角色与前方装置
        if (player_entity != nullptr) {
            const glm::vec3 player_position = player_entity->transform().position_;
            camera.setPosition(player_position + glm::vec3{0.0f, 4.5f, -10.0f});
            camera.setTarget(player_position + glm::vec3{0.0f, 1.0f, 4.0f});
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

    plugins.stop();
    device->waitIdle();
    if (device->validationErrorCount() > 0) {
        OW_LOG_ERROR("验证层上报 {} 条错误", device->validationErrorCount());
        return 1;
    }
    OW_LOG_INFO("干净退出：共渲染 {} 帧", frame);
    return 0;
}
