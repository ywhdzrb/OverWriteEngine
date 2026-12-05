// 场景编辑器（最小版本）：实体列表、变换编辑、添加/删除、JSON 保存/加载。
// 运行：ow_editor_demo [--self-test] [--frames N] [--no-validation]
// 操作：F1 面板开关；F5 保存 editor_scene.json；F9 加载；Esc 退出。
// 自检：--self-test 自动保存 → 修改 → 加载 → 校验实体数与位置后退出（无需交互）。

#include <ow/asset/asset_manager.hpp>
#include <ow/debug/overlay.hpp>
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
#include <ow/scene/serialize.hpp>
#include <ow_engine.hpp>

#include <imgui.h>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建"
#endif

namespace {

struct Options {
    int frames = 0;
    bool validation = true;
    bool self_test = false;
};

Options parseOptions(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--frames" && i + 1 < argc) {
            options.frames = std::atoi(argv[++i]);
        } else if (arg == "--no-validation") {
            options.validation = false;
        } else if (arg == "--self-test") {
            options.self_test = true;
        } else if (arg == "--help") {
            std::printf(
                "用法：ow_editor_demo [--self-test] [--frames N] [--no-validation]\n");
            std::exit(0);
        }
    }
    return options;
}

constexpr const char* kScenePath = "editor_scene.json";

} // namespace

