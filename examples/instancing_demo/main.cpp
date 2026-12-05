// 实例化渲染示例：1600 个共享网格+材质的球体 + 三级 LOD。
// 运行：ow_instancing_demo [--frames N] [--no-validation]
// 操作：ESC 退出；I 键切换实例化（对比 draw call）。
// 验证点：开启实例化后 draw call 从数千降到个位数（HUD/日志可见）。

#include <ow/asset/asset_manager.hpp>
#include <ow/asset/hot_reloader.hpp>
#include <ow/debug/overlay.hpp>
#include <ow/gfx/camera.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/hot_assets.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/texture.hpp>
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
#include <filesystem>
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

namespace {

struct Options {
    int frames = 0;
    bool validation = true;
    bool instancing = true;
    bool snap_test = false;
    int entity_count = 1600;
};

Options parseOptions(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--frames" && i + 1 < argc) {
            options.frames = std::atoi(argv[++i]);
        } else if (arg == "--no-validation") {
            options.validation = false;
        } else if (arg == "--count" && i + 1 < argc) {
            options.entity_count = std::max(1, std::atoi(argv[++i]));
        } else if (arg == "--no-instancing") {
            options.instancing = false;
        } else if (arg == "--snap-test") {
            options.snap_test = true;
        } else if (arg == "--help") {
            std::printf("用法：ow_instancing_demo [--count N] [--frames N] [--no-validation]\n");
            std::exit(0);
        }
    }
    return options;
}

std::string assetPath(const std::string& relative) {
    return std::string(OW_ASSET_DIR) + "/" + relative;
}

} // namespace

