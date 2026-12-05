// 场景流送自检：分块注册、距离触发、后台解析、主线程挂载/卸载、引用计数、失败重试。
// 运行方式：ctest --test-dir build -R test_streaming --output-on-failure

#include <ow/asset/asset_manager.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/scene_streaming.hpp>
#include <ow/scene/scene.hpp>
#include <ow/scene/serialize.hpp>
#include <ow/task.hpp>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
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

// 测试专用第二组件：与 MeshComponent 一起验证通用组件流送
struct StreamProbeComponent final : ow::scene::Component {
    float value_ = 0.0f;
    std::string tag_;
};

void toJson(const StreamProbeComponent& component, ow::scene::Json& json) {
    json["value"] = component.value_;
    json["tag"] = component.tag_;
}

void fromJson(StreamProbeComponent& component, const ow::scene::Json& json) {
    component.value_ = json.at("value").get<float>();
    component.tag_ = json.at("tag").get<std::string>();
}

OW_REGISTER_COMPONENT_SERIALIZED(stream_probe, StreamProbeComponent);

const std::string kDir = "/tmp/opencode/streaming_test";

std::string makeCellFile(const std::string& name, int entity_count,
                         const glm::vec3& offset) {
    ow::scene::Scene temp;
    for (int i = 0; i < entity_count; ++i) {
        const auto handle = temp.createEntity();
        ow::scene::Entity* entity = temp.getEntity(handle);
        entity->transform().position_ =
            offset + glm::vec3(static_cast<float>(i % 4) * 2.0f, 0.5f,
                               static_cast<float>(i / 4) * 2.0f);
        entity->add<ow::gfx::MeshComponent>(nullptr, nullptr, "cube", "mat");
        StreamProbeComponent& probe = entity->add<StreamProbeComponent>();
        probe.value_ = static_cast<float>(i) * 1.5f;
        probe.tag_ = "probe_" + std::to_string(i);
    }
    const std::string path = kDir + "/" + name;
    ow::scene::saveSceneFile(temp, path);
    return path;
}

} // namespace

