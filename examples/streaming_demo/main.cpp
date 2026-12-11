// 场景流送示例：49 个分块（每块 16 个立方体），相机巡航时按距离加载/卸载。
// 运行：ow_streaming_demo [--frames N] [--no-validation]
// 验证点：已加载分块数/实体数/draw call 随视距变化，远离的分块被卸载并释放资产引用。
// 分块文件在启动时程序化生成（/tmp/opencode/stream_cells/*.json）。

#include <ow/asset/asset_manager.hpp>
#include <ow/debug/overlay.hpp>
#include <ow/gfx/camera.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/scene_streaming.hpp>
#include <ow/gfx/window.hpp>
#include <ow/input.hpp>
#include <ow/log.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>
#include <ow/scene/serialize.hpp>
#include <ow/task.hpp>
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
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建"
#endif

namespace {

// 强制链接 mesh_component.cpp：静态库会丢弃未引用编译单元的静态初始化，
// 否则后台 loadSceneFile 找不到 MeshComponent 的序列化注册
[[maybe_unused]] const auto kForceMeshComponentLink =
    static_cast<void (*)(ow::scene::Scene&, const ow::asset::AssetManager&)>(
        &ow::gfx::resolveSceneAssets);

struct Options {
    int frames = 0;
    bool validation = true;
    bool instancing = true;
};

Options parseOptions(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--frames" && i + 1 < argc) {
            options.frames = std::atoi(argv[++i]);
        } else if (arg == "--no-validation") {
            options.validation = false;
        } else if (arg == "--no-instancing") {
            options.instancing = false;
        } else if (arg == "--help") {
            std::printf("用法：ow_streaming_demo [--frames N] [--no-validation]\n");
            std::exit(0);
        }
    }
    return options;
}

constexpr int kGridSize = 7;
constexpr float kCellSpacing = 24.0f;
constexpr int kCubesPerCell = 16;
const char* kCellDir = "/tmp/opencode/stream_cells";

std::string cellPath(int x, int z) {
    return std::format("{}/cell_{}_{}.json", kCellDir, x, z);
}

