// 程序化森林示例：源自作者的原型项目 vulkan-atelier 的地形与世界生成，接入引擎的 IBL、
// 定向光阴影、Bloom/ACES 后处理与静态网格批处理。
// 运行：ow_forest_demo [--frames N] [--no-validation]
// 操作：WASD 平移 / Q E 升降 / 方向键转向（按键后退出自动巡航）；F1 面板；ESC 退出。

#include <ow/debug/overlay.hpp>
#include <ow/gfx/camera.hpp>
#include <ow/gfx/environment.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/post_process.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/texture.hpp>
#include <ow/gfx/window.hpp>
#include <ow/input.hpp>
#include <ow/log.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <imgui.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "terrain.hpp"
#include "world_gen.hpp"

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
        const std::string_view argument{argv[i]};
        if (argument == "--frames" && i + 1 < argc) {
            options.frames = std::atoi(argv[++i]);
        } else if (argument == "--no-validation") {
            options.validation = false;
        }
    }
    return options;
}

std::string assetPath(std::string_view relative) {
    return std::string(OW_ASSET_DIR) + "/" + std::string(relative);
}

// 地形细节纹理：多尺度 value noise 灰度图，避免大地表在近处完全没有细节
std::shared_ptr<ow::gfx::Texture> createGroundDetailTexture(ow::rhi::Device& device) {
    constexpr int SIZE = 256;
    const auto lattice = [](int x, int y) {
        std::uint32_t h = static_cast<std::uint32_t>(x) * 374761393u +
                          static_cast<std::uint32_t>(y) * 668265263u;
        h = (h ^ (h >> 13)) * 1274126177u;
        return static_cast<float>((h ^ (h >> 16)) & 0xffffu) / 65535.0f;
    };
    const auto smoothNoise = [&](float x, float y, float frequency) {
        const float fx = x * frequency;
        const float fy = y * frequency;
        const int ix = static_cast<int>(std::floor(fx));
        const int iy = static_cast<int>(std::floor(fy));
        float tx = fx - static_cast<float>(ix);
        float ty = fy - static_cast<float>(iy);
        tx = tx * tx * (3.0f - 2.0f * tx);
        ty = ty * ty * (3.0f - 2.0f * ty);
        const float a = lattice(ix, iy);
        const float b = lattice(ix + 1, iy);
        const float c = lattice(ix, iy + 1);
        const float d = lattice(ix + 1, iy + 1);
        return glm::mix(glm::mix(a, b, tx), glm::mix(c, d, tx), ty);
    };
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(SIZE) * SIZE * 4U, 255);
    for (int y = 0; y < SIZE; ++y) {
        for (int x = 0; x < SIZE; ++x) {
            const float u = static_cast<float>(x) / SIZE;
            const float v = static_cast<float>(y) / SIZE;
            const float coarse = smoothNoise(u, v, 96.0f);
            const float medium = smoothNoise(u, v, 260.0f);
            const float fine = smoothNoise(u, v, 620.0f);
            const float value = 0.82f + 0.07f * coarse + 0.04f * medium + 0.03f * fine;
            const auto gray = static_cast<std::uint8_t>(std::clamp(value, 0.0f, 1.0f) * 255.0f);
            const std::size_t index = (static_cast<std::size_t>(y) * SIZE + x) * 4U;
            pixels[index + 0] = gray;
            pixels[index + 1] = gray;
            pixels[index + 2] = gray;
            pixels[index + 3] = 255;
        }
    }
    ow::rhi::TextureDesc desc{};
    desc.size_ = {SIZE, SIZE};
    desc.format_ = ow::rhi::TextureFormat::Rgba8Unorm;
    desc.pixels_ = std::as_bytes(std::span(pixels));
    desc.generateMipmaps_ = true;
    return std::make_shared<ow::gfx::Texture>(device.createTexture(desc));
}