int main() {
    std::error_code error;
    std::filesystem::create_directories(kDir, error);

    ow::TaskScheduler tasks(2);
    ow::scene::Scene scene;
    ow::asset::AssetManager assets;
    // 强制链接 mesh_component.cpp：静态库会丢弃未引用编译单元的静态初始化，
    // 导致 MeshComponent 的序列化注册缺失
    ow::gfx::resolveSceneAssets(scene, assets);
    const auto material = std::make_shared<ow::gfx::Material>();
    assets.add("mat", material);
    const long initial_refs = material.use_count();  // assets + local

    const std::string cell_a = makeCellFile("cell_a.json", 8, glm::vec3(0.0f));
    const std::string cell_b = makeCellFile("cell_b.json", 16, glm::vec3(100.0f, 0.0f, 0.0f));
    const std::string cell_c = makeCellFile("cell_c.json", 4, glm::vec3(200.0f, 0.0f, 0.0f));

    {
        ow::gfx::SceneStreamer streamer(tasks, scene, assets);
        streamer.addCell({0.0f, 0.0f, 0.0f}, 0.0f, cell_a);
        streamer.addCell({100.0f, 0.0f, 0.0f}, 0.0f, cell_b);
        streamer.addCell({200.0f, 0.0f, 0.0f}, 0.0f, cell_c);
        check(streamer.cellCount() == 3, "分块注册数量");

        // 1. 相机在 A：仅 A 加载
        streamer.update({0.0f, 0.0f, 0.0f}, 20.0f, 30.0f);
        check(streamer.stats().loading_cells_ == 1, "A 进入加载中");
        streamer.waitAll();
        {
            // 两种组件类型都必须随流送恢复：MeshComponent（资产名）+ StreamProbeComponent
            int mesh_count = 0;
            int probe_count = 0;
            bool fields_ok = true;
            scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity>, ow::scene::Entity& entity) {
                const auto* mesh = entity.get<ow::gfx::MeshComponent>();
                const auto* probe = entity.get<StreamProbeComponent>();
                if (mesh != nullptr) {
                    ++mesh_count;
                    if (mesh->asset_name_ != "cube" || mesh->material_name_ != "mat") {
                        fields_ok = false;
                    }
                }
                if (probe != nullptr) {
                    ++probe_count;
                }
                if (mesh != nullptr && probe == nullptr) {
                    fields_ok = false;
                }
            });
            check(mesh_count == 8, "A 挂载 8 个 MeshComponent");
            check(probe_count == 8, "A 挂载 8 个 StreamProbeComponent");
            check(fields_ok, "MeshComponent 资产名字段恢复");
            // 逐实体核对 probe 值（位置与值一一对应）
            int probe_values_ok = 0;
            scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity>, ow::scene::Entity& entity) {
                const auto* probe = entity.get<StreamProbeComponent>();
                if (probe == nullptr) {
                    return;
                }
                const int index = static_cast<int>(std::lround(probe->value_ / 1.5f));
                if (probe->tag_ == "probe_" + std::to_string(index)) {
                    ++probe_values_ok;
                }
            });
            check(probe_values_ok == 8, "StreamProbeComponent 字段值恢复");
        }
        // 重复 update 不重复提交
        streamer.update({0.0f, 0.0f, 0.0f}, 20.0f, 30.0f);
        streamer.waitAll();
        auto stats = streamer.stats();
        check(stats.loaded_cells_ == 1, "仅 A 已加载");
        check(stats.entities_ == 8, "A 实体数正确");
        check(scene.entityCount() == 8, "主场景实体数");
        check(material.use_count() == initial_refs + 8, "加载后资产引用计数增加");

        // 2. 相机移到 B：A 卸载、B 加载、引用回落
        streamer.update({100.0f, 0.0f, 0.0f}, 20.0f, 30.0f);
        streamer.waitAll();
        stats = streamer.stats();
        check(stats.loaded_cells_ == 1, "仅 B 已加载");
        check(stats.entities_ == 16, "B 实体数正确");
        check(scene.entityCount() == 16, "A 实体已销毁");
        check(material.use_count() == initial_refs + 16, "切换后引用计数正确");

        // 3. 相机在 C：B 卸载
        streamer.update({200.0f, 0.0f, 0.0f}, 20.0f, 30.0f);
        streamer.waitAll();
        check(streamer.stats().entities_ == 4, "C 实体数正确");
        check(scene.entityCount() == 4, "B 实体已销毁");
        check(material.use_count() == initial_refs + 4, "C 加载后引用计数正确");
        streamer.update({1000.0f, 0.0f, 0.0f}, 20.0f, 30.0f);
        streamer.waitAll();
        check(streamer.stats().loaded_cells_ == 0, "远离后全部卸载");
        check(material.use_count() == initial_refs, "全部卸载后引用回落到初始");
        check(scene.entityCount() == 0, "全部卸载后场景为空");

        // 4. 缺失文件：加载失败不挂载，状态可重试
        streamer.addCell({300.0f, 0.0f, 0.0f}, 0.0f, kDir + "/missing.json");
        streamer.update({300.0f, 0.0f, 0.0f}, 20.0f, 30.0f);
        streamer.waitAll();
        check(streamer.stats().loaded_cells_ == 0, "缺失文件不挂载");
        check(streamer.stats().loading_cells_ == 0, "失败后回到未加载状态");

        // 5. 循环加载/卸载 10 次：实体与引用稳定
        bool stable = true;
        for (int i = 0; i < 10; ++i) {
            streamer.update({0.0f, 0.0f, 0.0f}, 20.0f, 30.0f);
            streamer.waitAll();
            if (streamer.stats().entities_ != 8 ||
                material.use_count() != initial_refs + 8) {
                stable = false;
            }
            streamer.update({1000.0f, 0.0f, 0.0f}, 20.0f, 30.0f);
            streamer.waitAll();
            if (streamer.stats().loaded_cells_ != 0 ||
                material.use_count() != initial_refs) {
                stable = false;
            }
        }
        check(stable, "反复加载/卸载引用计数稳定");
    }

    // 流送器析构后场景与资产状态一致
    check(scene.entityCount() == 0, "析构后场景为空");
    check(material.use_count() == initial_refs, "析构后引用计数回落");

    std::filesystem::remove_all(kDir, error);

    if (g_failures == 0) {
        std::printf("[OK] streaming 全部用例通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] %d 项失败\n", g_failures);
    return 1;
}
