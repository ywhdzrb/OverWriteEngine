// 模型格式示例：同一场景加载 OBJ / GLB / FBX（Monkey 带节点变换）。
// 运行：ow_model_viewer [--frames N] [--no-validation]
// 操作：ESC 退出；相机缓慢环绕。
// 说明：模型由 examples/assets/models 提供（Blender 导出），OBJ 复用 torus.obj。

#include <ow/asset/asset_manager.hpp>
#include <ow/debug/overlay.hpp>
#include <ow/gfx/camera.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/mesh_loader.hpp>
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

#include <imgui.h>

#include <glm/glm.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>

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
    bool compress_textures = false;
    std::string model_;  // 可选：自定义模型路径（自动居中/缩放到 3m 高）
};

Options parseOptions(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--frames" && i + 1 < argc) {
            options.frames = std::atoi(argv[++i]);
        } else if (arg == "--no-validation") {
            options.validation = false;
        } else if (arg == "--compress") {
            options.compress_textures = true;
        } else if (arg == "--model" && i + 1 < argc) {
            options.model_ = argv[++i];
        } else if (arg == "--help") {
            std::printf("用法：ow_model_viewer [--model PATH] [--frames N] [--no-validation] "
                        "[--compress]\n");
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
    if (options.compress_textures) {
        ow::gfx::Texture::setCompressionEnabled(true);
    }

    ow::gfx::Platform platform;
    ow::gfx::Window window("OverWriteEngine 模型格式", 1280, 720);
    const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = options.validation,
    });
    device->setClearColor({.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f, .alpha_ = 1.0f});

    ow::gfx::Camera camera;
    camera.setPerspective(55.0f, 0.1f, 200.0f);
    camera.bindToWindow(window);

    const auto tiles_texture = ow::gfx::Texture::load(*device, assetPath("tiles.png"));
    const auto metal_texture = ow::gfx::Texture::load(*device, assetPath("metal.png"));
    const auto ground_mesh = ow::gfx::Mesh::createPlane(*device, 40.0f);

    const auto floor_material = std::make_shared<ow::gfx::Material>();
    floor_material->albedo_ = tiles_texture;
    floor_material->specular_ = 0.1f;
    floor_material->shininess_ = 24.0f;
    floor_material->uv_scale_ = {10.0f, 10.0f};

    const auto metal_material = std::make_shared<ow::gfx::Material>();
    metal_material->albedo_ = metal_texture;
    metal_material->base_color_ = {0.85f, 0.9f, 1.0f};
    metal_material->specular_ = 1.0f;
    metal_material->shininess_ = 80.0f;

    const auto orange_material = std::make_shared<ow::gfx::Material>();
    orange_material->base_color_ = {0.95f, 0.5f, 0.15f};
    orange_material->specular_ = 0.6f;
    orange_material->shininess_ = 40.0f;

    const auto blue_material = std::make_shared<ow::gfx::Material>();
    blue_material->base_color_ = {0.2f, 0.55f, 0.9f};
    blue_material->specular_ = 0.6f;
    blue_material->shininess_ = 40.0f;

    const auto white_material = std::make_shared<ow::gfx::Material>();
    white_material->base_color_ = {0.92f, 0.92f, 0.95f};
    white_material->specular_ = 0.35f;
    white_material->shininess_ = 40.0f;

    ow::scene::Scene scene;
    const auto ground = scene.createEntity();
    scene.getEntity(ground)->add<ow::gfx::MeshComponent>(ground_mesh, floor_material, "ground",
                                                         "floor");

    // 加载模型：loadMeshData 先给 AABB（用于贴地），再由 Mesh 上传
    const auto addModel = [&](const std::string& path,
                              const std::shared_ptr<ow::gfx::Material>& material, float x) {
        const ow::gfx::MeshData data = ow::gfx::loadMeshData(path);
        float min_y = std::numeric_limits<float>::max();
        for (const auto& vertex : data.vertices_) {
            min_y = std::min(min_y, vertex.position_.y);
        }
        auto mesh = std::make_shared<ow::gfx::Mesh>(*device, data.vertices_, data.indices_);
        const auto handle = scene.createEntity();
        auto* entity = scene.getEntity(handle);
        entity->transform().position_ = {x, -min_y + 0.02f, 8.0f};
        entity->add<ow::gfx::MeshComponent>(mesh, material, path, "metal");
        return handle;
    };

    // 自定义模型：按 AABB 居中并缩放到 3m 高；按 primitive 拆子网格 + 材质/贴图
    struct ModelInfo {
        std::vector<ow::life::Handle<ow::scene::Entity>> handles_;
        std::size_t vertices_ = 0;
        std::size_t triangles_ = 0;
        float height_ = 0.0f;
        std::size_t textures_ = 0;
    };
    const auto addFittedModel = [&](const std::string& path,
                                    const std::shared_ptr<ow::gfx::Material>& fallback) {
        const std::vector<ow::gfx::SubMeshData> parts = ow::gfx::loadModelParts(path);
        glm::vec3 minimum{std::numeric_limits<float>::max()};
        glm::vec3 maximum{std::numeric_limits<float>::lowest()};
        std::size_t vertex_count = 0;
        std::size_t triangle_count = 0;
        for (const auto& part : parts) {
            vertex_count += part.geometry_.vertices_.size();
            triangle_count += part.geometry_.indices_.size() / 3;
            for (const auto& vertex : part.geometry_.vertices_) {
                minimum = glm::min(minimum, vertex.position_);
                maximum = glm::max(maximum, vertex.position_);
            }
        }
        if (parts.empty()) {
            throw std::runtime_error(std::format("模型没有可渲染的子网格：{}", path));
        }
        const glm::vec3 size = maximum - minimum;
        const glm::vec3 center = (minimum + maximum) * 0.5f;
        const float max_dimension = std::max({size.x, size.y, size.z});
        const float scale = max_dimension > 1e-4f ? 3.0f / max_dimension : 1.0f;
        const glm::vec3 position{-center.x * scale, -minimum.y * scale + 0.02f,
                                 -center.z * scale};

        ModelInfo info;
        info.vertices_ = vertex_count;
        info.triangles_ = triangle_count;
        info.height_ = size.y * scale;
        std::size_t texture_count = 0;
        // 同一张贴图被多个材质引用时只上传一次
        std::unordered_map<const ow::gfx::ModelImage*, std::shared_ptr<ow::gfx::Texture>>
            texture_cache;

        for (const ow::gfx::SubMeshData& part : parts) {
            std::shared_ptr<ow::gfx::Material> material = fallback;
            if (!part.material_.name_.empty() || part.material_.albedo_image_ != nullptr ||
                part.material_.normal_image_ != nullptr ||
                part.material_.metallic_roughness_image_ != nullptr ||
                part.material_.emissive_image_ != nullptr ||
                part.material_.emissive_color_ != glm::vec3(0.0f) ||
                part.material_.alpha_blend_ ||
                part.material_.base_color_ != glm::vec4(1.0f)) {
                material = std::make_shared<ow::gfx::Material>();
                material->shading_ = ow::gfx::ShadingModel::Pbr;
                material->base_color_ = glm::vec3(part.material_.base_color_);
                material->metallic_ = part.material_.metallic_;
                material->roughness_ = part.material_.roughness_;
                material->alpha_cutoff_ = part.material_.alpha_cutoff_;
                material->double_sided_ = part.material_.double_sided_;
                if (part.material_.alpha_blend_) {
                    // 小于 1 才会进透明 pass；贴图 alpha 在着色器里再乘一次
                    material->alpha_ = std::min(part.material_.base_color_.a, 0.99f);
                }
                if (part.material_.albedo_image_ != nullptr) {
                    const ow::gfx::ModelImage* image = part.material_.albedo_image_.get();
                    const auto cached = texture_cache.find(image);
                    if (cached != texture_cache.end()) {
                        material->albedo_ = cached->second;
                    } else {
                        auto texture = ow::gfx::Texture::create(
                            *device, image->pixels_, image->width_, image->height_, true);
                        texture_cache.emplace(image, texture);
                        material->albedo_ = texture;
                        ++texture_count;
                    }
                }
                // 切线空间法线贴图（线性格式；不能按 sRGB 上传）
                if (part.material_.normal_image_ != nullptr) {
                    const ow::gfx::ModelImage* image = part.material_.normal_image_.get();
                    const auto cached = texture_cache.find(image);
                    if (cached != texture_cache.end()) {
                        material->normal_ = cached->second;
                    } else {
                        auto texture = ow::gfx::Texture::create(
                            *device, image->pixels_, image->width_, image->height_, false);
                        texture_cache.emplace(image, texture);
                        material->normal_ = texture;
                        ++texture_count;
                    }
                }
                // glTF ORM：G=roughness、B=metallic、R=AO（线性格式）
                if (part.material_.metallic_roughness_image_ != nullptr) {
                    const ow::gfx::ModelImage* image =
                        part.material_.metallic_roughness_image_.get();
                    const auto cached = texture_cache.find(image);
                    if (cached != texture_cache.end()) {
                        material->metallic_roughness_ = cached->second;
                    } else {
                        auto texture = ow::gfx::Texture::create(
                            *device, image->pixels_, image->width_, image->height_, false);
                        texture_cache.emplace(image, texture);
                        material->metallic_roughness_ = texture;
                        ++texture_count;
                    }
                }
                // 环境光遮蔽贴图（R 通道，线性格式）
                if (part.material_.occlusion_image_ != nullptr) {
                    const ow::gfx::ModelImage* image = part.material_.occlusion_image_.get();
                    const auto cached = texture_cache.find(image);
                    if (cached != texture_cache.end()) {
                        material->occlusion_ = cached->second;
                    } else {
                        auto texture = ow::gfx::Texture::create(
                            *device, image->pixels_, image->width_, image->height_, false);
                        texture_cache.emplace(image, texture);
                        material->occlusion_ = texture;
                        ++texture_count;
                    }
                }
                // 自发光：贴图 × 因子；无贴图时把因子交给 Material::emission_，
                // renderer 会用 1x1 HDR 纹理绑定，避免 8 位纯色纹理截断 HDR。
                if (part.material_.emissive_image_ != nullptr) {
                    const ow::gfx::ModelImage* image = part.material_.emissive_image_.get();
                    const auto cached = texture_cache.find(image);
                    if (cached != texture_cache.end()) {
                        material->emissive_ = cached->second;
                    } else {
                        auto texture = ow::gfx::Texture::create(
                            *device, image->pixels_, image->width_, image->height_, true);
                        texture_cache.emplace(image, texture);
                        material->emissive_ = texture;
                        ++texture_count;
                    }
                    material->emissive_factor_ = part.material_.emissive_color_;
                    // SDF/GI 代表色：贴图平均色 × 因子（近似，纹理过大时逐像素扫描）
                    const std::size_t pixel_count = image->pixels_.size() / 4;
                    if (pixel_count > 0) {
                        // SDF 代表色最多采样 64K 像素，避免 4K 贴图逐像素扫描
                        const std::size_t step =
                            std::max<std::size_t>(1, pixel_count / 65536);
                        double red = 0.0;
                        double green = 0.0;
                        double blue = 0.0;
                        std::size_t sampled = 0;
                        for (std::size_t p = 0; p < image->pixels_.size(); p += 4 * step) {
                            red += std::to_integer<int>(image->pixels_[p]);
                            green += std::to_integer<int>(image->pixels_[p + 1]);
                            blue += std::to_integer<int>(image->pixels_[p + 2]);
                            ++sampled;
                        }
                        const double scale =
                            1.0 / (static_cast<double>(sampled) * 255.0);
                        material->emission_ =
                            glm::vec3(static_cast<float>(red * scale),
                                      static_cast<float>(green * scale),
                                      static_cast<float>(blue * scale)) *
                            part.material_.emissive_color_;
                    }
                } else if (part.material_.emissive_color_ != glm::vec3(0.0f)) {
                    material->emission_ = part.material_.emissive_color_;
                }
            }

            auto mesh = std::make_shared<ow::gfx::Mesh>(*device, part.geometry_.vertices_,
                                                        part.geometry_.indices_);
            const auto handle = scene.createEntity();
            auto* entity = scene.getEntity(handle);
            entity->transform().scale_ = glm::vec3(scale);
            entity->transform().position_ = position;
            entity->add<ow::gfx::MeshComponent>(mesh, material, path,
                                                part.material_.name_);
            info.handles_.push_back(handle);
        }
        info.textures_ = texture_count;
        return info;
    };

    bool custom_model = false;
    ModelInfo custom_info{};
    std::string custom_name;
    ow::life::Handle<ow::scene::Entity> torus{};
    if (!options.model_.empty()) {
        custom_model = true;
        custom_info = addFittedModel(options.model_, white_material);
        custom_name = std::filesystem::path(options.model_).filename().string();
    } else {
        torus = addModel(assetPath("torus.obj"), metal_material, -6.0f);
        addModel(assetPath("models/Box.glb"), blue_material, -2.0f);
        addModel(assetPath("models/Monkey.glb"), orange_material, 2.0f);
        addModel(assetPath("models/Monkey.fbx"), orange_material, 6.0f);
    }

    ow::gfx::Renderer renderer(*device, OW_SHADER_DIR);
    renderer.setSunDirection(glm::normalize(glm::vec3{-0.35f, 0.9f, 0.4f}));
    renderer.setSunColor({1.0f, 0.95f, 0.87f}, 1.55f);
    renderer.setAmbient({0.24f, 0.27f, 0.33f});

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
        overlay->setHud([&, custom_model, custom_info, custom_name]() {
            auto* draw = ImGui::GetBackgroundDrawList();
            if (custom_model) {
                const std::string line = std::format(
                    "{}：{} 顶点 / {} 三角形 / {} 贴图（缩放后高 {:.2f}m）", custom_name,
                    custom_info.vertices_, custom_info.triangles_, custom_info.textures_,
                    custom_info.height_);
                draw->AddText({20.0f, 18.0f}, IM_COL32(255, 255, 255, 235), line.c_str());
                draw->AddText({20.0f, 44.0f}, IM_COL32(190, 200, 215, 210),
                              "自动居中/缩放；Esc 退出");
            } else {
                draw->AddText({20.0f, 18.0f}, IM_COL32(255, 255, 255, 235),
                              "左：FBX Monkey / GLB Monkey    中：GLB Box    右：OBJ Torus");
                draw->AddText({20.0f, 44.0f}, IM_COL32(190, 200, 215, 210),
                              "Mesh::load 按扩展名分发 .obj / .gltf / .glb / .fbx（Esc 退出）");
            }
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
        if (custom_model) {
            const float angle = seconds * 0.2f;
            camera.setPosition({std::sin(angle) * 6.0f, 2.8f, std::cos(angle) * 6.0f});
            camera.setTarget({0.0f, 1.4f, 0.0f});
            const glm::quat rotation =
                glm::angleAxis(seconds * 0.12f, glm::vec3(0.0f, 1.0f, 0.0f));
            for (const auto& handle : custom_info.handles_) {
                if (ow::scene::Entity* entity = scene.getEntity(handle);
                    entity != nullptr) {
                    entity->transform().rotation_ = rotation;
                }
            }
        } else {
            const float sway = std::sin(seconds * 0.22f) * 0.5f;
            camera.setPosition({std::sin(sway) * 13.5f, 3.8f, 8.0f - std::cos(sway) * 13.0f});
            camera.setTarget({0.0f, 1.2f, 8.0f});
            // OBJ 环面中心在原点，可安全自转
            if (ow::scene::Entity* entity = scene.getEntity(torus); entity != nullptr) {
                entity->transform().rotation_ =
                    glm::angleAxis(seconds * 0.5f, glm::vec3(0.0f, 1.0f, 0.0f));
            }
        }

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
            OW_LOG_INFO("FPS {:.1f}（实体 {}，draw {}）", frames_since_log / elapsed,
                        scene.entityCount(), stats.draw_calls_);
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
