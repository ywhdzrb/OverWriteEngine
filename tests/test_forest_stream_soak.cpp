// 组合压力：森林场景由场景流送驱动（多资产 + 树 LOD + 阴影），相机跳变数百帧。
// 断言：当前分块实体数、draw call、帧时间预算、RSS/GPU 显存稳定。
// 无显示环境自动 SKIP。
// 运行方式：ctest --test-dir build -R test_forest_stream_soak --output-on-failure

#include <ow/asset/asset_manager.hpp>
#include <ow/gfx/camera.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/scene_streaming.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>
#include <ow/scene/serialize.hpp>
#include <ow/task.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建"
#endif

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

const std::string kDir = "/tmp/opencode/forest_stream_cells";
constexpr float kCellSpacing = 100.0f;
// 默认 ctest 轻量档；10 万+实体规模用 OW_FOREST_CELLS=20 OW_FOREST_LOAD_RADIUS=2000 手动跑；
// 百万同时加载用 OW_FOREST_CELLS=200 OW_FOREST_LOAD_RADIUS=25000 OW_FOREST_WARMUP=120
int g_cells = 8;
int g_frames = 300;  // ctest 轻量档；长跑用 OW_FOREST_FRAMES 覆盖
float g_load_radius = 125.0f;
// 每块 5000 实体（树 1000 + 岩石 200 + 草 3800）；load 半径覆盖相邻 2 块，
// 同时加载 10000 实体（10k+ 规模）；总内容 8 块 = 40000 实体
constexpr int kTreesPerCell = 1000;
constexpr int kRocksPerCell = 200;
constexpr int kGrassPerCell = 3800;
constexpr int kEntitiesPerCell = kTreesPerCell + kRocksPerCell + kGrassPerCell;
constexpr int kSwitchInterval = 60;

std::size_t currentRssBytes() {
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line)) {
        if (line.rfind("VmRSS:", 0) == 0) {
            return static_cast<std::size_t>(std::stol(line.substr(6))) * 1024;
        }
    }
    return 0;
}

float rand01(std::uint32_t& state) {
    state = state * 1664525U + 1013904223U;
    return static_cast<float>((state >> 8) & 0xFFFF) / 65535.0f;
}

// 分块场景文件：树（LOD 链 + 资产名）/岩石/草，坐标写世界空间（含分块偏移）
void makeCell(int index) {
    ow::scene::Scene temp;
    const float offset = static_cast<float>(index) * kCellSpacing;
    std::uint32_t random_state = 777U + static_cast<std::uint32_t>(index) * 131U;
    for (int i = 0; i < kTreesPerCell; ++i) {
        const auto handle = temp.createEntity();
        ow::scene::Entity* entity = temp.getEntity(handle);
        const float x = offset + rand01(random_state) * 80.0f - 40.0f;
        const float z = rand01(random_state) * 80.0f - 40.0f;
        const float height = 4.0f + rand01(random_state) * 3.0f;
        entity->transform().position_ = glm::vec3(x, height * 0.5f, z);
        entity->transform().scale_ = glm::vec3(0.5f, height, 0.5f);
        auto& mesh = entity->add<ow::gfx::MeshComponent>(nullptr, nullptr, "tree", "tree");
        mesh.lod_asset_names_ = {"tree", "tree_lod"};
        mesh.lod_max_distances_ = {25.0f, 80.0f};
    }
    for (int i = 0; i < kRocksPerCell; ++i) {
        const auto handle = temp.createEntity();
        ow::scene::Entity* entity = temp.getEntity(handle);
        const float x = offset + rand01(random_state) * 80.0f - 40.0f;
        const float z = rand01(random_state) * 80.0f - 40.0f;
        const float scale = 0.4f + rand01(random_state) * 1.0f;
        entity->transform().position_ = glm::vec3(x, scale * 0.5f, z);
        entity->transform().scale_ = glm::vec3(scale);
        entity->add<ow::gfx::MeshComponent>(nullptr, nullptr, "rock", "rock");
    }
    for (int i = 0; i < kGrassPerCell; ++i) {
        const auto handle = temp.createEntity();
        ow::scene::Entity* entity = temp.getEntity(handle);
        const float x = offset + rand01(random_state) * 80.0f - 40.0f;
        const float z = rand01(random_state) * 80.0f - 40.0f;
        entity->transform().position_ = glm::vec3(x, 0.35f, z);
        entity->transform().scale_ = glm::vec3(0.6f, 0.7f, 0.6f);
        entity->add<ow::gfx::MeshComponent>(nullptr, nullptr, "grass", "grass");
    }
    ow::scene::saveSceneFile(temp, kDir + "/cell_" + std::to_string(index) + ".json");
}

} // namespace

