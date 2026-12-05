// 大型场景流送压力测试：多分块 × 每块数百实体，校验实体数量、资产引用计数、
// 加载/卸载预算，并记录耗时。不依赖 GPU，可在无显示环境运行。
// 运行方式：ctest --test-dir build -R test_scene_stress --output-on-failure

#include <ow/asset/asset_manager.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/scene_streaming.hpp>
#include <ow/scene/scene.hpp>
#include <ow/scene/serialize.hpp>
#include <ow/task.hpp>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

const std::string kDir = "/tmp/opencode/streaming_stress";
constexpr int kCellCount = 24;
constexpr int kEntitiesPerCell = 512;
constexpr float kCellSpacing = 100.0f;

// 生成单分块场景文件：kEntitiesPerCell 个共享网格/材质的立方体
void makeCell(int index) {
    ow::scene::Scene temp;
    for (int i = 0; i < kEntitiesPerCell; ++i) {
        const auto handle = temp.createEntity();
        ow::scene::Entity* entity = temp.getEntity(handle);
        entity->transform().position_ =
            glm::vec3(static_cast<float>(i % 16) * 1.5f, static_cast<float>(i / 16) * 1.5f,
                      static_cast<float>(index) * 0.2f);
        entity->add<ow::gfx::MeshComponent>(nullptr, nullptr, "cube", "mat");
    }
    ow::scene::saveSceneFile(temp, kDir + "/cell_" + std::to_string(index) + ".json");
}

// 生成带 LOD 链的分块：只写资产名，加载端按名字解析
void makeLodCell() {
    ow::scene::Scene temp;
    for (int i = 0; i < 2; ++i) {
        const auto handle = temp.createEntity();
        ow::scene::Entity* entity = temp.getEntity(handle);
        entity->transform().position_ = glm::vec3(static_cast<float>(i) * 2.0f, 0.5f, 0.0f);
        auto& mesh = entity->add<ow::gfx::MeshComponent>(nullptr, nullptr, "cube", "mat");
        mesh.lod_asset_names_ = {"cube", "sphere"};
        mesh.lod_max_distances_ = {3.0f, 100.0f};
    }
    ow::scene::saveSceneFile(temp, kDir + "/cell_lod.json");
}

double elapsedMs(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                     start)
        .count();
}

} // namespace

