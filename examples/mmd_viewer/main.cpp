// MMD 模型查看器：加载 PMX 与可选 VMD，Toon 渲染、骨骼动作与形态键控制。
// 运行：ow_mmd_viewer --model <model.pmx> [--motion <motion.vmd>]
//        [--textures <dir>] [--scale 0.08] [--frames N] [--no-validation] [--spin]
// 操作：左键拖动旋转视角、滚轮缩放、空格暂停动画、Esc 退出；
//       ImGui 面板列出形态键滑条，可切换动作形态键 / 手动控制。
// 依赖：ow_plugin_mmd（PMX/VMD 解析），纹理按 PMX 内相对路径解析。

#include <mmd.hpp>

#include <ow/anim/animator.hpp>
#include <ow/anim/clip.hpp>
#include <ow/anim/morph_clip.hpp>
#include <ow/anim/skeleton.hpp>
#include <ow/debug/overlay.hpp>
#include <ow/gfx/camera.hpp>
#include <ow/gfx/image_decode.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/skinned_mesh.hpp>
#include <ow/gfx/texture.hpp>
#include <ow/gfx/window.hpp>
#include <ow/input.hpp>
#include <ow/log.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>

#include <imgui.h>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建"
#endif

namespace {

struct Options {
    std::string model_;
    std::string motion_;
    std::string textures_;
    float scale_ = 0.08f;
    int frames_ = 0;
    bool validation_ = true;
    bool spin_ = false;
};

void printUsage() {
    std::printf(
        "用法：ow_mmd_viewer --model <model.pmx> [选项]\n"
        "  --motion <motion.vmd>  播放 VMD 动作\n"
        "  --textures <dir>       纹理目录（默认模型所在目录）\n"
        "  --scale <value>        MMD 单位到米的缩放（默认 0.08）\n"
        "  --frames <N>           渲染 N 帧后退出（冒烟测试）\n"
        "  --no-validation        关闭 Vulkan 验证层\n"
        "  --spin                 模型缓慢自转\n");
}

Options parseOptions(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--model" && i + 1 < argc) {
            options.model_ = argv[++i];
        } else if (arg == "--motion" && i + 1 < argc) {
            options.motion_ = argv[++i];
        } else if (arg == "--textures" && i + 1 < argc) {
            options.textures_ = argv[++i];
        } else if (arg == "--scale" && i + 1 < argc) {
            options.scale_ = std::max(0.0001f, static_cast<float>(std::atof(argv[++i])));
        } else if (arg == "--frames" && i + 1 < argc) {
            options.frames_ = std::atoi(argv[++i]);
        } else if (arg == "--no-validation") {
            options.validation_ = false;
        } else if (arg == "--spin") {
            options.spin_ = true;
        } else if (arg == "--help" || arg == "-h") {
            printUsage();
            std::exit(0);
        }
    }
    if (options.model_.empty()) {
        printUsage();
        std::exit(1);
    }
    return options;
}

// PMX 纹理路径使用反斜杠，统一成当前平台分隔符；绝对路径直接使用
std::filesystem::path resolveTexturePath(const std::filesystem::path& directory,
                                         const std::string& relative) {
    std::string normalized = relative;
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    const std::filesystem::path path(normalized);
    return path.is_absolute() ? path : directory / path;
}

} // namespace

