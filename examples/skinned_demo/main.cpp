// 骨骼动画示例：glTF 蒙皮网格 + 关键帧采样 + GPU 蒙皮 + 交叉淡化。
// 运行：ow_skinned_demo [--frames N] [--no-validation]
// 操作：ESC 退出；空格暂停时间推进；数字键 1-9 切换剪辑（交叉淡化 0.4s）。
// 资产：examples/assets/models/AnimatedChain.gltf（3 骨骼手臂，wave 摆动）

#include <ow/anim/animator.hpp>
#include <ow/anim/clip.hpp>
#include <ow/anim/skeleton.hpp>
#include <ow/asset/asset_manager.hpp>
#include <ow/asset/async_loader.hpp>
#include <ow/debug/overlay.hpp>
#include <ow/gfx/async_assets.hpp>
#include <ow/gfx/camera.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/skinned_mesh.hpp>
#include <ow/gfx/skinned_model.hpp>
#include <ow/gfx/window.hpp>
#include <ow/input.hpp>
#include <ow/log.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>
#include <ow/task.hpp>
#include <ow_engine.hpp>

#include <imgui.h>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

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
    bool rest = false;   // 调试：不播放动画，直接渲染静止姿态
    bool close = false;  // 调试：相机拉近
};

Options parseOptions(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--frames" && i + 1 < argc) {
            options.frames = std::atoi(argv[++i]);
        } else if (arg == "--no-validation") {
            options.validation = false;
        } else if (arg == "--rest") {
            options.rest = true;
        } else if (arg == "--close") {
            options.close = true;
        } else if (arg == "--help") {
            std::printf("用法：ow_skinned_demo [--frames N] [--no-validation]\n");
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
    ow::gfx::Window window("OverWriteEngine 骨骼动画", 1280, 720);
    const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = options.validation,
    });
    device->setClearColor({.red_ = 0.045f, .green_ = 0.055f, .blue_ = 0.075f, .alpha_ = 1.0f});

    ow::gfx::Camera camera;
    camera.setPerspective(50.0f, 0.1f, 100.0f);
    camera.bindToWindow(window);

    // 异步资产管线：后台解析模型，主线程轮询时创建 GPU 资源并搭建场景
    ow::TaskScheduler tasks(2);
    ow::asset::AssetManager assets;
    ow::asset::AsyncLoader loader(tasks);
    ow::gfx::loadSkeletalModelAsync(loader, assets, "chain",
                                    assetPath("models/AnimatedChain.gltf"));

    std::shared_ptr<ow::gfx::SkeletalModel> model;
    std::shared_ptr<ow::anim::Animator> animator;
    std::vector<std::shared_ptr<ow::gfx::SkinnedMesh>> meshes;
    std::vector<std::shared_ptr<ow::gfx::Material>> materials;
    std::vector<ow::life::Handle<ow::scene::Entity>> body_handles;
    bool scene_ready = false;

    ow::scene::Scene scene;
    const auto ground_mesh = ow::gfx::Mesh::createCheckerboard(*device, 24.0f, 24);
    const auto ground_material = std::make_shared<ow::gfx::Material>();
    ground_material->base_color_ = {0.32f, 0.34f, 0.4f};
    ground_material->specular_ = 0.1f;
    ground_material->shininess_ = 16.0f;
    ground_material->uv_scale_ = {6.0f, 6.0f};
    const auto ground = scene.createEntity();
    scene.getEntity(ground)->add<ow::gfx::MeshComponent>(ground_mesh, ground_material, "ground",
                                                         "ground");

    // 模型就绪后（主线程 poll 完成回调）创建 GPU 蒙皮网格与场景实体
    const auto buildScene = [&]() {
        model = assets.find<ow::gfx::SkeletalModel>("chain");
        if (model == nullptr) {
            return false;
        }
        meshes.clear();
        materials.clear();
        meshes.reserve(model->parts_.size());
        materials.reserve(model->parts_.size());
        for (const ow::gfx::SkinnedPart& part : model->parts_) {
            meshes.push_back(ow::gfx::SkinnedMesh::create(*device, part));
            auto material = std::make_shared<ow::gfx::Material>();
            material->shading_ = ow::gfx::ShadingModel::Pbr;
            material->base_color_ = glm::vec3(part.material_.base_color_);
            material->metallic_ = part.material_.metallic_;
            material->roughness_ = part.material_.roughness_;
            material->alpha_cutoff_ = part.material_.alpha_cutoff_;
            material->double_sided_ = part.material_.double_sided_;
            if (part.material_.alpha_blend_) {
                material->alpha_ = std::min(part.material_.base_color_.a, 0.999f);
            }
            materials.push_back(std::move(material));
        }
        animator = std::make_shared<ow::anim::Animator>();
        animator->setBoneCount(model->skeleton_.boneCount());
        if (!model->clips_.empty()) {
            animator->play(&model->clips_.front(), 0.0f);
        }
        for (std::size_t i = 0; i < meshes.size(); ++i) {
            const auto handle = scene.createEntity();
            ow::scene::Entity* entity = scene.getEntity(handle);
            auto& component = entity->add<ow::gfx::SkinnedMeshComponent>();
            component.mesh_ = meshes[i];
            component.model_ = model;
            if (!options.rest) {
                component.animator_ = animator;
            }
            component.material_ = materials[i];
            body_handles.push_back(handle);
        }
        // 半透明蒙皮实例：验证透明 pass 的 GPU 蒙皮
        if (!meshes.empty()) {
            const auto ghost_handle = scene.createEntity();
            ow::scene::Entity* ghost = scene.getEntity(ghost_handle);
            auto& component = ghost->add<ow::gfx::SkinnedMeshComponent>();
            component.mesh_ = meshes.front();
            component.model_ = model;
            if (!options.rest) {
                component.animator_ = animator;
            }
            auto ghost_material = std::make_shared<ow::gfx::Material>();
            ghost_material->shading_ = ow::gfx::ShadingModel::Lambert;
            ghost_material->base_color_ = glm::vec3(0.35f, 0.6f, 1.0f);
            ghost_material->alpha_ = 0.45f;
            ghost_material->specular_ = 0.6f;
            ghost_material->shininess_ = 48.0f;
            component.material_ = std::move(ghost_material);
            ghost->transform().position_ = glm::vec3(1.6f, 0.0f, 0.0f);
            ghost->transform().scale_ = glm::vec3(0.85f);
            body_handles.push_back(ghost_handle);
        }
        OW_LOG_INFO("异步加载完成：{} 网格块，{} 秒内就绪", meshes.size(), 0.0);
        return !meshes.empty();
    };

    ow::gfx::Renderer renderer(*device, OW_SHADER_DIR);
    renderer.setSunDirection(glm::normalize(glm::vec3{-0.4f, 0.9f, 0.35f}));
    renderer.setSunColor({1.0f, 0.95f, 0.87f}, 1.5f);
    renderer.setAmbient({0.25f, 0.28f, 0.34f});

    ow::input::Input input;

    bool paused = false;
    std::size_t current_clip = 0;

    std::unique_ptr<ow::debug::DebugOverlay> overlay;
    try {
        overlay = std::make_unique<ow::debug::DebugOverlay>(*device, window);
        overlay->setVisible(false);
        overlay->setHud([&]() {
            auto* draw = ImGui::GetBackgroundDrawList();
            std::string line;
            if (!scene_ready) {
                line = std::format("异步加载中… 在途任务 {}", loader.pendingCount());
            } else {
                const ow::anim::AnimationClip* clip = animator->clip();
                line = std::format(
                    "骨骼 {} | 网格块 {} | 剪辑 {} / {}（{}，{:.2f}s）",
                    model->skeleton_.boneCount(), meshes.size(), current_clip + 1,
                    model->clips_.size(), clip != nullptr ? clip->name() : "无",
                    clip != nullptr ? clip->duration() : 0.0f);
            }
            draw->AddText({20.0f, 18.0f}, IM_COL32(255, 255, 255, 235), line.c_str());
            draw->AddText({20.0f, 44.0f}, IM_COL32(190, 200, 215, 210),
                          paused ? "空格 继续 | 1-9 切换剪辑 | Esc 退出"
                                 : "空格 暂停 | 1-9 切换剪辑 | Esc 退出");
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
        // 异步加载轮询：完成回调在主线程创建 GPU 资源
        loader.poll();
        if (!scene_ready) {
            scene_ready = buildScene();
        }
        if (scene_ready && input.keyPressed(ow::input::Key::Space)) {
            paused = !paused;
        }
        for (int key = 1; scene_ready && key <= 9; ++key) {
            const auto code = static_cast<ow::input::Key>(static_cast<int>(ow::input::Key::Num1) + key - 1);
            if (input.keyPressed(code) && static_cast<std::size_t>(key - 1) < model->clips_.size()) {
                current_clip = static_cast<std::size_t>(key - 1);
                animator->play(&model->clips_[current_clip], 0.4f);
            }
        }

        const auto now = std::chrono::steady_clock::now();
        float delta_seconds = std::chrono::duration<float>(now - last_time).count();
        last_time = now;
        delta_seconds = std::clamp(delta_seconds, 0.0f, 0.1f);
        if (scene_ready && !paused) {
            animator->update(delta_seconds);
        }

        const float seconds = std::chrono::duration<float>(now - start_time).count();
        // 相机缓慢环绕，模型绕 Y 自转，方便观察蒙皮形变
        const float angle = options.close ? 0.0f : seconds * 0.25f;
        const float radius = options.close ? 2.6f : 5.0f;
        camera.setPosition({std::sin(angle) * radius, options.close ? 0.6f : 2.4f,
                            std::cos(angle) * radius});
        camera.setTarget(options.close ? glm::vec3(0.0f, 0.5f, 0.0f) : glm::vec3(0.0f, 1.2f, 0.0f));
        const glm::quat spin = glm::angleAxis(seconds * 0.5f, glm::vec3(0.0f, 1.0f, 0.0f));
        for (const auto& handle : body_handles) {
            if (ow::scene::Entity* entity = scene.getEntity(handle); entity != nullptr) {
                entity->transform().rotation_ = spin;
            }
        }

        if (!device->beginFrame()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            continue;
        }
        // 方向光阴影（含蒙皮投影）：必须在交换链 pass 之前
        renderer.renderShadow(device->commandList(), scene, {0.0f, 1.0f, 0.0f}, 5.0f);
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
            OW_LOG_INFO("FPS {:.1f}（draw {}，动画时间 {:.2f}s，在途加载 {}）",
                        frames_since_log / elapsed, stats.draw_calls_,
                        animator ? animator->time() : 0.0f, loader.pendingCount());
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
