// 场景模块自检：Transform 矩阵、组件增删查、组件注册表、实体生命周期。
// 运行方式：ctest --test-dir build --output-on-failure

#include <ow/scene/scene.hpp>

#include <cstdio>
#include <string_view>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        ++g_failures;
        std::fprintf(stderr, "[FAIL] %s\n", what);
    }
}

// 测试组件：带构造参数（可默认构造，满足注册表工厂要求）
struct HealthComponent final : ow::scene::Component {
    int value_ = 100;

    HealthComponent() = default;

    explicit HealthComponent(int value) : value_(value) {}
};

// 测试组件：无状态
struct TagComponent final : ow::scene::Component {};

} // namespace

OW_REGISTER_COMPONENT(health_test, HealthComponent);

int main() {
    // 1. Transform：默认值与矩阵组合
    {
        ow::scene::Entity entity;
        check(entity.transform().position_ == glm::vec3(0.0f), "Transform 初始位置为零");

        entity.transform().position_ = {1.0f, 2.0f, 3.0f};
        const glm::vec4 origin = entity.transform().matrix() * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
        check(origin.x == 1.0f && origin.y == 2.0f && origin.z == 3.0f,
              "矩阵包含平移分量");

        entity.transform().scale_ = {2.0f, 1.0f, 1.0f};
        const glm::vec4 point = entity.transform().matrix() * glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);
        check(point.x == 3.0f, "矩阵包含缩放分量（1 + 2×1）");
    }

    // 2. 组件增删查
    {
        ow::scene::Entity entity;
        auto& health = entity.add<HealthComponent>(50);
        check(health.value_ == 50, "组件构造参数生效");
        check(entity.get<HealthComponent>() == &health, "get 返回同一实例");
        check(entity.get<TagComponent>() == nullptr, "未添加的组件返回 nullptr");
        check(entity.componentCount() == 1, "组件计数正确");

        auto& again = entity.add<HealthComponent>(999);
        check(&again == &health && again.value_ == 50, "重复 add 返回现有实例（忽略参数）");
        check(entity.componentCount() == 1, "重复 add 不增加计数");

        check(entity.remove<HealthComponent>(), "移除存在的组件返回 true");
        check(entity.get<HealthComponent>() == nullptr, "移除后查询为 nullptr");
        check(!entity.remove<HealthComponent>(), "移除不存在的组件返回 false");
    }

    // 3. 组件注册表：注册可见、按名创建、未注册失败
    {
        const std::vector<const char*> names = ow::scene::ComponentRegistry::registeredNames();
        bool has_health = false;
        for (const char* name : names) {
            if (std::string_view(name) == "health_test") {
                has_health = true;
            }
        }
        check(has_health, "注册表包含已注册组件");

        auto created = ow::scene::ComponentRegistry::create("health_test");
        check(created != nullptr, "按名字创建组件成功");
        check(dynamic_cast<HealthComponent*>(created.get()) != nullptr, "创建的类型正确");
        check(ow::scene::ComponentRegistry::create("nonexistent") == nullptr,
              "未注册的名字创建失败");
    }

    // 4. 命名创建挂到实体
    {
        ow::scene::Entity entity;
        ow::scene::Component* created = entity.createComponent("health_test");
        check(created != nullptr, "实体命名创建组件成功");
        check(entity.get<HealthComponent>() != nullptr, "命名创建后可按类型查询");

        ow::scene::Component* again = entity.createComponent("health_test");
        check(again == created, "重复命名创建返回现有实例");
    }

    // 5. Scene 实体生命周期（句柄语义沿用 life::Pool）
    {
        ow::scene::Scene scene;
        check(scene.entityCount() == 0, "初始场景为空");

        const auto first = scene.createEntity();
        const auto second = scene.createEntity();
        check(scene.entityCount() == 2, "实体计数正确");
        check(scene.getEntity(first) != nullptr, "句柄可取实体");

        scene.destroyEntity(first);
        check(scene.getEntity(first) == nullptr, "销毁后句柄失效");
        check(scene.entityCount() == 1, "销毁后计数减一");

        scene.getEntity(second)->add<HealthComponent>(77);
        int visited = 0;
        scene.forEachEntity([&](ow::life::Handle<ow::scene::Entity>, const ow::scene::Entity& entity) {
            ++visited;
            (void)entity;
        });
        check(visited == 1, "遍历访问存活实体");
        check(scene.getEntity(second)->get<HealthComponent>()->value_ == 77,
              "实体上的组件数据保留");
    }

    if (g_failures == 0) {
        std::fprintf(stderr, "[OK] 场景模块自检全部通过\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] 共 %d 项检查失败\n", g_failures);
    return 1;
}