int main() {
    std::error_code error;
    std::filesystem::create_directories(kDir, error);

    ow::TaskScheduler tasks(4);
    ow::scene::Scene scene;
    ow::asset::AssetManager assets;
    // 强制链接 mesh_component.cpp：静态库会丢弃未引用编译单元的静态初始化
    ow::gfx::resolveSceneAssets(scene, assets);
    const auto material = std::make_shared<ow::gfx::Material>();
    assets.add("mat", material);
    const long baseline_refs = material.use_count();

    // 1. 生成分块场景文件（计时，但不算入加载预算）
    const auto generate_start = std::chrono::steady_clock::now();
    for (int index = 0; index < kCellCount; ++index) {
        makeCell(index);
    }
    std::printf("[INFO] scene_stress 生成 %d 分块 × %d 实体耗时 %.0f ms\n", kCellCount,
                kEntitiesPerCell, elapsedMs(generate_start));

    // 2. 逐块流送：相机每次停在分块中心，只加载该块；卸载前一决
    ow::gfx::SceneStreamer streamer(tasks, scene, assets);
    for (int index = 0; index < kCellCount; ++index) {
        streamer.addCell(glm::vec3(static_cast<float>(index) * kCellSpacing, 0.0f, 0.0f),
                         0.0f, kDir + "/cell_" + std::to_string(index) + ".json");
    }
    check(streamer.cellCount() == static_cast<std::size_t>(kCellCount), "分块全部注册");

    const auto load_start = std::chrono::steady_clock::now();
    for (int index = 0; index < kCellCount; ++index) {
        streamer.update(glm::vec3(static_cast<float>(index) * kCellSpacing, 0.0f, 0.0f),
                        1.0f, 2.0f);
        streamer.waitAll();
        const ow::gfx::SceneStreamer::Stats stats = streamer.stats();
        if (stats.loaded_cells_ != 1) {
            std::fprintf(stderr, "[FAIL] 第 %d 块加载后已加载分块数=%zu（期望 1）\n", index,
                         stats.loaded_cells_);
            ++g_failures;
        }
        if (scene.entityCount() != static_cast<std::size_t>(kEntitiesPerCell)) {
            std::fprintf(stderr, "[FAIL] 第 %d 块实体数=%zu（期望 %d）\n", index,
                         scene.entityCount(), kEntitiesPerCell);
            ++g_failures;
        }
        // 每个实体持有一份共享材质引用
        if (material.use_count() < baseline_refs + kEntitiesPerCell) {
            std::fprintf(stderr, "[FAIL] 第 %d 块材质引用计数=%ld（期望 >= %ld）\n", index,
                         material.use_count(),
                         baseline_refs + static_cast<long>(kEntitiesPerCell));
            ++g_failures;
        }
    }
    const double load_ms = elapsedMs(load_start);
    std::printf("[INFO] scene_stress 串行加载 %d 分块（%d 实体）耗时 %.0f ms\n", kCellCount,
                kCellCount * kEntitiesPerCell, load_ms);
    // 预算宽松：12288 实体 JSON 解析 + 挂载，10 秒内完成（超出说明有明显性能问题）
    check(load_ms < 10000.0, "流送 12000+ 实体在 10 秒预算内");

    // 3. 远离所有分块：全部卸载，实体与引用计数回落
    const auto unload_start = std::chrono::steady_clock::now();
    streamer.update(glm::vec3(100000.0f, 0.0f, 0.0f), 1.0f, 2.0f);
    streamer.waitAll();
    const double unload_ms = elapsedMs(unload_start);
    check(scene.entityCount() == 0, "全部卸载后实体数为 0");
    check(material.use_count() == baseline_refs, "全部卸载后材质引用计数回到基线");
    check(streamer.stats().loaded_cells_ == 0, "全部卸载后已加载分块数为 0");
    std::printf("[INFO] scene_stress 全部卸载耗时 %.0f ms\n", unload_ms);

    // 4. 自适应提交预算：相机跳变到远处后，preload 半径内 7 个分块
    //    应在 2 次 update 内全部提交（4+3），而不是固定预算 1 的 7 次
    {
        // 先远离全部，清空状态
        streamer.update(glm::vec3(100000.0f, 0.0f, 0.0f), 1.0f, 150.0f, 200.0f);
        streamer.waitAll();
        const glm::vec3 jump_center(14.0f * kCellSpacing, 0.0f, 0.0f);  // 块 14
        // 覆盖块 11..17（距离 300，preload 350）
        streamer.update(jump_center, 1.0f, 350.0f, 400.0f);
        const auto after_first = streamer.stats();
        check(after_first.queued_cells_ >= 1, "相机跳变后仍有排队分块");
        check(after_first.loading_cells_ <= 4, "单帧提交受自适应上限约束");
        streamer.update(jump_center, 1.0f, 350.0f, 400.0f);
        const auto after_second = streamer.stats();
        check(after_second.queued_cells_ == 0, "两次 update 内排空队列（自适应预算）");
        streamer.waitAll();
        const auto settled = streamer.stats();
        check(settled.loaded_cells_ + settled.preloaded_cells_ == 7,
              "相机跳变后 7 个分块全部就绪（1 挂载 + 6 预热）");
        check(settled.loaded_cells_ == 1, "只有当前分块挂载");
        // 清理
        streamer.update(glm::vec3(100000.0f, 0.0f, 0.0f), 1.0f, 150.0f, 200.0f);
        streamer.waitAll();
        check(scene.entityCount() == 0, "预算段清理后实体数为 0");
    }

    // 4. 预加载与优先级：
    //    update 一次最多提交 1 个解析任务（最近的先）；cell1 预加载完成但不挂载；
    //    进入加载半径后预加载命中立即挂载（零后台等待）
    {
        streamer.update(glm::vec3(0.0f), 1.0f, 150.0f, 200.0f);
        streamer.waitAll();
        ow::gfx::SceneStreamer::Stats stats = streamer.stats();
        check(stats.loaded_cells_ == 1, "预加载段：当前分块挂载");
        check(stats.preloaded_cells_ >= 1, "预加载段：次近分块预加载完成（未挂载）");
        check(scene.entityCount() == static_cast<std::size_t>(kEntitiesPerCell),
              "预加载完成不产生实体");

        // 相机进入次近分块：预加载命中，update 内同步挂载，无需 waitAll
        streamer.update(glm::vec3(kCellSpacing, 0.0f, 0.0f), 1.0f, 150.0f, 200.0f);
        check(scene.entityCount() == static_cast<std::size_t>(2 * kEntitiesPerCell),
              "预加载分块进入加载半径后立即挂载");
        stats = streamer.stats();
        check(stats.loaded_cells_ == 2, "两块均已挂载");

        // 清理：远离全部卸载
        streamer.update(glm::vec3(100000.0f, 0.0f, 0.0f), 1.0f, 150.0f, 200.0f);
        streamer.waitAll();
        check(scene.entityCount() == 0, "预加载段清理后实体数为 0");
    }

    // 5. LOD 流送：分块场景文件带 LOD 链，加载后按资产名解析出完整链条
    {
        makeLodCell();
        const glm::vec3 lod_center(5000.0f, 0.0f, 0.0f);
        streamer.addCell(lod_center, 0.0f, kDir + "/cell_lod.json");
        streamer.update(lod_center, 1.0f, 150.0f, 200.0f);
        streamer.waitAll();
        check(scene.entityCount() == 2, "LOD 分块挂载 2 实体");
        bool lod_ok = true;
        scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity>, ow::scene::Entity& entity) {
            const auto* mesh = entity.get<ow::gfx::MeshComponent>();
            if (mesh == nullptr) {
                lod_ok = false;
                return;
            }
            if (mesh->lod_meshes_.size() != 2 || mesh->lod_asset_names_.size() != 2 ||
                mesh->lod_max_distances_.size() != 2) {
                lod_ok = false;
                return;
            }
            if (mesh->lod_asset_names_[0] != "cube" || mesh->lod_asset_names_[1] != "sphere" ||
                mesh->lod_max_distances_[1] != 100.0f) {
                lod_ok = false;
            }
        });
        check(lod_ok, "LOD 链资产名/距离随流送恢复");
        streamer.update(glm::vec3(100000.0f, 0.0f, 0.0f), 1.0f, 150.0f, 200.0f);
        streamer.waitAll();
        check(scene.entityCount() == 0, "LOD 分块卸载");
    }

    if (g_failures == 0) {
        std::printf("[OK] scene_stress：%d 分块 × %d 实体流送、引用计数与预算通过\n",
                    kCellCount, kEntitiesPerCell);
        return 0;
    }
    std::fprintf(stderr, "[FAIL] %d 项失败\n", g_failures);
    return 1;
}
