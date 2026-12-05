// GPU 长时稳定性回归：数千实例 + 流送循环运行数百帧。
// 断言：进程 RSS 不增长（CPU/驱动侧泄漏）、后段帧时间不退化、实体数随流送回落。
// 说明：RSS 覆盖 CPU 堆与驱动映射，不能直接证明显存无泄漏（需外部工具），
//       但可捕获引擎侧最常见的累积（实体/缓冲/字符串/回调）。
// 运行方式：ctest --test-dir build -R test_gpu_soak --output-on-failure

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

const std::string kDir = "/tmp/opencode/gpu_soak_cells";
constexpr int kCells = 8;
constexpr int kEntitiesPerCell = 256;
constexpr float kCellSpacing = 100.0f;
constexpr int kDefaultFrames = 600;
constexpr int kSwitchInterval = 40;

// 进程 RSS（字节）；Linux /proc/self/status VmRSS
std::size_t currentRssBytes() {
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line)) {
        if (line.rfind("VmRSS:", 0) == 0) {
            const long kb = std::stol(line.substr(6));
            return static_cast<std::size_t>(kb) * 1024;
        }
    }
    return 0;
}

void makeCell(int index) {
    ow::scene::Scene temp;
    // 实体写世界坐标（含分块偏移）：流送挂载不叠加 cell center
    const float cell_offset = static_cast<float>(index) * kCellSpacing;
    for (int i = 0; i < kEntitiesPerCell; ++i) {
        const auto handle = temp.createEntity();
        ow::scene::Entity* entity = temp.getEntity(handle);
        entity->transform().position_ =
            glm::vec3(cell_offset + static_cast<float>(i % 16) * 0.9f - 7.0f,
                      static_cast<float>(i / 16) * 0.9f - 7.0f, 0.0f);
        entity->transform().scale_ = glm::vec3(0.4f);
        entity->add<ow::gfx::MeshComponent>(nullptr, nullptr, "cube", "mat");
    }
    ow::scene::saveSceneFile(temp, kDir + "/cell_" + std::to_string(index) + ".json");
}

} // namespace

