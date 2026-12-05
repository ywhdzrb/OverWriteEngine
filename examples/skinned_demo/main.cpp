// 骨骼动画示例：glTF 蒙皮网格 + 关键帧采样 + GPU 蒙皮 + 交叉淡化。
// 运行：ow_skinned_demo [--frames N] [--no-validation]
// 操作：ESC 退出；空格暂停时间推进；数字键 1-9 切换剪辑（交叉淡化 0.4s）。
// 资产：examples/assets/models/AnimatedChain.gltf（3 骨骼手臂，wave 摆动）

#include <ow/anim/animator.hpp>
#include <ow/anim/clip.hpp>
#include <ow/anim/skeleton.hpp>
#include <ow/anim/root_motion.hpp>
#include <ow/anim/state_machine.hpp>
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
    std::string model_ = "models/AnimatedChain.gltf";  // 支持 glTF/GLB/FBX
    int instances = 1;   // 蒙皮实例数量（共享骨架/动画）
    bool root_motion = false;  // 根运动模式：动画根位移驱动实体移动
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
        } else if (arg == "--model" && i + 1 < argc) {
            options.model_ = argv[++i];
        } else if (arg == "--instances" && i + 1 < argc) {
            options.instances = std::clamp(std::atoi(argv[++i]), 1, 64);
        } else if (arg == "--root-motion") {
            options.root_motion = true;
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
    ow::gfx::loadSkeletalModelAsync(loader, assets, "chain", assetPath(options.model_));

    std::shared_ptr<ow::gfx::SkeletalModel> model;
    std::shared_ptr<ow::anim::StateMachine> state_machine;
    std::shared_ptr<ow::anim::Animator> overlay_animator;
    ow::anim::PoseMask overlay_mask;
    ow::anim::Pose composite_pose;
    std::shared_ptr<ow::anim::AnimationClip> forward_clip;
    float root_previous_time = 0.0f;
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
        const std::size_t bone_count = model->skeleton_.boneCount();
        state_machine = std::make_shared<ow::anim::StateMachine>();
        const ow::anim::AnimationClip* wave =
            model->clips_.empty() ? nullptr : &model->clips_.front();
        if (options.root_motion) {
            // 程序化"前进"剪辑：根骨骼沿 X 平移 0→4（2 秒循环，首尾不一致）
            std::vector<ow::anim::BoneChannels> channels(bone_count);
            for (std::size_t i = 0; i < bone_count; ++i) {
                const ow::anim::Bone& bone = model->skeleton_.bone(i);
                ow::anim::VectorChannel translation;
                translation.times_ = {0.0f};
                translation.values_ = {bone.rest_translation_};
                channels[i].translation_ = std::move(translation);
                ow::anim::QuaternionChannel rotation;
                rotation.times_ = {0.0f};
                rotation.values_ = {bone.rest_rotation_};
                channels[i].rotation_ = std::move(rotation);
                ow::anim::VectorChannel scale;
                scale.times_ = {0.0f};
                scale.values_ = {bone.rest_scale_};
                channels[i].scale_ = std::move(scale);
            }
            ow::anim::VectorChannel root_track;
            root_track.times_ = {0.0f, 2.0f};
            root_track.values_ = {glm::vec3(0.0f), glm::vec3(4.0f, 0.0f, 0.0f)};
            channels[0].translation_ = std::move(root_track);
            forward_clip = std::make_shared<ow::anim::AnimationClip>(
                "forward", 2.0f, std::move(channels), true);
            wave = forward_clip.get();
            root_previous_time = 0.0f;
        }
        const std::size_t normal = state_machine->addState({"wave", wave, 1.0f});
        const std::size_t slow = state_machine->addState({"slow", wave, 0.25f});
        state_machine->addTransition({normal, slow, "slow", 0.4f});
        state_machine->addTransition({slow, normal, "normal", 0.4f});
        state_machine->addEvent(normal, {1.0f, "beat"});
        state_machine->setInitialState(normal);

        // 叠加层：第二个动画器只驱动末段骨骼（遮罩），按 0.6 权重合成
        overlay_animator = std::make_shared<ow::anim::Animator>();
        overlay_animator->setBoneCount(bone_count);
        if (wave != nullptr) {
            overlay_animator->play(wave, 0.0f);
        }
        overlay_mask.resize(bone_count, 0.0f);
        if (bone_count > 0) {
            overlay_mask.set(bone_count - 1, 1.0f);
        }
        composite_pose.resize(bone_count);
        for (int instance = 0; instance < options.instances; ++instance) {
            for (std::size_t i = 0; i < meshes.size(); ++i) {
                const auto handle = scene.createEntity();
                ow::scene::Entity* entity = scene.getEntity(handle);
                entity->transform().position_ =
                    glm::vec3(static_cast<float>(instance) * 2.2f - 
                                  static_cast<float>(options.instances - 1) * 1.1f,
                              0.0f, 0.0f);
                auto& component = entity->add<ow::gfx::SkinnedMeshComponent>();
                component.mesh_ = meshes[i];
                component.model_ = model;
                if (!options.rest) {
                    component.pose_override_ = &composite_pose;
                }
                component.material_ = materials[i];
                body_handles.push_back(handle);
            }
        }
        // 半透明蒙皮实例：验证透明 pass 的 GPU 蒙皮
        if (!meshes.empty()) {
            const auto ghost_handle = scene.createEntity();
            ow::scene::Entity* ghost = scene.getEntity(ghost_handle);
            auto& component = ghost->add<ow::gfx::SkinnedMeshComponent>();
            component.mesh_ = meshes.front();
            component.model_ = model;
            if (!options.rest) {
                component.pose_override_ = &composite_pose;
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
                const char* state_name =
                    state_machine->currentState() == 0 ? "wave" : "slow";
                line = std::format(
                    "骨骼 {} | 网格块 {} | 状态机 {} 状态 | 当前 {} | 事件 {}",
                    model->skeleton_.boneCount(), meshes.size(),
                    state_machine->stateCount(), state_name,
                    state_machine->events().size());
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
        if (scene_ready) {
            if (input.keyPressed(ow::input::Key::Num1)) {
                state_machine->setTrigger("normal");
            }
            if (input.keyPressed(ow::input::Key::Num2)) {
                state_machine->setTrigger("slow");
            }
        }

        const auto now = std::chrono::steady_clock::now();
        float delta_seconds = std::chrono::duration<float>(now - last_time).count();
        last_time = now;
        delta_seconds = std::clamp(delta_seconds, 0.0f, 0.1f);
        if (scene_ready && !paused) {
            state_machine->update(delta_seconds);
            if (options.root_motion && forward_clip != nullptr && !body_handles.empty()) {
                const float current_time = state_machine->currentStateTime();
                const ow::anim::RootMotionDelta root_delta = ow::anim::computeRootMotionDelta(
                    *forward_clip, 0, root_previous_time, current_time);
                root_previous_time = current_time;
                if (ow::scene::Entity* body = scene.getEntity(body_handles.front())) {
                    body->transform().position_ += root_delta.translation_;
                }
                composite_pose = state_machine->pose();
                // 去掉根骨骼位移（实体已移动，避免双倍）
                composite_pose.translation(0) = glm::vec3(0.0f);
                ow::anim::applyMaskedOverlay(composite_pose, overlay_animator->pose(),
                                             overlay_mask, 0.6f, composite_pose);
            } else {
                overlay_animator->update(delta_seconds * 0.5f);
                ow::anim::applyMaskedOverlay(state_machine->pose(), overlay_animator->pose(),
                                             overlay_mask, 0.6f, composite_pose);
            }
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
        renderer.renderShadow(device->commandList(), scene, camera);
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
            float root_x = 0.0f;
            if (scene_ready && !body_handles.empty()) {
                if (const ow::scene::Entity* body = scene.getEntity(body_handles.front())) {
                    root_x = body->transform().position_.x;
                }
            }
            OW_LOG_INFO("FPS {:.1f}（draw {}，状态 {}，事件 {}，根运动 X={:.2f}，在途加载 {}）",
                        frames_since_log / elapsed, stats.draw_calls_,
                        state_machine ? (state_machine->currentState() == 0 ? "wave" : "slow")
                                      : "无",
                        state_machine ? state_machine->events().size() : 0, root_x,
                        loader.pendingCount());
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