// 水面法线：整数频率的正弦波叠加，保证平铺无缝
std::shared_ptr<ow::gfx::Texture> createWaterNormalTexture(ow::rhi::Device& device) {
    constexpr int SIZE = 256;
    constexpr float TAU = 6.28318530718f;
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(SIZE) * SIZE * 4U, 255);
    for (int y = 0; y < SIZE; ++y) {
        for (int x = 0; x < SIZE; ++x) {
            const float u = static_cast<float>(x) / SIZE;
            const float v = static_cast<float>(y) / SIZE;
            const float dx = 0.030f * std::sin(u * TAU * 2.0f + v * TAU * 1.0f) +
                             0.014f * std::sin(u * TAU * 4.0f - v * TAU * 3.0f) +
                             0.007f * std::sin(u * TAU * 7.0f + v * TAU * 5.0f);
            const float dz = 0.030f * std::cos(v * TAU * 2.0f - u * TAU * 1.0f) +
                             0.014f * std::cos(v * TAU * 4.0f + u * TAU * 2.0f) +
                             0.007f * std::cos(v * TAU * 6.0f - u * TAU * 5.0f);
            const glm::vec3 normal = glm::normalize(glm::vec3(dx, 1.0f, dz));
            const std::size_t index = (static_cast<std::size_t>(y) * SIZE + x) * 4U;
            pixels[index + 0] =
                static_cast<std::uint8_t>((normal.x * 0.5f + 0.5f) * 255.0f);
            pixels[index + 1] =
                static_cast<std::uint8_t>((normal.y * 0.5f + 0.5f) * 255.0f);
            pixels[index + 2] =
                static_cast<std::uint8_t>((normal.z * 0.5f + 0.5f) * 255.0f);
            pixels[index + 3] = 255;
        }
    }
    ow::rhi::TextureDesc desc{};
    desc.size_ = {SIZE, SIZE};
    desc.format_ = ow::rhi::TextureFormat::Rgba8Unorm;
    desc.pixels_ = std::as_bytes(std::span(pixels));
    desc.generateMipmaps_ = true;
    return std::make_shared<ow::gfx::Texture>(device.createTexture(desc));
}

} // namespace