int main() {
    if (std::getenv("WAYLAND_DISPLAY") == nullptr && std::getenv("DISPLAY") == nullptr) {
        std::printf("[SKIP] 无显示环境，跳过 GPU 长时稳定性测试\n");
        return 0;
    }

    try {
        std::error_code error;
        std::filesystem::create_directories(kDir, error);
        for (int i = 0; i < kCells; ++i) {
            makeCell(i);
        }

        ow::gfx::Platform platform;
        ow::gfx::Window window("OW GPU 长时稳定性", 320, 240);
        const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = false,
            .sample_count_ = 1,
        });

        const auto cube = ow::gfx::Mesh::createCube(*device);
        const auto material = std::make_shared<ow::gfx::Material>();
        material->base_color_ = glm::vec3(0.6f, 0.65f, 0.78f);
        material->specular_ = 0.3f;
        material->shininess_ = 24.0f;

        ow::asset::AssetManager assets;
        assets.add("cube", cube);
        assets.add("mat", material);
        ow::TaskScheduler tasks(2);
        ow::scene::Scene scene;
        ow::gfx::resolveSceneAssets(scene, assets);
        ow::gfx::SceneStreamer streamer(tasks, scene, assets);
        for (int i = 0; i < kCells; ++i) {
            streamer.addCell(glm::vec3(static_cast<float>(i) * kCellSpacing, 0.0f, 0.0f), 0.0f,
                             kDir + "/cell_" + std::to_string(i) + ".json");
        }

        ow::gfx::Camera camera;
        camera.setPerspective(50.0f, 0.1f, 300.0f);
        camera.setAspectRatio(1.0f);
        camera.setPosition({0.0f, 0.0f, 30.0f});
        camera.setTarget({0.0f, 0.0f, 0.0f});

        ow::gfx::Renderer renderer(*device, OW_SHADER_DIR);
        renderer.setSunDirection(glm::normalize(glm::vec3(-0.4f, 0.9f, 0.35f)));
        renderer.setSunColor({1.0f, 0.95f, 0.86f}, 1.8f);
        renderer.setAmbient({0.2f, 0.22f, 0.26f});

        ow::rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = {512, 512};
        color_desc.format_ = ow::rhi::RenderTargetFormat::Bgra8Srgb;
        const auto color_target = device->createRenderTarget(color_desc);
        ow::rhi::RenderTargetDesc depth_desc{};
        depth_desc.size_ = {512, 512};
        depth_desc.format_ = ow::rhi::RenderTargetFormat::Depth32Float;
        const auto depth_target = device->createRenderTarget(depth_desc);

        // 预热：编译管线、扩容缓冲、首批流送
        const auto render_frame = [&](int frame_index) {
            const int active_cell = (frame_index / kSwitchInterval) % kCells;
            const glm::vec3 cell_center(static_cast<float>(active_cell) * kCellSpacing, 0.0f,
                                        0.0f);
            camera.setPosition(cell_center + glm::vec3(0.0f, 0.0f, 30.0f));
            camera.setTarget(cell_center);
            // 相机在块中心上方 30；加载半径 35 覆盖当前块，相邻块预热
            streamer.update(camera.position(), 35.0f, 200.0f, 250.0f);

            device->beginFrame();
            ow::rhi::RenderTarget* targets[] = {color_target.get()};
            ow::rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = depth_target.get();
            pass.clear_color_ = {.red_ = 0.05f, .green_ = 0.06f, .blue_ = 0.08f, .alpha_ = 1.0f};
            renderer.prepareClusterCulling(device->commandList(), scene, camera);
            device->commandList().beginPass(pass);
            const ow::gfx::RendererStats stats =
                renderer.render(device->commandList(), {512, 512}, scene, camera);
            device->commandList().endPass();
            device->endFrame();
            device->waitIdle();
            return stats;
        };

        for (int i = 0; i < 40; ++i) {
            render_frame(i);
        }
        streamer.waitAll();

        // 帧数可用 OW_SOAK_FRAMES 环境变量覆盖（10 分钟长跑：300000 帧）
        int frame_count = kDefaultFrames;
        if (const char* env = std::getenv("OW_SOAK_FRAMES")) {
            frame_count = std::max(std::atoi(env), 100);
        }
        const std::size_t rss_after_warmup = currentRssBytes();
        // GPU 分配记账（引擎显式 vkAllocateMemory 存活字节）：warmup 后应稳定。
        // 本机驱动不支持 VK_EXT_device_memory_report，改由引擎侧记账覆盖显式分配；
        // 驱动内部缓存与交换链图像不计入（外部工具才能覆盖）。
        const std::uint64_t gpu_memory_after_warmup = device->allocatedMemoryBytes();
        std::vector<double> frame_ms;
        frame_ms.reserve(static_cast<std::size_t>(frame_count));
        std::uint32_t last_draw_calls = 0;
        for (int i = 0; i < frame_count; ++i) {
            const auto start = std::chrono::steady_clock::now();
            const ow::gfx::RendererStats stats = render_frame(i + 40);
            last_draw_calls = stats.draw_calls_;
            frame_ms.push_back(std::chrono::duration<double, std::milli>(
                                   std::chrono::steady_clock::now() - start)
                                   .count());
        }
        // 循环结束后等待在途流送完成；先渲染一帧触发最终块切换并等它加载，
        // 再渲染同块稳定帧验证稳态（600 帧时最后切换落在块 0，需两段等待）
        streamer.waitAll();
        (void)render_frame(frame_count + 40);
        streamer.waitAll();
        const ow::gfx::RendererStats final_stats = render_frame(frame_count + 41);
        const std::size_t rss_at_end = currentRssBytes();
        const std::uint64_t gpu_memory_at_end = device->allocatedMemoryBytes();

        // 帧时间：前 50 帧 vs 后 50 帧平均（流送切换会造成尖峰，取中位数更稳）
        auto median = [](std::vector<double> values) {
            std::sort(values.begin(), values.end());
            return values[values.size() / 2];
        };
        const std::vector<double> first_window(frame_ms.begin(), frame_ms.begin() + 50);
        const std::vector<double> last_window(frame_ms.end() - 50, frame_ms.end());
        const double first_median = median(first_window);
        const double last_median = median(last_window);

        std::printf("[INFO] gpu_soak：%d 帧，前 50 帧中位 %.2f ms，后 50 帧中位 %.2f ms，"
                    "RSS %.1f MB -> %.1f MB，GPU 分配 %.1f MB -> %.1f MB，"
                    "稳态帧 draw calls=%u\n",
                    frame_count, first_median, last_median,
                    static_cast<double>(rss_after_warmup) / (1024.0 * 1024.0),
                    static_cast<double>(rss_at_end) / (1024.0 * 1024.0),
                    static_cast<double>(gpu_memory_after_warmup) / (1024.0 * 1024.0),
                    static_cast<double>(gpu_memory_at_end) / (1024.0 * 1024.0),
                    final_stats.draw_calls_);

        check(last_median < first_median * 2.0 + 5.0, "帧时间无退化（后段中位 < 前段×2+5ms）");
        check(rss_at_end < rss_after_warmup + 64u * 1024u * 1024u, "RSS 增长小于 64MB");
        check(gpu_memory_after_warmup > 0, "GPU 分配记账有效（非零）");
        check(gpu_memory_at_end <= gpu_memory_after_warmup + 1024u * 1024u,
              "GPU 显式分配字节无增长（<1MB 容差）");
        // 流送稳定性：当前块挂载后实体数不超过 2 个分块（预热不产生实体）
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
        std::printf("[INFO] gpu_soak 稳态：实体=%zu 有网格=%d 不可见=%d opaque=%u "
                    "culled=%u draw=%u\n",
                    entity_count, with_mesh, invisible, final_stats.opaque_,
                    final_stats.culled_, final_stats.draw_calls_);
        check(entity_count <= static_cast<std::size_t>(3 * kEntitiesPerCell),
              "流送实体数受控（unload 250 最多 3 块）");
        check(entity_count >= static_cast<std::size_t>(kEntitiesPerCell),
              "稳态下当前分块已挂载");
        check(final_stats.draw_calls_ >= 1, "稳态帧产生绘制调用");
        (void)last_draw_calls;

        if (g_failures == 0) {
            std::printf("[OK] gpu_soak：%d 帧稳定性通过\n", frame_count);
            return 0;
        }
        std::fprintf(stderr, "[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "[FAIL] 异常：%s\n", error.what());
        return 1;
    }
}
