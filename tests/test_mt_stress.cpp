// 多线程压力：并发 TaskScheduler/AsyncLoader 提交 + 相机跳变流送。
// 断言：任务恰好执行一次（无重复/丢失）、parallelFor 覆盖完整、AsyncLoader
// 并发提交数据无损坏、流送与后台任务交错后状态正确。
// 运行方式：ctest --test-dir build -R test_mt_stress --output-on-failure

#include <ow/asset/asset_manager.hpp>
#include <ow/asset/async_loader.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/scene_streaming.hpp>
#include <ow/scene/scene.hpp>
#include <ow/scene/serialize.hpp>
#include <ow/task.hpp>

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

const std::string kDir = "/tmp/opencode/mt_stress";
constexpr int kCellCount = 8;
constexpr int kEntitiesPerCell = 32;

void makeCell(int index) {
    ow::scene::Scene temp;
    for (int i = 0; i < kEntitiesPerCell; ++i) {
        const auto handle = temp.createEntity();
        ow::scene::Entity* entity = temp.getEntity(handle);
        entity->transform().position_ =
            glm::vec3(static_cast<float>(i) * 0.5f, 0.5f, 0.0f);
        entity->add<ow::gfx::MeshComponent>(nullptr, nullptr, "cube", "mat");
    }
    ow::scene::saveSceneFile(temp, kDir + "/cell_" + std::to_string(index) + ".json");
}

} // namespace