int main(int argc, char** argv) {
    const Options options = parseOptions(argc, argv);

    ow::gfx::Platform platform;
    ow::gfx::Window window("OverWriteEngine 程序化森林", 1600, 900);
    const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = options.validation,
        .sample_count_ = 1,  // 后处理链使用 1x 场景目标
    });
    device->setClearColor({.red_ = 0.06f, .green_ = 0.08f, .blue_ = 0.11f, .alpha_ = 1.0f});

    ow::input::Input input;

    // 场景颜色走 RGBA16F：Bloom 与 ACES 在 HDR 范围内工作
    auto renderer = std::make_unique<ow::gfx::Renderer>(
        *device, OW_SHADER_DIR, ow::rhi::RenderTargetFormat::Rgba16Float);
    renderer->setSunDirection(glm::normalize(glm::vec3{0.42f, 0.46f, 0.35f}));
    renderer->setSunColor({1.0f, 0.96f, 0.88f}, 1.75f);
    renderer->setAmbient({0.015f, 0.02f, 0.025f});

    const auto environment =
        ow::gfx::Environment::load(*device, assetPath("hdri/forest_slope_2k.hdr"));
    renderer->setEnvironment(environment->radiance(), environment->irradiance(),
                             environment->prefiltered());
    if (environment->sunIntensity() > 0.0f) {
        renderer->setSunDirection(environment->sunDirection());
        renderer->setSunColor(environment->sunColor(),
                              std::clamp(environment->sunIntensity(), 1.0f, 3.0f));
    }

    // ===== 世界几何 =====
    const auto start_time_geometry = std::chrono::steady_clock::now();
    const forest_demo::WorldGeometry geometry = forest_demo::buildWorldGeometry(288);
    const float geometry_ms = std::chrono::duration<float>(std::chrono::steady_clock::now() -
                                                           start_time_geometry)
                                  .count() *
                              1000.0f;
    OW_LOG_INFO("世界生成：地形 {} 顶点 / {} 棵树 / {} 块岩石 / {} 簇草（{:.0f} ms）",
                geometry.terrain_vertices, geometry.tree_count, geometry.rock_count,
                geometry.grass_count, geometry_ms);

    const auto upload = [&](const ow::gfx::MeshData& data) {
        return std::make_shared<ow::gfx::Mesh>(*device, data.vertices_, data.indices_);
    };
    const auto terrain_mesh = upload(geometry.terrain);
    const auto trunk_mesh = upload(geometry.trunks);
    const auto crown_mesh = upload(geometry.crowns);
    const auto trunk_lod_mesh = upload(geometry.trunks_lod);
    const auto crown_lod_mesh = upload(geometry.crowns_lod);
    std::vector<std::shared_ptr<ow::gfx::Mesh>> trunk_variants;
    std::vector<std::shared_ptr<ow::gfx::Mesh>> crown_variants;
    std::vector<std::shared_ptr<ow::gfx::Mesh>> trunk_variants_lod;
    std::vector<std::shared_ptr<ow::gfx::Mesh>> crown_variants_lod;
    for (const auto& data : geometry.trunk_variants) {
        trunk_variants.push_back(upload(data));
    }
    for (const auto& data : geometry.crown_variants) {
        crown_variants.push_back(upload(data));
    }
    for (const auto& data : geometry.trunk_variants_lod) {
        trunk_variants_lod.push_back(upload(data));
    }
    for (const auto& data : geometry.crown_variants_lod) {
        crown_variants_lod.push_back(upload(data));
    }
    const auto rock_mesh = upload(geometry.rocks);
    const auto grass_mesh = upload(geometry.grass);
    const auto water_mesh = upload(geometry.water);
    const auto ground_texture = createGroundDetailTexture(*device);
    const auto water_normal_texture = createWaterNormalTexture(*device);

    // ===== 材质 =====
    auto terrain_material = std::make_shared<ow::gfx::Material>();
    terrain_material->albedo_ = ground_texture;
    terrain_material->shading_ = ow::gfx::ShadingModel::Pbr;
    terrain_material->metallic_ = 0.0f;
    terrain_material->roughness_ = 0.92f;
    terrain_material->ao_ = 1.0f;
    terrain_material->double_sided_ = false;

    auto trunk_material = std::make_shared<ow::gfx::Material>();
    trunk_material->shading_ = ow::gfx::ShadingModel::Pbr;
    trunk_material->metallic_ = 0.0f;
    trunk_material->roughness_ = 0.85f;
    trunk_material->ao_ = 1.0f;
    trunk_material->double_sided_ = false;

    auto crown_material = std::make_shared<ow::gfx::Material>();
    crown_material->shading_ = ow::gfx::ShadingModel::Pbr;
    crown_material->metallic_ = 0.0f;
    crown_material->roughness_ = 0.78f;
    crown_material->ao_ = 1.0f;
    crown_material->double_sided_ = true;

    auto rock_material = std::make_shared<ow::gfx::Material>();
    rock_material->shading_ = ow::gfx::ShadingModel::Pbr;
    rock_material->metallic_ = 0.0f;
    rock_material->roughness_ = 0.7f;
    rock_material->ao_ = 1.0f;
    rock_material->double_sided_ = false;

    auto grass_material = std::make_shared<ow::gfx::Material>();
    grass_material->shading_ = ow::gfx::ShadingModel::Pbr;
    grass_material->metallic_ = 0.0f;
    grass_material->roughness_ = 0.85f;
    grass_material->ao_ = 1.0f;
    grass_material->double_sided_ = true;

    auto water_material = std::make_shared<ow::gfx::Material>();
    water_material->base_color_ = {0.022f, 0.060f, 0.085f};
    water_material->alpha_ = 0.95f;
    water_material->shading_ = ow::gfx::ShadingModel::Pbr;
    water_material->metallic_ = 0.03f;
    water_material->roughness_ = 0.09f;
    water_material->ao_ = 1.0f;
    water_material->normal_ = water_normal_texture;
    water_material->reflectivity_ = 0.45f;
    water_material->uv_scale_ = {10.0f, 10.0f};
    water_material->double_sided_ = false;

    ow::scene::Scene scene;
    const auto add_entity = [&](const std::shared_ptr<ow::gfx::Mesh>& mesh,
                                const std::shared_ptr<ow::gfx::Material>& material,
                                const glm::vec3& position, const glm::vec3& scale) {
        const auto handle = scene.createEntity();
        auto* entity = scene.getEntity(handle);
        entity->transform().position_ = position;
        entity->transform().scale_ = scale;
        entity->add<ow::gfx::MeshComponent>(mesh, material, "world", "world");
        return handle;
    };

    add_entity(terrain_mesh, terrain_material, {0.0f, 0.0f, 0.0f}, glm::vec3(1.0f));
    // 逐树 LOD：每棵树独立实体 + MeshComponent LOD 链（高/低模按距离切换）
    const auto add_tree_entity = [&](const glm::mat4& transform,
                                     const std::shared_ptr<ow::gfx::Mesh>& high_mesh,
                                     const std::shared_ptr<ow::gfx::Mesh>& low_mesh,
                                     const std::shared_ptr<ow::gfx::Material>& material) {
        const auto handle = scene.createEntity();
        auto* entity = scene.getEntity(handle);
        entity->setStatic(true);  // 静态树进空间网格
        const glm::vec3 column0 = glm::vec3(transform[0]);
        const glm::vec3 column1 = glm::vec3(transform[1]);
        const glm::vec3 column2 = glm::vec3(transform[2]);
        const glm::vec3 scale{glm::length(column0), glm::length(column1),
                              glm::length(column2)};
        const glm::mat3 basis{column0 / std::max(scale.x, 1e-5f),
                              column1 / std::max(scale.y, 1e-5f),
                              column2 / std::max(scale.z, 1e-5f)};
        entity->transform().position_ = glm::vec3(transform[3]);
        entity->transform().rotation_ = glm::quat_cast(basis);
        entity->transform().scale_ = scale;
        auto& component =
            entity->add<ow::gfx::MeshComponent>(high_mesh, material, "world", "world");
        component.lod_meshes_ = {high_mesh, low_mesh};
        component.lod_max_distances_ = {60.0f, 1.0e9f};
        return handle;
    };
    for (const auto& tree : geometry.trees) {
        const auto trunk_index = static_cast<std::size_t>(tree.trunk_variant_);
        const auto crown_index = static_cast<std::size_t>(tree.crown_variant_);
        add_tree_entity(tree.trunk_transform_, trunk_variants[trunk_index],
                        trunk_variants_lod[trunk_index], trunk_material);
        add_tree_entity(tree.crown_transform_, crown_variants[crown_index],
                        crown_variants_lod[crown_index], crown_material);
    }
    add_entity(rock_mesh, rock_material, {0.0f, 0.0f, 0.0f}, glm::vec3(1.0f));
    add_entity(grass_mesh, grass_material, {0.0f, 0.0f, 0.0f}, glm::vec3(1.0f));
    add_entity(water_mesh, water_material,
               {150.0f, forest_demo::kLakeWaterY, 30.0f}, {101.0f, 1.0f, 66.0f});

    // ===== 相机与后处理 =====
    ow::gfx::Camera camera;
    camera.setPerspective(52.0f, 0.2f, 1200.0f);
    camera.bindToWindow(window);
    glm::vec3 camera_position{0.0f, 46.0f, 165.0f};
    glm::vec3 camera_target{0.0f, 8.0f, -30.0f};
    camera.setPosition(camera_position);
    camera.setTarget(camera_target);

    ow::rhi::Extent2D scene_extent = device->extent();
    const auto create_scene_targets = [&]() {
        std::array<std::unique_ptr<ow::rhi::RenderTarget>, 2> targets{
            device->createRenderTarget({.size_ = scene_extent,
                                        .format_ = ow::rhi::RenderTargetFormat::Rgba16Float}),
            device->createRenderTarget(
                {.size_ = scene_extent,
                 .format_ = ow::rhi::RenderTargetFormat::Depth32Float})};
        return targets;
    };
    auto scene_targets = create_scene_targets();
    ow::gfx::PostProcess post_process(*device, OW_SHADER_DIR, scene_extent);
    post_process.setExposure(environment->recommendedExposure());

    // ===== 调试 UI =====
    std::unique_ptr<ow::debug::DebugOverlay> overlay;
    try {
        overlay = std::make_unique<ow::debug::DebugOverlay>(*device, window);
        overlay->setVisible(false);
        overlay->setHud([]() {
            const ImVec2 display = ImGui::GetIO().DisplaySize;
            auto* draw = ImGui::GetBackgroundDrawList();
            draw->AddText({20.0f, 18.0f}, IM_COL32(255, 255, 255, 235),
                          "程序化森林：地形 + 冷杉林 + 湖泊");
            draw->AddText({20.0f, 40.0f}, IM_COL32(190, 200, 215, 210),
                          "IBL 环境光 · 定向光阴影 · Bloom/ACES · 静态网格批处理");
            draw->AddText({20.0f, display.y - 34.0f}, IM_COL32(190, 200, 215, 205),
                          "WASD 平移 / Q E 升降 / 方向键转向 / F1 统计 / ESC 退出");
        });
        overlay->setPanel([&]() {
            ImGui::Text("地形：%zu 顶点", geometry.terrain_vertices);
            ImGui::Text("树木：%zu 棵（2 批合并绘制）", geometry.tree_count);
            ImGui::Text("岩石：%zu 块", geometry.rock_count);
            ImGui::Text("草簇：%zu 簇", geometry.grass_count);
            ImGui::Separator();
            ImGui::Text("相机：%.1f, %.1f, %.1f", camera_position.x, camera_position.y,
                        camera_position.z);
            ImGui::Text("世界半径：%.0f m", forest_demo::kWorldRadius);
            ImGui::Text("世界生成耗时：%.0f ms", geometry_ms);
        });
    } catch (const std::exception& error) {
        OW_LOG_WARN("调试 UI 初始化失败（忽略）：{}", error.what());
    }

    // ===== 主循环 =====
    auto last_time = std::chrono::steady_clock::now();
    auto start_time = last_time;
    auto fps_window = last_time;
    int frames_since_log = 0;
    int frame = 0;
    bool manual_camera = false;
    float yaw = 0.0f;
    float pitch = -0.2f;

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
        if (input.keyPressed(ow::input::Key::F1)) {
            if (overlay) {
                overlay->setVisible(!overlay->visible());
            }
        }

        const auto now = std::chrono::steady_clock::now();
        float delta_seconds = std::chrono::duration<float>(now - last_time).count();
        last_time = now;
        delta_seconds = std::clamp(delta_seconds, 0.0f, 0.1f);
        const float seconds =
            std::chrono::duration<float>(now - start_time).count();

        // 输入：任意移动键切换为手动巡航，否则相机绕谷地缓慢环绕
        glm::vec3 look_direction = glm::normalize(camera_target - camera_position);
        const bool camera_input =
            input.keyDown(ow::input::Key::W) || input.keyDown(ow::input::Key::A) ||
            input.keyDown(ow::input::Key::S) || input.keyDown(ow::input::Key::D) ||
            input.keyDown(ow::input::Key::Q) || input.keyDown(ow::input::Key::E) ||
            input.keyDown(ow::input::Key::Left) || input.keyDown(ow::input::Key::Right) ||
            input.keyDown(ow::input::Key::Up) || input.keyDown(ow::input::Key::Down);
        if (camera_input && !manual_camera) {
            manual_camera = true;
            yaw = std::atan2(look_direction.x, -look_direction.z);
            pitch = std::asin(std::clamp(look_direction.y, -1.0f, 1.0f));
        }
        if (manual_camera) {
            const float turn_speed = 1.1f * delta_seconds;
            if (input.keyDown(ow::input::Key::Left)) {
                yaw += turn_speed;
            }
            if (input.keyDown(ow::input::Key::Right)) {
                yaw -= turn_speed;
            }
            if (input.keyDown(ow::input::Key::Up)) {
                pitch = std::min(pitch + turn_speed, 1.2f);
            }
            if (input.keyDown(ow::input::Key::Down)) {
                pitch = std::max(pitch - turn_speed, -1.2f);
            }
            const glm::vec3 forward{std::sin(yaw) * std::cos(pitch), std::sin(pitch),
                                    -std::cos(yaw) * std::cos(pitch)};
            const glm::vec3 right = glm::normalize(
                glm::cross(forward, glm::vec3{0.0f, 1.0f, 0.0f}));
            const float speed = (input.keyDown(ow::input::Key::LeftShift) ? 95.0f : 32.0f) *
                                delta_seconds;
            if (input.keyDown(ow::input::Key::W)) {
                camera_position += forward * speed;
            }
            if (input.keyDown(ow::input::Key::S)) {
                camera_position -= forward * speed;
            }
            if (input.keyDown(ow::input::Key::D)) {
                camera_position += right * speed;
            }
            if (input.keyDown(ow::input::Key::A)) {
                camera_position -= right * speed;
            }
            if (input.keyDown(ow::input::Key::E)) {
                camera_position.y += speed;
            }
            if (input.keyDown(ow::input::Key::Q)) {
                camera_position.y -= speed;
            }
            // 高度不低于地形 + 2m
            camera_position.y = std::max(
                camera_position.y,
                forest_demo::terrainHeightVisual(camera_position.x, camera_position.z) + 2.0f);
            camera_target = camera_position + forward;
        } else {
            // 低空掠过树冠，视线横穿谷地并带出东侧湖面
            const float orbit = seconds * 0.04f;
            camera_position = {std::sin(orbit) * 118.0f, 31.0f + std::sin(orbit * 1.7f) * 5.0f,
                               86.0f + std::cos(orbit) * 52.0f};
            camera_target = {20.0f + std::sin(orbit * 0.6f) * 30.0f, 9.0f, -35.0f};
            // 树木 LOD 由每棵树的 MeshComponent LOD 链按相机距离自动切换
        }
        camera.setPosition(camera_position);
        camera.setTarget(camera_target);

        if (!device->beginFrame()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            continue;
        }
        const ow::rhi::Extent2D extent = device->extent();
        if (extent.width_ != scene_extent.width_ || extent.height_ != scene_extent.height_) {
            device->waitIdle();
            scene_extent = extent;
            scene_targets = create_scene_targets();
            post_process.resize(scene_extent);
        }

        ow::rhi::CommandList& commands = device->commandList();
        // 阴影跟随相机前方，覆盖近景森林
        const glm::vec3 shadow_center{
            camera_position.x + look_direction.x * 70.0f, 0.0f,
            camera_position.z + look_direction.z * 70.0f};
        renderer->renderShadow(commands, scene, camera);

        // 场景 pass（HDR）：天空 → 不透明 → 透明
        std::array<ow::rhi::RenderTarget*, 1> color_targets{scene_targets[0].get()};
        ow::rhi::RenderPassDesc scene_pass{};
        scene_pass.color_targets_ = color_targets;
        scene_pass.depth_target_ = scene_targets[1].get();
        scene_pass.clear_color_enabled_ = true;
        scene_pass.clear_color_ = {.red_ = 0.06f, .green_ = 0.08f, .blue_ = 0.11f,
                                   .alpha_ = 1.0f};
        renderer->prepareClusterCulling(commands, scene, camera);
        commands.beginPass(scene_pass);
        renderer->drawSky(commands);
        const ow::gfx::RendererStats stats =
            renderer->render(commands, extent, scene, camera);
        commands.endPass();

        // Bloom（HDR）→ 交换链合成（ACES）
        post_process.prepare(commands, *scene_targets[0]);

        device->beginSwapchainPass();
        post_process.composite(commands, *scene_targets[0]);
        if (overlay) {
            overlay->beginFrame();
            const float elapsed =
                std::chrono::duration<float>(now - fps_window).count();
            overlay->setStats(
                {.fps_ = elapsed > 0.0f ? frames_since_log / elapsed : 0.0f,
                 .frame_ms_ = delta_seconds * 1000.0f,
                 .draw_calls_ = stats.draw_calls_,
                 .entity_count_ = static_cast<std::uint32_t>(scene.entityCount())});
            overlay->endFrame(commands);
        }
        device->endSwapchainPass();
        device->endFrame();

        ++frame;
        ++frames_since_log;
        if (frames_since_log >= 120) {
            OW_LOG_INFO("FPS：{:.0f}", frames_since_log /
                                           std::max(std::chrono::duration<float>(
                                                        std::chrono::steady_clock::now() -
                                                        fps_window)
                                                        .count(),
                                                    1e-4f));
            frames_since_log = 0;
            fps_window = std::chrono::steady_clock::now();
        }
        if (options.frames > 0 && frame >= options.frames) {
            break;
        }
    }

    device->waitIdle();
    OW_LOG_INFO("干净退出：共渲染 {} 帧", frame);
    return 0;
}