int main(int argc, char** argv) {
    const Options options = parseOptions(argc, argv);

    ow::gfx::Platform platform;
    ow::gfx::Window window("OverWriteEngine 场景编辑器", 1280, 720);
    const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = options.validation,
    });
    device->setClearColor({.red_ = 0.055f, .green_ = 0.065f, .blue_ = 0.09f, .alpha_ = 1.0f});

    ow::gfx::Camera camera;
    camera.setPerspective(50.0f, 0.1f, 200.0f);
    camera.bindToWindow(window);
    camera.setPosition({7.0f, 5.0f, 9.0f});
    camera.setTarget({0.0f, 0.8f, 0.0f});

    // 资产：内置几何与共享材质（序列化只保存名字，加载后经 AssetManager 解析）
    ow::asset::AssetManager assets;
    const auto cube_mesh = ow::gfx::Mesh::createCube(*device);
    const auto sphere_mesh = ow::gfx::Mesh::createSphere(*device, 0.6f, 20, 12);
    const auto ground_mesh = ow::gfx::Mesh::createCheckerboard(*device, 24.0f, 24);
    assets.add("cube", cube_mesh);
    assets.add("sphere", sphere_mesh);
    assets.add("ground", ground_mesh);

    const auto cube_material = std::make_shared<ow::gfx::Material>();
    cube_material->base_color_ = glm::vec3(0.55f, 0.68f, 0.82f);
    cube_material->specular_ = 0.35f;
    cube_material->shininess_ = 24.0f;
    assets.add("cube_mat", cube_material);

    const auto sphere_material = std::make_shared<ow::gfx::Material>();
    sphere_material->shading_ = ow::gfx::ShadingModel::Pbr;
    sphere_material->base_color_ = glm::vec3(0.85f, 0.55f, 0.25f);
    sphere_material->metallic_ = 0.4f;
    sphere_material->roughness_ = 0.35f;
    assets.add("sphere_mat", sphere_material);

    const auto ground_material = std::make_shared<ow::gfx::Material>();
    ground_material->base_color_ = glm::vec3(0.34f, 0.36f, 0.42f);
    ground_material->specular_ = 0.08f;
    ground_material->shininess_ = 12.0f;
    ground_material->uv_scale_ = glm::vec2(6.0f);
    assets.add("ground_mat", ground_material);

    ow::scene::Scene scene;
    const auto add_cube = [&](const glm::vec3& position) {
        const auto handle = scene.createEntity();
        ow::scene::Entity* entity = scene.getEntity(handle);
        entity->transform().position_ = position;
        entity->transform().rotation_ =
            glm::angleAxis(glm::radians(25.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        entity->add<ow::gfx::MeshComponent>(cube_mesh, cube_material, "cube", "cube_mat");
        return handle;
    };

    {
        const auto ground = scene.createEntity();
        scene.getEntity(ground)->add<ow::gfx::MeshComponent>(ground_mesh, ground_material,
                                                             "ground", "ground_mat");
        add_cube({-2.0f, 0.5f, 0.0f});
        add_cube({0.0f, 0.5f, -2.0f});
        add_cube({2.0f, 0.5f, 0.0f});
        const auto sphere = scene.createEntity();
        ow::scene::Entity* entity = scene.getEntity(sphere);
        entity->transform().position_ = {0.0f, 0.8f, 2.0f};
        entity->add<ow::gfx::MeshComponent>(sphere_mesh, sphere_material, "sphere",
                                            "sphere_mat");
    }

    // 自检模式：保存 → 修改 → 加载 → 校验（不渲染，便于自动化）
    if (options.self_test) {
        int failures = 0;
        try {
            const std::size_t before = scene.entityCount();
            ow::scene::saveSceneFile(scene, kScenePath);
            // 修改一个实体位置，加载后应被存档覆盖
            bool moved = false;
            scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity>,
                                    ow::scene::Entity& entity) {
                if (!moved) {
                    entity.transform().position_ = {99.0f, 99.0f, 99.0f};
                    moved = true;
                }
            });
            ow::scene::loadSceneFile(scene, kScenePath);
            ow::gfx::resolveSceneAssets(scene, assets);
            const std::size_t after = scene.entityCount();
            if (before != after) {
                std::fprintf(stderr, "[FAIL] 实体数不一致：%zu -> %zu\n", before, after);
                ++failures;
            }
            bool has_ground = false;
            bool has_moved = false;
            scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity>,
                                    ow::scene::Entity& entity) {
                if (const auto* mesh = entity.get<ow::gfx::MeshComponent>()) {
                    if (mesh->asset_name_ == "ground") {
                        has_ground = true;
                    }
                    if (mesh->asset_name_ == "cube" &&
                        entity.transform().position_.x > 90.0f) {
                        has_moved = true;
                    }
                }
            });
            if (!has_ground) {
                std::fprintf(stderr, "[FAIL] 加载后地面实体丢失\n");
                ++failures;
            }
            if (has_moved) {
                std::fprintf(stderr, "[FAIL] 加载未覆盖运行时修改\n");
                ++failures;
            }
        } catch (const std::exception& error) {
            std::fprintf(stderr, "[FAIL] 场景自检异常：%s\n", error.what());
            ++failures;
        }
        if (failures == 0) {
            std::printf("[OK] editor 场景保存/加载自检通过（%s）\n", kScenePath);
            return 0;
        }
        return 1;
    }

    ow::gfx::Renderer renderer(*device, OW_SHADER_DIR);
    renderer.setSunDirection(glm::normalize(glm::vec3{-0.4f, 0.9f, 0.35f}));
    renderer.setSunColor({1.0f, 0.95f, 0.86f}, 1.6f);
    renderer.setAmbient({0.22f, 0.25f, 0.3f});

    ow::input::Input input;

    std::optional<ow::life::Handle<ow::scene::Entity>> selected;
    std::string status = "就绪";

    const auto save_scene = [&] {
        try {
            ow::scene::saveSceneFile(scene, kScenePath);
            status = std::string("已保存 ") + kScenePath;
            OW_LOG_INFO("场景已保存：{}（{} 实体）", kScenePath, scene.entityCount());
        } catch (const std::exception& error) {
            status = std::string("保存失败：") + error.what();
            OW_LOG_ERROR("场景保存失败：{}", error.what());
        }
    };
    const auto load_scene = [&] {
        try {
            ow::scene::loadSceneFile(scene, kScenePath);
            ow::gfx::resolveSceneAssets(scene, assets);
            selected.reset();
            status = std::string("已加载 ") + kScenePath;
            OW_LOG_INFO("场景已加载：{}（{} 实体）", kScenePath, scene.entityCount());
        } catch (const std::exception& error) {
            status = std::string("加载失败：") + error.what();
            OW_LOG_ERROR("场景加载失败：{}", error.what());
        }
    };

    std::unique_ptr<ow::debug::DebugOverlay> overlay;
    try {
        overlay = std::make_unique<ow::debug::DebugOverlay>(*device, window);
        overlay->setVisible(true);
        overlay->setPanel([&]() {
            ImGui::Begin("场景编辑器");
            ImGui::Text("实体：%zu | F5 保存 / F9 加载", scene.entityCount());
            ImGui::Separator();
            ImGui::BeginChild("实体列表", ImVec2(240.0f, 300.0f), true);
            scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity> handle,
                                    ow::scene::Entity& entity) {
                const auto* mesh = entity.get<ow::gfx::MeshComponent>();
                const char* asset =
                    mesh != nullptr && !mesh->asset_name_.empty() ? mesh->asset_name_.c_str()
                                                                  : "entity";
                char label[96];
                std::snprintf(label, sizeof(label), "#%u  %s", handle.index, asset);
                const bool is_selected = selected.has_value() && *selected == handle;
                if (ImGui::Selectable(label, is_selected)) {
                    selected = handle;
                }
            });
            ImGui::EndChild();
            ImGui::SameLine();
            ImGui::BeginGroup();
            if (selected.has_value()) {
                if (ow::scene::Entity* entity = scene.getEntity(*selected)) {
                    auto& transform = entity->transform();
                    ImGui::DragFloat3("位置", &transform.position_.x, 0.05f);
                    glm::vec3 euler = glm::degrees(glm::eulerAngles(transform.rotation_));
                    if (ImGui::DragFloat3("旋转", &euler.x, 0.5f)) {
                        transform.rotation_ = glm::quat(glm::radians(euler));
                    }
                    ImGui::DragFloat3("缩放", &transform.scale_.x, 0.02f, 0.01f, 100.0f);
                    bool visible = entity->visible();
                    if (ImGui::Checkbox("可见", &visible)) {
                        entity->setVisible(visible);
                    }
                    if (ImGui::Button("删除实体")) {
                        scene.destroyEntity(*selected);
                        selected.reset();
                        status = "已删除实体";
                    }
                }
            } else {
                ImGui::TextUnformatted("未选中实体");
            }
            ImGui::EndGroup();
            ImGui::Separator();
            if (ImGui::Button("添加立方体")) {
                const auto handle = scene.createEntity();
                ow::scene::Entity* entity = scene.getEntity(handle);
                entity->transform().position_ = {0.0f, 0.5f, 0.0f};
                entity->add<ow::gfx::MeshComponent>(cube_mesh, cube_material, "cube",
                                                    "cube_mat");
                selected = handle;
                status = "已添加立方体";
            }
            ImGui::SameLine();
            if (ImGui::Button("保存 (F5)")) {
                save_scene();
            }
            ImGui::SameLine();
            if (ImGui::Button("加载 (F9)")) {
                load_scene();
            }
            ImGui::TextUnformatted(status.c_str());
            ImGui::End();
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
        if (overlay) {
            if (input.keyPressed(ow::input::Key::F1)) {
                overlay->toggleVisible();
            }
            if (!overlay->wantsKeyboard()) {
                if (input.keyPressed(ow::input::Key::F5)) {
                    save_scene();
                }
                if (input.keyPressed(ow::input::Key::F9)) {
                    load_scene();
                }
            }
        }

        const auto now = std::chrono::steady_clock::now();
        const float delta_seconds =
            std::clamp(std::chrono::duration<float>(now - last_time).count(), 0.0f, 0.1f);
        last_time = now;
        (void)delta_seconds;

        if (!device->beginFrame()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            continue;
        }
        renderer.renderShadow(device->commandList(), scene, camera);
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
            OW_LOG_INFO("FPS {:.1f} | 实体 {} | draw call {}", frames_since_log / elapsed,
                        scene.entityCount(), stats.draw_calls_);
            fps_window = now;
            frames_since_log = 0;
        }
        if (options.frames > 0 && frame >= options.frames) {
            break;
        }
    }

    overlay.reset();
    device->waitIdle();
    return 0;
}