int main(int argc, char** argv) {
    const Options options = parseOptions(argc, argv);

    ow::gfx::Platform platform;
    ow::gfx::Window window("OverWriteEngine MMD 查看器", 1280, 720);
    const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = options.validation_,
    });
    if (device == nullptr) {
        std::printf("[FAIL] Vulkan 设备创建失败\n");
        return 1;
    }
    device->setClearColor({.red_ = 0.045f, .green_ = 0.055f, .blue_ = 0.075f, .alpha_ = 1.0f});

    // 模型解析（纯 CPU）
    ow::mmd::PmxModel pmx;
    try {
        pmx = ow::mmd::loadPmxFile(options.model_);
    } catch (const std::exception& error) {
        std::printf("[FAIL] PMX 解析失败：%s\n", error.what());
        return 1;
    }
    const std::filesystem::path model_directory =
        std::filesystem::path(options.model_).parent_path();
    const std::filesystem::path texture_directory =
        options.textures_.empty() ? model_directory
                                  : std::filesystem::path(options.textures_);

    ow::gfx::SkeletalModel skeletal;
    try {
        skeletal = ow::mmd::buildSkeletalModel(pmx, {.scale_ = options.scale_});
    } catch (const std::exception& error) {
        std::printf("[FAIL] 模型构建失败：%s\n", error.what());
        return 1;
    }
    OW_LOG_INFO("PMX 就绪：{} 顶点，{} 部件，{} 骨骼，{} 形态键，{} 材质",
                pmx.vertices_.size(), skeletal.parts_.size(),
                skeletal.skeleton_.boneCount(), pmx.vertex_morphs_.size(),
                pmx.materials_.size());

    // 纹理：按 PMX 相对路径加载（找不到时给白色占位并警告）
    std::vector<std::shared_ptr<ow::gfx::Texture>> textures;
    textures.reserve(pmx.texture_paths_.size());
    for (const std::string& relative : pmx.texture_paths_) {
        const std::filesystem::path path = resolveTexturePath(texture_directory, relative);
        const std::shared_ptr<ow::gfx::ModelImage> image =
            ow::gfx::loadImageFile(path.string());
        if (image == nullptr) {
            OW_LOG_WARN("纹理加载失败：{}", path.string());
            textures.push_back(nullptr);
            continue;
        }
        const bool half_float = image->format_ == ow::gfx::ModelImageFormat::Rgba16Float;
        textures.push_back(ow::gfx::Texture::create(
            *device, image->pixels_, image->width_, image->height_, /*srgb=*/true, 8.0f,
            half_float ? ow::rhi::TextureFormat::Rgba16Float
                       : ow::rhi::TextureFormat::Rgba8Unorm));
    }

    ow::scene::Scene scene;
    std::vector<std::shared_ptr<ow::gfx::SkinnedMesh>> meshes;
    meshes.reserve(skeletal.parts_.size());
    std::shared_ptr<ow::anim::Animator> animator;
    std::optional<ow::anim::AnimationClip> clip;
    std::optional<ow::anim::MorphClip> morph_clip;
    const std::size_t morph_count = pmx.vertex_morphs_.size();
    std::vector<float> morph_weights(morph_count, 0.0f);
    std::vector<float> manual_weights(morph_count, 0.0f);
    bool use_motion_morphs = true;

    if (!options.motion_.empty()) {
        try {
            const ow::mmd::VmdMotion motion = ow::mmd::loadVmdFile(options.motion_);
            clip = ow::mmd::buildAnimationClip(motion, skeletal.skeleton_, "vmd", true,
                                               options.scale_);
            morph_clip = ow::mmd::buildMorphClip(motion, pmx);
            if (!clip.has_value()) {
                OW_LOG_WARN("VMD 中没有匹配骨架的骨骼关键帧");
            }
            if (!morph_clip.has_value()) {
                OW_LOG_WARN("VMD 中没有匹配模型的形态键关键帧");
            }
        } catch (const std::exception& error) {
            OW_LOG_WARN("VMD 解析失败：{}", error.what());
        }
    }
    if (clip.has_value()) {
        animator = std::make_shared<ow::anim::Animator>();
        animator->setBoneCount(skeletal.skeleton_.boneCount());
        animator->play(&*clip, 0.0f);
    }
    use_motion_morphs = morph_clip.has_value();

    // 每个部件一个实体；共享骨架与姿态（animator 为空时渲染 rest 姿态）
    const auto model_holder = std::make_shared<ow::gfx::SkeletalModel>(skeletal);
    for (std::size_t i = 0; i < skeletal.parts_.size(); ++i) {
        const ow::gfx::SkinnedPart& part = skeletal.parts_[i];
        auto mesh = ow::gfx::SkinnedMesh::create(*device, part);
        meshes.push_back(mesh);

        auto material = std::make_shared<ow::gfx::Material>();
        material->shading_ = ow::gfx::ShadingModel::Toon;
        material->toon_steps_ = 3.0f;
        material->base_color_ = glm::vec3(part.material_.base_color_);
        material->alpha_ = part.material_.base_color_.a;
        material->double_sided_ = part.material_.double_sided_;
        material->specular_ =
            std::clamp(pmx.materials_[i].specular_strength_, 0.0f, 1.0f) * 0.35f;
        // MMD 描边宽度是模型单位（常见 1.0），按缩放换算到世界单位；
        // 关闭 Toon 边缘光，MMD 风格只有几何描边
        material->rim_ = 0.0f;
        // 屏幕高度比例（与距离无关）：MMD edge size 1.0 ≈ 2.5px @1080p
        material->outline_width_ =
            std::clamp(pmx.materials_[i].edge_size_ * 0.0025f, 0.0005f, 0.01f);
        if (part.material_.alpha_blend_) {
            material->alpha_ = std::min(material->alpha_, 0.999f);
        }
        const std::uint32_t texture_index = pmx.materials_[i].texture_index_;
        if (texture_index < textures.size() && textures[texture_index] != nullptr) {
            material->albedo_ = textures[texture_index];
        }

        const auto handle = scene.createEntity();
        ow::gfx::SkinnedMeshComponent component;
        component.mesh_ = mesh;
        component.model_ = model_holder;
        component.animator_ = animator;
        component.material_ = material;
        if (animator != nullptr) {
            // 组件每帧读取 animator 最新姿态
            component.pose_override_ = &animator->pose();
        }
        scene.getEntity(handle)->add<ow::gfx::SkinnedMeshComponent>(std::move(component));
    }

    // 地面棋盘：给模型一点参照
    {
        auto ground_material = std::make_shared<ow::gfx::Material>();
        ground_material->albedo_ = ow::gfx::Texture::createSolid(
            *device, glm::vec4(0.16f, 0.17f, 0.19f, 1.0f));
        ground_material->base_color_ = glm::vec3(0.5f);
        ground_material->roughness_ = 0.9f;
        ground_material->shading_ = ow::gfx::ShadingModel::Lambert;
        const auto handle = scene.createEntity();
        ow::gfx::MeshComponent ground;
        ground.mesh_ = ow::gfx::Mesh::createPlane(*device, 6.0f);
        ground.material_ = ground_material;
        scene.getEntity(handle)->add<ow::gfx::MeshComponent>(std::move(ground));
    }

    ow::gfx::Camera camera;
    camera.bindToWindow(window);  // 宽高比跟随窗口，避免拉伸模型比例
    // 长焦 + 远距离：MMD 默认视角接近正交，广角近距离会把腿拉长
    camera.setPerspective(30.0f, 0.1f, 100.0f);
    float yaw = 0.0f;
    float pitch = 0.12f;
    float distance = 5.0f;
    const glm::vec3 target{0.0f, 0.85f, 0.0f};

    ow::gfx::Renderer renderer(*device, OW_SHADER_DIR);
    renderer.setSunColor({1.0f, 0.98f, 0.95f}, 1.15f);
    renderer.setSunDirection(glm::normalize(glm::vec3{-0.4f, -0.9f, 0.35f}));
    renderer.setAmbient({0.34f, 0.37f, 0.44f});
    renderer.setShadowDistance(20.0f);

    ow::debug::DebugOverlay overlay(*device, window);
    overlay.setHud([] {
        ImGui::TextUnformatted("左键拖动旋转 / 滚轮缩放 / 空格暂停 / Esc 退出");
    });
    overlay.setPanel([&] {
        ImGui::Text("MMD 查看器");
        ImGui::Text("骨骼 %zu | 部件 %zu | 姿态 %s",
                    skeletal.skeleton_.boneCount(), skeletal.parts_.size(),
                    animator != nullptr ? (animator->clip() != nullptr ? "VMD" : "无")
                                        : "rest");
        if (animator != nullptr && animator->clip() != nullptr) {
            ImGui::Text("动作时间 %.2f / %.2f s", animator->time(),
                        animator->clip()->duration());
        }
        ImGui::Separator();
        if (morph_clip.has_value()) {
            ImGui::Checkbox("动作形态键", &use_motion_morphs);
        }
        if (morph_count > 0) {
            ImGui::Text("形态键（%zu 个，显示前 %zu）", morph_count,
                        std::min<std::size_t>(morph_count, 16));
            for (std::size_t i = 0; i < std::min<std::size_t>(morph_count, 16); ++i) {
                float value = manual_weights[i];
                ImGui::PushID(static_cast<int>(i));
                if (ImGui::SliderFloat(pmx.vertex_morphs_[i].name_.c_str(), &value, 0.0f,
                                       1.0f)) {
                    manual_weights[i] = value;
                }
                ImGui::PopID();
            }
        }
    });

    ow::input::Input input;
    bool paused = false;
    int frame = 0;
    auto last_time = std::chrono::steady_clock::now();
    auto start_time = last_time;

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
        if (input.keyPressed(ow::input::Key::Space)) {
            paused = !paused;
        }

        // 相机：左键拖动改朝向，滚轮改距离
        if (input.mouseButtonDown(ow::input::MouseButton::Left)) {
            const glm::vec2 delta = input.mouseDelta();
            yaw -= delta.x * 0.005f;
            pitch = std::clamp(pitch + delta.y * 0.005f, -0.4f, 1.2f);
        }
        distance = std::clamp(distance - input.wheelDelta() * 0.25f, 1.0f, 12.0f);
        const auto now = std::chrono::steady_clock::now();
        float delta_seconds = std::chrono::duration<float>(now - last_time).count();
        last_time = now;
        delta_seconds = std::clamp(delta_seconds, 0.0f, 0.1f);
        const float elapsed = std::chrono::duration<float>(now - start_time).count();
        const float orbit = options.spin_ ? elapsed * 0.4f : 0.0f;
        const float camera_yaw = yaw + orbit;
        const glm::vec3 offset{std::sin(camera_yaw) * std::cos(pitch) * distance,
                               std::sin(pitch) * distance + 0.9f,
                               std::cos(camera_yaw) * std::cos(pitch) * distance};
        camera.setPosition(target + offset);
        camera.setTarget(target);

        // 动画与形态键
        if (animator != nullptr && !paused) {
            animator->update(delta_seconds);
        }
        if (morph_clip.has_value() && use_motion_morphs) {
            morph_clip->sample(animator != nullptr ? animator->time() : elapsed,
                               morph_weights);
        } else {
            morph_weights = manual_weights;
        }
        for (const auto& mesh : meshes) {
            mesh->setMorphWeights(morph_weights);
        }

        if (!device->beginFrame()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            continue;
        }
        renderer.renderShadow(device->commandList(), scene, camera);
        renderer.prepareClusterCulling(device->commandList(), scene, camera);
        device->beginSwapchainPass();
        overlay.beginFrame();
        const ow::gfx::RendererStats stats =
            renderer.render(device->commandList(), device->extent(), scene, camera);
        overlay.setStats({.fps_ = delta_seconds > 0.0f ? 1.0f / delta_seconds : 0.0f,
                          .frame_ms_ = delta_seconds * 1000.0f,
                          .draw_calls_ = stats.draw_calls_,
                          .entity_count_ = static_cast<std::uint32_t>(scene.entityCount())});
        overlay.endFrame(device->commandList());
        device->endSwapchainPass();
        device->endFrame();

        ++frame;
        if (options.frames_ > 0 && frame >= options.frames_) {
            break;
        }
    }

    device->waitIdle();
    return 0;
}
