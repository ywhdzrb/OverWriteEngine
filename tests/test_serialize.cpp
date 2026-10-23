// 场景序列化自检：JSON 往返、内置字段、组件编解码、错误路径。
// 运行方式：ctest --test-dir build --output-on-failure

#include <ow/scene/serialize.hpp>

#include <ow/asset/asset_manager.hpp>
#include <ow/gfx/mesh_component.hpp>

#include <cstdio>
#include <cmath>
#include <stdexcept>
#include <string>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

struct TestComponent final : ow::scene::Component {
    int value_ = 0;
    float speed_ = 1.0f;
};

// ADL 编解码：注册宏会检测这两个函数
void toJson(const TestComponent& component, ow::scene::Json& json) {
    json["value"] = component.value_;
    json["speed"] = component.speed_;
}

void fromJson(TestComponent& component, const ow::scene::Json& json) {
    component.value_ = json.value("value", 0);
    component.speed_ = json.value("speed", 1.0f);
}

struct UnregisteredComponent final : ow::scene::Component {
    int hidden_ = 1;
};

} // namespace

OW_REGISTER_COMPONENT_SERIALIZED(test_component, TestComponent);

int main() {
    // 1. 往返：Transform / 可见性 / 自定义组件 / 网格资产名
    {
        ow::scene::Scene source;
        const auto first = source.createEntity();
        auto* entity = source.getEntity(first);
        entity->transform().position_ = {1.5f, -2.0f, 3.25f};
        entity->transform().scale_ = {2.0f, 2.0f, 2.0f};
        entity->transform().rotation_ = glm::angleAxis(glm::radians(45.0f), glm::vec3(0, 1, 0));
        entity->setVisible(false);
        auto& component = entity->add<TestComponent>();
        component.value_ = 42;
        component.speed_ = 2.5f;
        auto& mesh = entity->add<ow::gfx::MeshComponent>();
        mesh.asset_name_ = "cube";
        mesh.material_name_ = "stone";

        const std::string json = ow::scene::saveScene(source);
        check(json.find("\"version\": 1") != std::string::npos, "文档包含版本字段");
        check(json.find("\"mesh_component\"") != std::string::npos ||
                  json.find("\"mesh\"") != std::string::npos,
              "文档包含网格组件");
        check(json.find("\"test_component\"") != std::string::npos, "文档包含自定义组件");

        ow::scene::Scene target;
        ow::scene::loadScene(target, json);
        check(target.entityCount() == 1, "加载后实体数量一致");

        ow::scene::Entity* loaded = nullptr;
        target.forEachEntity([&](ow::life::Handle<ow::scene::Entity>, ow::scene::Entity& value) {
            loaded = &value;
        });
        check(loaded != nullptr, "加载后能取到实体");
        if (loaded != nullptr) {
            check(!loaded->visible(), "可见性往返");
            check(std::abs(loaded->transform().position_.x - 1.5f) < 1e-5f &&
                      std::abs(loaded->transform().position_.y + 2.0f) < 1e-5f &&
                      std::abs(loaded->transform().position_.z - 3.25f) < 1e-5f,
                  "位置往返");
            check(std::abs(loaded->transform().scale_.x - 2.0f) < 1e-5f, "缩放往返");
            const auto* loaded_component = loaded->get<TestComponent>();
            check(loaded_component != nullptr && loaded_component->value_ == 42,
                  "自定义组件字段往返");
            check(loaded_component != nullptr &&
                      std::abs(loaded_component->speed_ - 2.5f) < 1e-5f,
                  "自定义组件浮点字段往返");
            const auto* loaded_mesh = loaded->get<ow::gfx::MeshComponent>();
            check(loaded_mesh != nullptr && loaded_mesh->asset_name_ == "cube",
                  "网格资产名往返");
            check(loaded_mesh != nullptr && loaded_mesh->material_name_ == "stone",
                  "材质资产名往返");
        }
    }

    // 2. 加载会先清空目标场景
    {
        ow::scene::Scene scene;
        (void)scene.createEntity();
        (void)scene.createEntity();
        ow::scene::Scene source;
        (void)source.createEntity();
        ow::scene::loadScene(scene, ow::scene::saveScene(source));
        check(scene.entityCount() == 1, "加载前清空目标场景");
    }

    // 3. 非法 JSON 抛异常
    {
        ow::scene::Scene scene;
        bool threw = false;
        try {
            ow::scene::loadScene(scene, "{ not json");
        } catch (const std::runtime_error&) {
            threw = true;
        }
        check(threw, "非法 JSON 抛 std::runtime_error");
    }

    // 4. 版本过高拒绝加载
    {
        ow::scene::Scene scene;
        bool threw = false;
        try {
            ow::scene::loadScene(scene, R"({"version": 99, "entities": []})");
        } catch (const std::runtime_error&) {
            threw = true;
        }
        check(threw, "过高的格式版本被拒绝");
    }

    // 5. 未注册组件无法保存（不静默丢数据）
    {
        ow::scene::Scene scene;
        const auto handle = scene.createEntity();
        scene.getEntity(handle)->add<UnregisteredComponent>();
        bool threw = false;
        try {
            (void)ow::scene::saveScene(scene);
        } catch (const std::runtime_error&) {
            threw = true;
        }
        check(threw, "未注册组件保存时报错");
    }

    // 6. 未知组件名加载时报错
    {
        ow::scene::Scene scene;
        bool threw = false;
        try {
            ow::scene::loadScene(
                scene, R"({"version": 1, "entities": [{"components": {"nope": {}}}]})");
        } catch (const std::runtime_error&) {
            threw = true;
        }
        check(threw, "未知组件名加载时报错");
    }

    // 7. 资产解析帮助函数：空资产表时保持空指针且不崩
    {
        ow::scene::Scene scene;
        const auto handle = scene.createEntity();
        scene.getEntity(handle)->add<ow::gfx::MeshComponent>().asset_name_ = "missing";
        ow::asset::AssetManager assets;
        ow::gfx::resolveSceneAssets(scene, assets);
        check(scene.getEntity(handle)->get<ow::gfx::MeshComponent>()->mesh_ == nullptr,
              "资产缺失时网格保持空指针");
    }

    if (g_failures == 0) {
        std::printf("[OK] 场景序列化全部通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项失败\n", g_failures);
    return 1;
}
