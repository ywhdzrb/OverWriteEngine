// 内容规模压力：森林场景（地形 + 2400 树 + 340 岩石 + 10000 草 = 12700+ 实体），
// 树带 LOD 链，连续渲染数百帧并开启阴影，断言实例化 draw call、帧时间预算、
// CPU/GPU 内存稳定。无显示环境自动 SKIP。
// 运行方式：ctest --test-dir build -R test_forest_soak --output-on-failure

#include <ow/asset/asset_manager.hpp>
#include <ow/gfx/camera.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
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

constexpr int kTreeCount = 2400;
constexpr int kRockCount = 340;
constexpr int kGrassCount = 10000;
constexpr int kFrames = 300;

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

// 确定性伪随机（场景构建可复现）
float rand01(std::uint32_t& state) {
    state = state * 1664525U + 1013904223U;
    return static_cast<float>((state >> 8) & 0xFFFF) / 65535.0f;
}

} // namespace

int main() {
    if (std::getenv("WAYLAND_DISPLAY") == nullptr && std::getenv("DISPLAY") == nullptr) {
        std::printf("[SKIP] 无显示环境，跳过森林规模压力测试\n");
        return 0;
    }

    try {
        ow::gfx::Platform platform;
        ow::gfx::Window window("OW 森林规模压力", 320, 240);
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
        const auto rock_material = std::make_shared<ow::gfx::Material>();
        rock_material->base_color_ = glm::vec3(0.35f, 0.33f, 0.30f);
        const auto grass_material = std::make_shared<ow::gfx::Material>();
        grass_material->base_color_ = glm::vec3(0.25f, 0.45f, 0.18f);
        grass_material->double_sided_ = true;
        const auto ground_material = std::make_shared<ow::gfx::Material>();
        ground_material->base_color_ = glm::vec3(0.22f, 0.24f, 0.20f);

        ow::scene::Scene scene;
        {
            const auto ground = scene.createEntity();
            ow::scene::Entity* entity = scene.getEntity(ground);
            entity->transform().position_ = glm::vec3(0.0f, -0.1f, 0.0f);
            entity->add<ow::gfx::MeshComponent>(ground_mesh, ground_material, "ground", "ground");
        }
        std::uint32_t random_state = 12345U;
        for (int i = 0; i < kTreeCount; ++i) {
            const auto handle = scene.createEntity();
            ow::scene::Entity* entity = scene.getEntity(handle);
            const float x = rand01(random_state) * 180.0f - 90.0f;
            const float z = rand01(random_state) * 180.0f - 90.0f;
            const float height = 4.0f + rand01(random_state) * 3.0f;
            entity->transform().position_ = glm::vec3(x, height * 0.5f, z);
            entity->transform().scale_ = glm::vec3(0.5f, height, 0.5f);
            auto& mesh = entity->add<ow::gfx::MeshComponent>(tree_mesh, tree_material, "tree",
                                                             "tree");
            // 树 LOD：近处立方体、远处低模球（触发距离 25..80）
            mesh.lod_meshes_ = {tree_mesh, tree_lod_mesh};
            mesh.lod_max_distances_ = {25.0f, 80.0f};
            mesh.lod_asset_names_ = {"tree", "tree_lod"};
        }
        for (int i = 0; i < kRockCount; ++i) {
            const auto handle = scene.createEntity();
            ow::scene::Entity* entity = scene.getEntity(handle);
            const float x = rand01(random_state) * 180.0f - 90.0f;
            const float z = rand01(random_state) * 180.0f - 90.0f;
            const float scale = 0.4f + rand01(random_state) * 1.2f;
            entity->transform().position_ = glm::vec3(x, scale * 0.5f, z);
            entity->transform().scale_ = glm::vec3(scale);
            entity->add<ow::gfx::MeshComponent>(rock_mesh, rock_material, "rock", "rock");
        }
        for (int i = 0; i < kGrassCount; ++i) {
            const auto handle = scene.createEntity();
            ow::scene::Entity* entity = scene.getEntity(handle);
            const float x = rand01(random_state) * 180.0f - 90.0f;
            const float z = rand01(random_state) * 180.0f - 90.0f;
            entity->transform().position_ = glm::vec3(x, 0.35f, z);
            entity->transform().rotation_ = glm::angleAxis(rand01(random_state) * 3.14159f,
                                                           glm::vec3(0.0f, 1.0f, 0.0f));
            entity->transform().scale_ = glm::vec3(0.6f, 0.7f, 0.6f);
            entity->add<ow::gfx::MeshComponent>(grass_mesh, grass_material, "grass", "grass");
        }
        const std::size_t entity_count = scene.entityCount();
        std::printf("[INFO] forest_soak 场景实体：%zu（树 %d / 岩石 %d / 草 %d + 地形）\n",
                    entity_count, kTreeCount, kRockCount, kGrassCount);
        check(entity_count >= 12000, "森林场景实体数 12000+（10k+ 内容规模）");

        ow::gfx::Camera camera;
        camera.setPerspective(55.0f, 0.1f, 400.0f);
        camera.setAspectRatio(1.0f);
        camera.setPosition({0.0f, 30.0f, 60.0f});
        camera.setTarget({0.0f, 5.0f, 0.0f});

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

        // warmup：管线/实例缓冲扩容/阴影目标
        for (int i = 0; i < 20; ++i) {
            device->beginFrame();
            renderer.renderShadow(device->commandList(), scene, camera);
            ow::rhi::RenderTarget* targets[] = {color_target.get()};
            ow::rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = depth_target.get();
            pass.clear_color_ = {.red_ = 0.06f, .green_ = 0.07f, .blue_ = 0.09f, .alpha_ = 1.0f};
            renderer.prepareClusterCulling(device->commandList(), scene, camera);
            device->commandList().beginPass(pass);
            (void)renderer.render(device->commandList(), {512, 512}, scene, camera);
            device->commandList().endPass();
            device->endFrame();
            device->waitIdle();
        }
        const std::size_t rss_after_warmup = currentRssBytes();
        const std::uint64_t gpu_after_warmup = device->allocatedMemoryBytes();

        std::vector<double> frame_ms;
        frame_ms.reserve(kFrames);
        ow::gfx::RendererStats last_stats{};
        for (int frame = 0; frame < kFrames; ++frame) {
            // 相机缓慢环绕：LOD 距离切换、视锥剔除变化
            const float angle = static_cast<float>(frame) * 0.01f;
            camera.setPosition({std::cos(angle) * 60.0f, 30.0f, std::sin(angle) * 60.0f});
            camera.setTarget({0.0f, 5.0f, 0.0f});
            const auto start = std::chrono::steady_clock::now();
            device->beginFrame();
            renderer.renderShadow(device->commandList(), scene, camera);
            ow::rhi::RenderTarget* targets[] = {color_target.get()};
            ow::rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = depth_target.get();
            pass.clear_color_ = {.red_ = 0.06f, .green_ = 0.07f, .blue_ = 0.09f, .alpha_ = 1.0f};
            renderer.prepareClusterCulling(device->commandList(), scene, camera);
            device->commandList().beginPass(pass);
            last_stats = renderer.render(device->commandList(), {512, 512}, scene, camera);
            device->commandList().endPass();
            device->endFrame();
            device->waitIdle();
            frame_ms.push_back(std::chrono::duration<double, std::milli>(
                                   std::chrono::steady_clock::now() - start)
                                   .count());
        }
        const std::size_t rss_at_end = currentRssBytes();
        const std::uint64_t gpu_at_end = device->allocatedMemoryBytes();
        std::vector<double> sorted = frame_ms;
        std::sort(sorted.begin(), sorted.end());
        const double median_ms = sorted[sorted.size() / 2];
        const double p95_ms = sorted[static_cast<std::size_t>(sorted.size() * 0.95)];

        std::printf("[INFO] forest_soak：%zu 实体，%d 帧，帧时中位 %.1f ms / p95 %.1f ms，"
                    "draw calls=%u（opaque=%u culled=%u），RSS %.1f->%.1f MB，"
                    "GPU %.1f MB 不变\n",
                    entity_count, kFrames, median_ms, p95_ms, last_stats.draw_calls_,
                    last_stats.opaque_, last_stats.culled_,
                    static_cast<double>(rss_after_warmup) / (1024.0 * 1024.0),
                    static_cast<double>(rss_at_end) / (1024.0 * 1024.0),
                    static_cast<double>(gpu_after_warmup) / (1024.0 * 1024.0));

        check(last_stats.draw_calls_ > 0, "森林场景产生绘制调用");
        // 实例化/批处理生效：12700+ 实体不需要数百次 draw
        check(last_stats.draw_calls_ <= 200, "森林实例化 draw call <= 200");
        // 帧时间预算（测试机 512x512 单采样 + 阴影，宽松上限）
        check(p95_ms < 120.0, "森林帧时 p95 < 120ms");
        check(rss_at_end < rss_after_warmup + 64u * 1024u * 1024u, "RSS 增长 < 64MB");
        check(gpu_at_end == gpu_after_warmup, "GPU 显式分配无增长");

        if (g_failures == 0) {
            std::printf("[OK] forest_soak：%zu 实体连续 %d 帧稳定性通过\n", entity_count,
                        kFrames);
            return 0;
        }
        std::fprintf(stderr, "[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "[FAIL] 异常：%s\n", error.what());
        return 1;
    }
}