int main(int argc, char** argv) {
    const Options options = parseOptions(argc, argv);

    ow::gfx::Platform platform;
    ow::gfx::Window window("OverWriteEngine 实例化渲染", 1280, 720);
    const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = options.validation,
    });
    device->setClearColor({.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.085f, .alpha_ = 1.0f});

    ow::gfx::Camera camera;
    camera.setPerspective(55.0f, 0.1f, 300.0f);
    camera.bindToWindow(window);

    // 三级 LOD 球体（共享资产）+ 单一材质：所有实例可分到少量批次
    const auto sphere_high = ow::gfx::Mesh::createSphere(*device, 0.42f, 16, 10);
    const auto sphere_mid = ow::gfx::Mesh::createSphere(*device, 0.42f, 8, 5);
    const auto sphere_low = ow::gfx::Mesh::createSphere(*device, 0.42f, 5, 3);

    const auto material = std::make_shared<ow::gfx::Material>();
    material->shading_ = ow::gfx::ShadingModel::Pbr;
    material->base_color_ = glm::vec3(0.42f, 0.68f, 0.55f);
    material->metallic_ = 0.15f;
    material->roughness_ = 0.55f;

    ow::scene::Scene scene;

    // 地面
    const auto ground_mesh = ow::gfx::Mesh::createCheckerboard(*device, 120.0f, 60);
    const auto ground_material = std::make_shared<ow::gfx::Material>();
    ground_material->base_color_ = glm::vec3(0.3f, 0.32f, 0.38f);
    ground_material->specular_ = 0.08f;
    ground_material->shininess_ = 12.0f;
    ground_material->uv_scale_ = glm::vec2(24.0f);
    const auto ground = scene.createEntity();
    scene.getEntity(ground)->add<ow::gfx::MeshComponent>(ground_mesh, ground_material, "ground",
                                                         "ground");

    const auto populate = [&](int count) {
        const int columns = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(count))));
        const float spacing = 1.6f;
        const float half = static_cast<float>(columns - 1) * spacing * 0.5f;
        for (int i = 0; i < count; ++i) {
            const int x = i % columns;
            const int z = i / columns;
            const auto handle = scene.createEntity();
            ow::scene::Entity* entity = scene.getEntity(handle);
            entity->transform().position_ =
                glm::vec3(static_cast<float>(x) * spacing - half, 0.42f,
                          static_cast<float>(z) * spacing - half);
            auto& component = entity->add<ow::gfx::MeshComponent>();
            component.mesh_ = sphere_high;
            component.material_ = material;
            component.lod_meshes_ = {sphere_high, sphere_mid, sphere_low};
            component.lod_max_distances_ = {20.0f, 34.0f, 1000.0f};
        }
    };
    populate(options.entity_count);

    // 透明球体组：共享材质 → 实例化透明批次（组内按距离降序）
    const auto glass_material = std::make_shared<ow::gfx::Material>();
    glass_material->shading_ = ow::gfx::ShadingModel::Pbr;
    glass_material->base_color_ = glm::vec3(0.3f, 0.55f, 0.9f);
    glass_material->alpha_ = 0.35f;
    glass_material->metallic_ = 0.1f;
    glass_material->roughness_ = 0.25f;
    for (int i = 0; i < 6; ++i) {
        const auto handle = scene.createEntity();
        ow::scene::Entity* entity = scene.getEntity(handle);
        entity->transform().position_ = glm::vec3((static_cast<float>(i) - 2.5f) * 3.5f,
                                                   6.5f, 0.0f);
        entity->transform().scale_ = glm::vec3(1.4f);
        entity->add<ow::gfx::MeshComponent>(sphere_mid, glass_material, "sphere", "glass");
    }

    ow::gfx::Renderer renderer(*device, OW_SHADER_DIR);
    renderer.setInstancingEnabled(options.instancing);
    renderer.setSunDirection(glm::normalize(glm::vec3{-0.45f, 0.9f, 0.3f}));
    renderer.setSunColor({1.0f, 0.95f, 0.86f}, 2.2f);
    renderer.setAmbient({0.1f, 0.11f, 0.14f});

    // 资产热重载：纹理与网格文件变化后后台重建、主线程替换
    ow::TaskScheduler hot_tasks(2);
    ow::asset::AssetManager assets;
    ow::asset::HotReloader hot_reloader(hot_tasks);

    const auto ground_texture = ow::gfx::Texture::load(*device, assetPath("tiles.png"));
    ground_material->albedo_ = ground_texture;
    ground_material->uv_scale_ = glm::vec2(12.0f);
    ow::gfx::watchTexture(
        hot_reloader, *device, assets, "ground_tex", assetPath("tiles.png"), true,
        [&ground_material](std::shared_ptr<ow::gfx::Texture> texture) {
            ground_material->albedo_ = std::move(texture);
        });

    // 中央装饰环：网格文件热重载验证
    const auto torus_mesh = ow::gfx::Mesh::loadObj(*device, assetPath("torus.obj"));
    const auto torus_material = std::make_shared<ow::gfx::Material>();
    torus_material->shading_ = ow::gfx::ShadingModel::Pbr;
    torus_material->base_color_ = glm::vec3(0.85f, 0.5f, 0.18f);
    torus_material->metallic_ = 0.75f;
    torus_material->roughness_ = 0.28f;
    const auto torus_handle = scene.createEntity();
    scene.getEntity(torus_handle)->transform().position_ = glm::vec3(0.0f, 3.0f, 0.0f);
    scene.getEntity(torus_handle)->transform().scale_ = glm::vec3(1.6f);
    scene.getEntity(torus_handle)->add<ow::gfx::MeshComponent>(torus_mesh, torus_material,
                                                               "torus", "torus_material");
    ow::gfx::watchMesh(hot_reloader, *device, assets, "torus", assetPath("torus.obj"),
                       [torus_handle, &scene](std::shared_ptr<ow::gfx::Mesh> mesh) {
                           if (auto* entity = scene.getEntity(torus_handle)) {
                               if (auto* component = entity->get<ow::gfx::MeshComponent>()) {
                                   component->mesh_ = std::move(mesh);
                               }
                           }
                       });

    ow::input::Input input;

    glm::mat4 previous_cascade(1.0f);
    bool has_previous_cascade = false;
    int snap_compare_count = 0;
    int snap_stable_count = 0;

    std::unique_ptr<ow::debug::DebugOverlay> overlay;
    try {
        overlay = std::make_unique<ow::debug::DebugOverlay>(*device, window);
        overlay->setVisible(false);
        overlay->setHud([&]() {
            auto* draw = ImGui::GetBackgroundDrawList();
            const std::string line = std::format(
                "实体 {} | 实例化 {} | 视锥剔除 {}",
                scene.entityCount(), renderer.instancingEnabled() ? "开" : "关",
                renderer.lastStats().culled_);
            draw->AddText({20.0f, 18.0f}, IM_COL32(255, 255, 255, 235), line.c_str());
            draw->AddText({20.0f, 44.0f}, IM_COL32(190, 200, 215, 210),
                          "I 切换实例化 | 热重载：修改 tiles.png / torus.obj | Esc 退出");
        });
    } catch (const std::exception& error) {
        OW_LOG_WARN("调试 UI 不可用：{}", error.what());
    }

    // 着色器热重载：每秒扫描 SPIR-V 时间戳，变化时重建全部管线
    const auto scanShaderMtime = [](std::string_view dir) {
        std::error_code error;
        // 注意：libstdc++ 的 file_clock epoch 与 1970 不同，2026 年的时间是负数，
        // 不能用 file_time_type{} 当初始最大值（必须用 min()）
        std::filesystem::file_time_type latest = std::filesystem::file_time_type::min();
        for (const auto& entry : std::filesystem::directory_iterator(dir, error)) {
            if (entry.path().extension() == ".spv") {
                std::error_code time_error;
                const auto time = entry.last_write_time(time_error);
                if (!time_error && time > latest) {
                    latest = time;
                }
            }
        }
        return latest;
    };
    auto last_shader_time = scanShaderMtime(OW_SHADER_DIR);
    auto last_shader_check = std::chrono::steady_clock::now();

    const auto start_time = std::chrono::steady_clock::now();
    auto last_time = start_time;
    auto fps_window = start_time;
    int frames_since_log = 0;
    double last_draw_calls = 0.0;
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
        if (input.keyPressed(ow::input::Key::I)) {
            renderer.setInstancingEnabled(!renderer.instancingEnabled());
            OW_LOG_INFO("实例化已{}", renderer.instancingEnabled() ? "开启" : "关闭");
        }
        // 资产热重载轮询（完成回调主线程创建 GPU 资源）
        hot_reloader.poll();

        const auto now = std::chrono::steady_clock::now();
        float delta_seconds = std::chrono::duration<float>(now - last_time).count();
        last_time = now;
        delta_seconds = std::clamp(delta_seconds, 0.0f, 0.1f);
        (void)delta_seconds;

        // 着色器热重载检查（每秒一次）
        if (now - last_shader_check >= std::chrono::seconds(1)) {
            last_shader_check = now;
            const auto latest = scanShaderMtime(OW_SHADER_DIR);
            if (latest > last_shader_time) {
                last_shader_time = latest;
                try {
                    renderer.reloadShaders(OW_SHADER_DIR);
                } catch (const std::exception& error) {
                    OW_LOG_WARN("着色器热重载失败（继续使用旧管线）：{}", error.what());
                }
            }
        }

        const float seconds = std::chrono::duration<float>(now - start_time).count();
        const float angle = options.snap_test ? 0.0f : seconds * 0.12f;
        // 相机贴近场景：视野外大量实例被视锥剔除。
        // snap-test：固定机位 + 1mm 抖动，验证 texel snapping 后级联矩阵保持稳定。
        const float jitter = options.snap_test && (frame % 2 == 1) ? 0.001f : 0.0f;
        camera.setPosition({std::sin(angle) * 20.0f + jitter, 8.0f,
                            std::cos(angle) * 20.0f});
        camera.setTarget({0.0f, 1.0f, 0.0f});

        if (!device->beginFrame()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            continue;
        }
        renderer.renderShadow(device->commandList(), scene, camera);

        // snap-test：比较相邻帧（相机抖动 1mm）的级联 0 矩阵是否完全一致
        if (options.snap_test) {
            const auto& current = renderer.cascadeMatrices()[0];
            if (has_previous_cascade) {
                bool identical = true;
                for (int column = 0; column < 4; ++column) {
                    for (int row = 0; row < 4; ++row) {
                        if (std::abs(current[column][row] - previous_cascade[column][row]) >
                            1e-5f) {
                            identical = false;
                        }
                    }
                }
                ++snap_compare_count;
                if (identical) {
                    ++snap_stable_count;
                }
            }
            previous_cascade = current;
            has_previous_cascade = true;
            if (snap_compare_count == 180) {
                OW_LOG_INFO("snap-test：相机抖动 1mm 下级联矩阵稳定 {}/{} 帧",
                            snap_stable_count, snap_compare_count);
            }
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

        last_draw_calls = stats.draw_calls_;
        ++frame;
        ++frames_since_log;
        const float elapsed = std::chrono::duration<float>(now - fps_window).count();
        if (elapsed >= 2.0f) {
            OW_LOG_INFO("FPS {:.1f} | 实体 {} | 实例化 {} | draw call {} | 实例 {} | 剔除 {}",
                        frames_since_log / elapsed, scene.entityCount(),
                        renderer.instancingEnabled() ? "开" : "关",
                        static_cast<int>(last_draw_calls),
                        static_cast<int>(stats.opaque_), static_cast<int>(stats.culled_));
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