// 程序化生成分块文件（幂等覆盖）
void generateCellFiles() {
    std::error_code error;
    std::filesystem::create_directories(kCellDir, error);
    for (int x = 0; x < kGridSize; ++x) {
        for (int z = 0; z < kGridSize; ++z) {
            ow::scene::Scene cell_scene;
            const glm::vec3 center(static_cast<float>(x - kGridSize / 2) * kCellSpacing, 0.0f,
                                   static_cast<float>(z - kGridSize / 2) * kCellSpacing);
            for (int i = 0; i < kCubesPerCell; ++i) {
                const auto handle = cell_scene.createEntity();
                ow::scene::Entity* entity = cell_scene.getEntity(handle);
                entity->transform().position_ =
                    center + glm::vec3((static_cast<float>(i % 4) - 1.5f) * 4.0f, 0.6f,
                                       (static_cast<float>(i / 4) - 1.5f) * 4.0f);
                entity->transform().scale_ = glm::vec3(0.85f);
                entity->add<ow::gfx::MeshComponent>(nullptr, nullptr, "cube", "cube_mat");
            }
            ow::scene::saveSceneFile(cell_scene, cellPath(x, z));
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    const Options options = parseOptions(argc, argv);
    generateCellFiles();

    ow::gfx::Platform platform;
    ow::gfx::Window window("OverWriteEngine 场景流送", 1280, 720);
    const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = options.validation,
    });
    device->setClearColor({.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.085f, .alpha_ = 1.0f});

    ow::gfx::Camera camera;
    camera.setPerspective(55.0f, 0.1f, 400.0f);
    camera.bindToWindow(window);

    ow::asset::AssetManager assets;
    const auto cube_mesh = ow::gfx::Mesh::createCube(*device);
    assets.add("cube", cube_mesh);
    const auto cube_material = std::make_shared<ow::gfx::Material>();
    cube_material->base_color_ = glm::vec3(0.5f, 0.65f, 0.8f);
    cube_material->specular_ = 0.3f;
    cube_material->shininess_ = 24.0f;
    assets.add("cube_mat", cube_material);

    // 地面（不参与流送，作为参照）
    ow::scene::Scene scene;
    const auto ground_mesh = ow::gfx::Mesh::createCheckerboard(*device, 260.0f, 130);
    const auto ground_material = std::make_shared<ow::gfx::Material>();
    ground_material->base_color_ = glm::vec3(0.3f, 0.32f, 0.38f);
    ground_material->specular_ = 0.08f;
    ground_material->shininess_ = 12.0f;
    ground_material->uv_scale_ = glm::vec2(40.0f);
    const auto ground = scene.createEntity();
    scene.getEntity(ground)->add<ow::gfx::MeshComponent>(ground_mesh, ground_material, "ground",
                                                         "ground_mat");

    ow::TaskScheduler tasks(2);
    ow::gfx::SceneStreamer streamer(tasks, scene, assets);
    for (int x = 0; x < kGridSize; ++x) {
        for (int z = 0; z < kGridSize; ++z) {
            streamer.addCell(
                glm::vec3(static_cast<float>(x - kGridSize / 2) * kCellSpacing, 0.0f,
                          static_cast<float>(z - kGridSize / 2) * kCellSpacing),
                kCellSpacing * 0.6f, cellPath(x, z));
        }
    }

    ow::gfx::Renderer renderer(*device, OW_SHADER_DIR);
    renderer.setInstancingEnabled(options.instancing);
    renderer.setSunDirection(glm::normalize(glm::vec3{-0.4f, 0.9f, 0.35f}));
    renderer.setSunColor({1.0f, 0.95f, 0.86f}, 1.5f);
    renderer.setAmbient({0.2f, 0.23f, 0.28f});

    ow::input::Input input;

    std::unique_ptr<ow::debug::DebugOverlay> overlay;
    try {
        overlay = std::make_unique<ow::debug::DebugOverlay>(*device, window);
        overlay->setVisible(false);
        overlay->setHud([&]() {
            auto* draw = ImGui::GetBackgroundDrawList();
            const auto stats = streamer.stats();
            const std::string line = std::format(
                "已加载分块 {}/{} | 加载中 {} | 实体 {} | mesh 引用 {}",
                stats.loaded_cells_, streamer.cellCount(), stats.loading_cells_,
                scene.entityCount(), cube_mesh.use_count());
            draw->AddText({20.0f, 18.0f}, IM_COL32(255, 255, 255, 235), line.c_str());
            draw->AddText({20.0f, 44.0f}, IM_COL32(190, 200, 215, 210),
                          "相机自动巡航：分块随视距加载/卸载 | Esc 退出");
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
        const float delta_seconds =
            std::clamp(std::chrono::duration<float>(now - last_time).count(), 0.0f, 0.1f);
        last_time = now;
        (void)delta_seconds;

        // 相机沿圆形路径巡航
        const float seconds = std::chrono::duration<float>(now - start_time).count();
        const float angle = seconds * 0.15f;
        const glm::vec3 camera_position(std::sin(angle) * 52.0f, 22.0f,
                                        std::cos(angle) * 52.0f);
        camera.setPosition(camera_position);
        camera.setTarget({0.0f, 0.0f, 0.0f});

        // 流送更新：加载半径 46（含分块半径），卸载半径 60
        streamer.update(camera_position, 46.0f, 60.0f);

        if (!device->beginFrame()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            continue;
        }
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
            const auto stream_stats = streamer.stats();
            OW_LOG_INFO(
                "FPS {:.1f} | 分块 {}/{}（加载中 {}）| 实体 {} | draw call {} | mesh 引用 {}",
                frames_since_log / elapsed, stream_stats.loaded_cells_, streamer.cellCount(),
                stream_stats.loading_cells_, scene.entityCount(), stats.draw_calls_,
                cube_mesh.use_count());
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