int main() {
    if (std::getenv("WAYLAND_DISPLAY") == nullptr && std::getenv("DISPLAY") == nullptr) {
        std::printf("[SKIP] 无显示环境，跳过森林流送组合压力测试\n");
        return 0;
    }

    try {
        std::error_code error;
        std::filesystem::create_directories(kDir, error);
        const auto generate_start = std::chrono::steady_clock::now();
        if (const char* env = std::getenv("OW_FOREST_CELLS")) {
            g_cells = std::max(std::atoi(env), 2);
        }
        if (const char* env = std::getenv("OW_FOREST_FRAMES")) {
            g_frames = std::max(std::atoi(env), 60);
        }
        if (const char* env = std::getenv("OW_FOREST_LOAD_RADIUS")) {
            g_load_radius = std::max(static_cast<float>(std::atof(env)), 50.0f);
        }
        for (int i = 0; i < g_cells; ++i) {
            makeCell(i);
        }
        std::printf("[INFO] forest_stream_soak 生成 %d 块 × %d 实体耗时 %.0f ms\n", g_cells,
                    kEntitiesPerCell,
                    std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - generate_start)
                        .count());

        ow::gfx::Platform platform;
        ow::gfx::Window window("OW 森林流送组合压力", 320, 240);
        const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = false,
            .sample_count_ = 1,
        });
        const auto tree_mesh = ow::gfx::Mesh::createCube(*device);
        const auto tree_lod_mesh = ow::gfx::Mesh::createSphere(*device, 0.7f, 10, 8);
        const auto rock_mesh = ow::gfx::Mesh::createSphere(*device, 1.0f, 12, 8);
        const auto grass_mesh = ow::gfx::Mesh::createPlane(*device, 1.0f);
        const auto ground_mesh = ow::gfx::Mesh::createCheckerboard(*device, 200.0f, 40);

        const auto tree_material = std::make_shared<ow::gfx::Material>();
        tree_material->base_color_ = glm::vec3(0.18f, 0.32f, 0.16f);
        tree_material->wind_strength_ = 0.6f;
        const auto rock_material = std::make_shared<ow::gfx::Material>();
        rock_material->base_color_ = glm::vec3(0.35f, 0.33f, 0.30f);
        const auto grass_material = std::make_shared<ow::gfx::Material>();
        grass_material->base_color_ = glm::vec3(0.25f, 0.45f, 0.18f);
        grass_material->double_sided_ = true;
        grass_material->wind_strength_ = 0.4f;
        const auto ground_material = std::make_shared<ow::gfx::Material>();
        ground_material->base_color_ = glm::vec3(0.22f, 0.24f, 0.20f);

        ow::asset::AssetManager assets;
        assets.add("tree", tree_mesh);
        assets.add("tree_lod", tree_lod_mesh);
        assets.add("rock", rock_mesh);
        assets.add("grass", grass_mesh);
        assets.add("ground", ground_mesh);
        assets.add("tree_mat", tree_material);
        assets.add("rock_mat", rock_material);
        assets.add("grass_mat", grass_material);
        assets.add("ground_mat", ground_material);
        ow::TaskScheduler tasks(2);
        ow::scene::Scene scene;
        ow::gfx::resolveSceneAssets(scene, assets);
        ow::gfx::SceneStreamer streamer(tasks, scene, assets);
        for (int i = 0; i < g_cells; ++i) {
            streamer.addCell(glm::vec3(static_cast<float>(i) * kCellSpacing, 0.0f, 0.0f), 0.0f,
                             kDir + "/cell_" + std::to_string(i) + ".json");
        }
        // 地形（常驻，不随流送）
        {
            const auto ground = scene.createEntity();
            ow::scene::Entity* entity = scene.getEntity(ground);
            entity->transform().position_ = glm::vec3(0.0f, -0.1f, 0.0f);
            entity->add<ow::gfx::MeshComponent>(ground_mesh, ground_material, "ground",
                                                "ground_mat");
        }

        ow::gfx::Camera camera;
        camera.setPerspective(55.0f, 0.1f, 400.0f);
        camera.setAspectRatio(1.0f);
        ow::gfx::Renderer renderer(*device, OW_SHADER_DIR,
                                   ow::rhi::RenderTargetFormat::Bgra8Srgb);
        renderer.setSunDirection(glm::normalize(glm::vec3(-0.35f, 0.85f, 0.4f)));
        renderer.setSunColor({1.0f, 0.95f, 0.86f}, 2.0f);
        renderer.setAmbient({0.15f, 0.17f, 0.2f});
        ow::rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = {512, 512};
        color_desc.format_ = ow::rhi::RenderTargetFormat::Bgra8Srgb;
        const auto color_target = device->createRenderTarget(color_desc);
        ow::rhi::RenderTargetDesc depth_desc{};
        depth_desc.size_ = {512, 512};
        depth_desc.format_ = ow::rhi::RenderTargetFormat::Depth32Float;
        const auto depth_target = device->createRenderTarget(depth_desc);

        const bool moving_entities = std::getenv("OW_FOREST_MOVING") != nullptr;
        const auto render_frame = [&](int frame_index) {
            const int active_cell = (frame_index / kSwitchInterval) % g_cells;
            const glm::vec3 cell_center(static_cast<float>(active_cell) * kCellSpacing, 0.0f,
                                        0.0f);
            camera.setPosition(cell_center + glm::vec3(0.0f, 30.0f, 60.0f));
            camera.setTarget(cell_center + glm::vec3(0.0f, 5.0f, 0.0f));
            renderer.setTime(static_cast<float>(frame_index) * 0.016f);
            if (moving_entities) {
                // 模拟动态大场景：每帧移动约 1/10 实体（Transform 变化，场景无增删）
                scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity> handle,
                                        ow::scene::Entity& entity) {
                    if (handle.index % 10 == 0) {
                        entity.transform().position_.x += 0.01f;
                    }
                });
            }
            // load 默认 125 覆盖相邻 2 块；10 万同时用 OW_FOREST_LOAD_RADIUS=1000
            streamer.update(camera.position(), g_load_radius, 220.0f,
                            g_load_radius + 25.0f);
            device->beginFrame();
            renderer.renderShadow(device->commandList(), scene, camera);
            ow::rhi::RenderTarget* targets[] = {color_target.get()};
            ow::rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = depth_target.get();
            pass.clear_color_ = {.red_ = 0.06f, .green_ = 0.07f, .blue_ = 0.09f, .alpha_ = 1.0f};
            renderer.prepareClusterCulling(device->commandList(), scene, camera);
            device->commandList().beginPass(pass);
            const ow::gfx::RendererStats stats =
                renderer.render(device->commandList(), {512, 512}, scene, camera);
            device->commandList().endPass();
            device->endFrame();
            device->waitIdle();
            return stats;
        };

        // 预加载/挂载预热帧数：百万规模需要更多帧让提交预算排空全部块
        int warmup_frames = 30;
        if (const char* env = std::getenv("OW_FOREST_WARMUP")) {
            warmup_frames = std::max(std::atoi(env), 10);
        }
        for (int i = 0; i < warmup_frames; ++i) {
            render_frame(i);
        }
        streamer.waitAll();
        // 队列里未提交的块继续排空（预算 4/帧），确保规模断言覆盖全部块
        for (int i = 0; i < 40; ++i) {
            render_frame(warmup_frames + i);
        }
        streamer.waitAll();
        // 循环到全部分块挂载完成（waitAll 只等已提交任务，排队块靠 update 提交）
        const std::size_t total_cells = static_cast<std::size_t>(g_cells);
        for (int i = 0; i < 600; ++i) {
            render_frame(warmup_frames + 40 + i);
            streamer.waitAll();
            if (streamer.stats().loaded_cells_ >= total_cells) {
                break;
            }
        }
        // 静态场景模式：标记全部实体静态 + 重建收集缓存（空间网格分桶）
        const bool static_scene = std::getenv("OW_FOREST_STATIC") != nullptr;
        if (static_scene) {
            scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity>,
                                    ow::scene::Entity& entity) { entity.setStatic(true); });
            renderer.invalidateCollectCache();
            render_frame(0);  // 触发全量重建（含空间网格构建）
            streamer.waitAll();
        }
        const std::size_t rss_after_warmup = currentRssBytes();
        const std::uint64_t gpu_after_warmup = device->allocatedMemoryBytes();
        std::vector<double> frame_ms;
        frame_ms.reserve(g_frames);
        ow::gfx::RendererStats last_stats{};
        const bool verbose = std::getenv("OW_FOREST_VERBOSE") != nullptr;
        for (int frame = 0; frame < g_frames; ++frame) {
            const auto start = std::chrono::steady_clock::now();
            last_stats = render_frame(frame + 30);
            const double elapsed = std::chrono::duration<double, std::milli>(
                                       std::chrono::steady_clock::now() - start)
                                       .count();
            frame_ms.push_back(elapsed);
            if (verbose) {
                std::printf("[VERBOSE] frame %d: %.1f ms\n", frame, elapsed);
            }
        }
        streamer.waitAll();
        // 最后一帧可能恰在分块切换间隙（旧块已卸载、新块未挂载，只剩地形）——
        // 补渲染一帧稳定状态再统计 draw/opaque
        last_stats = render_frame(g_frames + 30);
        streamer.waitAll();
        const std::size_t rss_at_end = currentRssBytes();
        const std::uint64_t gpu_at_end = device->allocatedMemoryBytes();
        std::sort(frame_ms.begin(), frame_ms.end());
        const double median_ms = frame_ms[frame_ms.size() / 2];
        const double p95_ms = frame_ms[static_cast<std::size_t>(frame_ms.size() * 0.95)];
        const auto stats = streamer.stats();
        const std::size_t entity_count = scene.entityCount();
        int with_mesh = 0;
        int invisible = 0;
        scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity>, ow::scene::Entity& entity) {
            if (!entity.visible()) {
                ++invisible;
            }
            if (const auto* mesh = entity.get<ow::gfx::MeshComponent>();
                mesh != nullptr && mesh->mesh_ != nullptr) {
                ++with_mesh;
            }
        });
        std::printf("[INFO] forest_stream_soak：%d 帧，有网格=%d 不可见=%d（流送块 %zu），"
                    "draw=%u（opaque=%u culled=%u），帧时中位 %.1f / p95 %.1f ms，"
                    "RSS %.1f->%.1f MB，GPU %.1f->%.1f MB\n",
                    g_frames, with_mesh, invisible, stats.loaded_cells_, last_stats.draw_calls_,
                    last_stats.opaque_, last_stats.culled_, median_ms, p95_ms,
                    static_cast<double>(rss_after_warmup) / (1024.0 * 1024.0),
                    static_cast<double>(rss_at_end) / (1024.0 * 1024.0),
                    static_cast<double>(gpu_after_warmup) / (1024.0 * 1024.0),
                    static_cast<double>(gpu_at_end) / (1024.0 * 1024.0));
        check(entity_count >= static_cast<std::size_t>(2 * kEntitiesPerCell),
              "流送同时加载 10000+ 实体（10k+ 规模）");
        // 上限随 load 半径与总块数：默认 125 覆盖 3 块；10 万同时用半径为 2000
        check(entity_count <= static_cast<std::size_t>(g_cells) *
                                  static_cast<std::size_t>(kEntitiesPerCell) + 1,
              "流送实体数受控（总块数上限）");
        check(last_stats.draw_calls_ > 0 && last_stats.draw_calls_ <= 200,
              "森林流送 draw call <= 200（实例化/合并生效）");
        check(last_stats.opaque_ >= 3000, "流送实体大量参与渲染（opaque 千级+）");
        // 大场景走收集缓存（增量维护）：10 万档中位约 40ms、百万档中位约 240ms；
        // p95 含流送挂载/相机切换的增量更新帧（百万档约 500ms）。
        // 百万档预算待空间网格/静态标记优化后收紧。
        // 空间网格（静态 + 动态增量）：百万实体只处理视锥覆盖单元
        // 实测 p95：静态 ~23ms / 动态（每帧移动 10%）~169ms，统一预算 250ms
        const double frame_budget = 250.0;
        check(p95_ms < frame_budget, "森林流送帧时 p95 在预算内");
        // RSS 预算随实体数缩放：收集缓存约 168B/实体 + 其他运行时开销；
        // 固定 64MB 只适用于 10 万档，百万档缓存本身即 ~160MB
        const double rss_budget_mb =
            64.0 + static_cast<double>(entity_count) * 200.0 / (1024.0 * 1024.0);
        // 先转 double 再相减：size_t 下溢会把 RSS 回落算成巨大增长
        const double rss_growth_mb =
            (static_cast<double>(rss_at_end) - static_cast<double>(rss_after_warmup)) /
            (1024.0 * 1024.0);
        check(rss_growth_mb < rss_budget_mb,
              "RSS 增长在实体数缩放预算内（缓存项约 168B/实体）");
        check(gpu_at_end <= gpu_after_warmup + 1024u * 1024u, "GPU 显式分配无增长");

        if (g_failures == 0) {
            std::printf("[OK] forest_stream_soak：森林流送组合 %d 帧（10k+ 实体）通过\n", g_frames);
            return 0;
        }
        std::fprintf(stderr, "[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "[FAIL] 异常：%s\n", error.what());
        return 1;
    }
}