int main() {
    std::error_code error;
    std::filesystem::create_directories(kDir, error);
    for (int i = 0; i < kCellCount; ++i) {
        makeCell(i);
    }

    // 1. TaskScheduler 并发提交：4 个提交线程 × 1000 任务
    {
        ow::TaskScheduler scheduler(4);
        constexpr int kSubmitters = 4;
        constexpr int kPerSubmitter = 1000;
        constexpr int kTotal = kSubmitters * kPerSubmitter;
        std::vector<std::atomic<int>> executed(kTotal);
        for (auto& slot : executed) {
            slot.store(0, std::memory_order_relaxed);
        }
        std::atomic<int> completed{0};
        std::vector<std::thread> submitters;
        submitters.reserve(kSubmitters);
        for (int s = 0; s < kSubmitters; ++s) {
            submitters.emplace_back([&, s] {
                for (int i = 0; i < kPerSubmitter; ++i) {
                    const int id = s * kPerSubmitter + i;
                    (void)scheduler.submit([&executed, &completed, id] {
                        executed[static_cast<std::size_t>(id)].fetch_add(
                            1, std::memory_order_relaxed);
                        completed.fetch_add(1, std::memory_order_relaxed);
                    });
                }
            });
        }
        for (auto& thread : submitters) {
            thread.join();
        }
        scheduler.waitIdle();
        check(completed.load() == kTotal, "并发提交任务全部完成");
        int anomalous = 0;
        for (auto& slot : executed) {
            if (slot.load() != 1) {
                ++anomalous;
            }
        }
        check(anomalous == 0, "每个任务恰好执行一次（无重复/丢失）");
        std::printf("[INFO] mt_stress 并发提交：%d 任务，异常槽位 %d\n", kTotal, anomalous);
    }

    // 2. parallelFor：每索引唯一写入
    {
        ow::TaskScheduler scheduler(4);
        constexpr std::size_t kCount = 100000;
        std::vector<int> values(kCount, -1);
        scheduler.parallelFor(
            kCount,
            [&values](std::size_t begin, std::size_t end) {
                for (std::size_t i = begin; i < end; ++i) {
                    values[i] = static_cast<int>(i);
                }
            },
            64);
        std::size_t missing = 0;
        for (std::size_t i = 0; i < kCount; ++i) {
            if (values[i] != static_cast<int>(i)) {
                ++missing;
            }
        }
        check(missing == 0, "parallelFor 覆盖全部索引且值正确");
    }

    // 3. AsyncLoader 并发提交：4 线程 × 250，主线程 waitAll
    {
        ow::TaskScheduler scheduler(4);
        ow::asset::AsyncLoader loader(scheduler);
        constexpr int kSubmitters = 4;
        constexpr int kPerSubmitter = 250;
        constexpr int kTotal = kSubmitters * kPerSubmitter;
        std::atomic<int> completed{0};
        std::atomic<int> corrupt{0};
        std::vector<std::thread> submitters;
        submitters.reserve(kSubmitters);
        for (int s = 0; s < kSubmitters; ++s) {
            submitters.emplace_back([&, s] {
                for (int i = 0; i < kPerSubmitter; ++i) {
                    const int expected = s * kPerSubmitter + i;
                    auto payload = std::make_shared<int>(0);
                    loader.submit(
                        [payload, expected] { *payload = expected * 2; },
                        [payload, expected, &completed, &corrupt](std::exception_ptr failure) {
                            if (failure || *payload != expected * 2) {
                                corrupt.fetch_add(1);
                                return;
                            }
                            completed.fetch_add(1);
                        });
                }
            });
        }
        for (auto& thread : submitters) {
            thread.join();
        }
        loader.waitAll();
        check(completed.load() == kTotal, "AsyncLoader 并发提交全部完成");
        check(corrupt.load() == 0, "AsyncLoader 负载无损坏（每任务独立数据）");
        check(loader.completedCount() == static_cast<std::size_t>(kTotal),
              "completedCount 准确");
        std::printf("[INFO] mt_stress AsyncLoader：%d 任务，损坏 %d\n", kTotal,
                    corrupt.load());
    }

    // 4. 流送 + 持续后台任务交错（相机跳变）
    {
        ow::TaskScheduler scheduler(4);
        ow::scene::Scene scene;
        ow::asset::AssetManager assets;
        ow::gfx::resolveSceneAssets(scene, assets);
        assets.add("mat", std::make_shared<ow::gfx::Material>());
        ow::gfx::SceneStreamer streamer(scheduler, scene, assets);
        for (int i = 0; i < kCellCount; ++i) {
            streamer.addCell(glm::vec3(static_cast<float>(i) * 100.0f, 0.0f, 0.0f), 0.0f,
                             kDir + "/cell_" + std::to_string(i) + ".json");
        }

        std::atomic<int> background_tasks{0};
        std::atomic<bool> stop{false};
        std::thread submitter([&] {
            while (!stop.load(std::memory_order_relaxed)) {
                (void)scheduler.submit([&background_tasks] {
                    background_tasks.fetch_add(1, std::memory_order_relaxed);
                });
                std::this_thread::yield();
            }
        });

        // 12 次相机跳变（覆盖全部分块并回跳），流送异步推进
        for (int jump = 0; jump < 12; ++jump) {
            const int cell = jump % kCellCount;
            const glm::vec3 camera_position(static_cast<float>(cell) * 100.0f, 0.0f, 30.0f);
            // 卸载半径 60 < 块间距 100：跳变即卸载旧块，最终只保留当前块
            streamer.update(camera_position, 35.0f, 200.0f, 60.0f);
            if (jump % 3 == 0) {
                streamer.waitAll();  // 让流送解析与后台任务真正推进
            }
            std::this_thread::yield();
        }
        stop.store(true, std::memory_order_relaxed);
        submitter.join();
        streamer.waitAll();
        scheduler.waitIdle();

        const auto stats = streamer.stats();
        check(stats.loaded_cells_ == 1, "流送最终只挂载当前分块");
        check(scene.entityCount() == static_cast<std::size_t>(kEntitiesPerCell),
              "流送实体数正确");
        check(background_tasks.load() > 0, "后台任务与流送交错执行");
        std::printf("[INFO] mt_stress 流送交错：后台任务 %d，实体 %zu\n",
                    background_tasks.load(), scene.entityCount());

        streamer.update(glm::vec3(100000.0f, 0.0f, 0.0f), 35.0f, 200.0f, 250.0f);
        streamer.waitAll();
        check(scene.entityCount() == 0, "流送最终卸载干净");
    }

    if (g_failures == 0) {
        std::printf("[OK] mt_stress 全部用例通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] %d 项失败\n", g_failures);
    return 1;
}
