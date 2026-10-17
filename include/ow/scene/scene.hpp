// 场景模块：实体-组件模型与场景容器（引擎设施，不含玩法）。
// 设计：
//   - Entity = 内置 Transform + 任意组件（类型擦除容器，每类型至多一个）
//   - Scene = life::Pool<Entity>（句柄防悬垂、延迟回收、遍历中安全增删）
//   - ComponentRegistry：组件类型按名字注册（编辑器/序列化/脚本的地基，v1 支持命名创建）
// 扩展性：新增组件零侵入——任意 Component 派生类型直接 add<T>()；
//        注册后可经 Entity::createComponent 按名字动态创建（未来编辑器的"添加组件"入口）。
// 性能演进：v1 用 type_index → unique_ptr 哈希容器；大规模时演进为按组件类型分池（SoA）。
// 红线：本模块只提供数据模型与容器语义，不含任何玩法逻辑。
// 线程安全：无。主线程使用。

#pragma once

#include <cstddef>
#include <memory>
#include <string_view>
#include <type_traits>
#include <typeindex>
#include <unordered_map>
#include <utility>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "ow/life.hpp"

namespace ow::scene {

// Transform：所有实体内置的变换组件
struct Transform {
    glm::vec3 position_{0.0f};
    glm::quat rotation_{1.0f, 0.0f, 0.0f, 0.0f};  // 单位四元数
    glm::vec3 scale_{1.0f};

    // 模型矩阵：平移 × 旋转 × 缩放
    [[nodiscard]] glm::mat4 matrix() const noexcept;
};

// 组件基类：自定义组件继承它，获得类型擦除存储与命名创建能力
class Component {
public:
    virtual ~Component() = default;
};

// 实体：内置 Transform + 组件容器（每类型至多一个组件）
class Entity {
public:
    Entity() = default;
    Entity(const Entity&) = delete;
    Entity& operator=(const Entity&) = delete;
    // Pool 存储需要移动语义（槽位扩容时转移）；组件容器移动后源为空
    Entity(Entity&&) = default;
    Entity& operator=(Entity&&) = default;
    ~Entity() = default;

    [[nodiscard]] Transform& transform() noexcept;
    [[nodiscard]] const Transform& transform() const noexcept;

    [[nodiscard]] bool visible() const noexcept;
    void setVisible(bool visible) noexcept;

    // 添加组件；已存在同类型时返回现有实例（忽略构造参数）
    template <typename T, typename... Args>
    T& add(Args&&... args);

    // 查询组件；无此类型返回 nullptr
    template <typename T>
    [[nodiscard]] T* get() noexcept;
    template <typename T>
    [[nodiscard]] const T* get() const noexcept;

    // 移除组件；原本不存在返回 false
    template <typename T>
    bool remove() noexcept;

    // 组件数量（调试/序列化用）
    [[nodiscard]] std::size_t componentCount() const noexcept;

    // 按注册名创建组件（编辑器/脚本入口）；类型未注册返回 nullptr。
    // 已存在同类型组件时返回现有实例。
    [[nodiscard]] Component* createComponent(std::string_view name);

private:
    Transform transform_{};
    bool visible_ = true;
    std::unordered_map<std::type_index, std::unique_ptr<Component>> components_;
};

// 组件类型注册表：名字 → 工厂（静态初始化期注册，运行期创建）
class ComponentRegistry {
public:
    using Factory = std::unique_ptr<Component> (*)();  // 函数指针：静态初始化期安全

    // 注册（供 OW_REGISTER_COMPONENT 宏调用）。重名拒绝后来者。
    static bool add(const char* name, Factory factory) noexcept;

    // 按名字创建；类型未注册返回 nullptr
    [[nodiscard]] static std::unique_ptr<Component> create(std::string_view name);

    // 全部已注册组件名（字典序；编辑器/调试用）
    [[nodiscard]] static std::vector<const char*> registeredNames();
};

// 场景：实体容器（life::Pool 管理生命周期）
class Scene {
public:
    Scene() = default;
    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;
    Scene(Scene&&) = delete;
    Scene& operator=(Scene&&) = delete;
    ~Scene() = default;

    [[nodiscard]] life::Handle<Entity> createEntity();
    void destroyEntity(life::Handle<Entity> handle);

    [[nodiscard]] Entity* getEntity(life::Handle<Entity> handle) noexcept;
    [[nodiscard]] const Entity* getEntity(life::Handle<Entity> handle) const noexcept;
    [[nodiscard]] std::size_t entityCount() const noexcept;

    // 遍历存活实体；回调签名 void(life::Handle<Entity>, Entity&)（const 版本传 const Entity&）。
    // 回调内可安全创建/销毁实体。
    template <typename F>
    void forEachEntity(F&& fn) {
        entities_.forEach(std::forward<F>(fn));
    }

    template <typename F>
    void forEachEntity(F&& fn) const {
        entities_.forEach(std::forward<F>(fn));
    }

private:
    life::Pool<Entity> entities_;
};

} // namespace ow::scene

// 组件注册宏：在组件实现文件里写一行（同一 TU 不可注册两个同名组件）。
// 注册的组件类型必须可默认构造（注册表按名字创建时无法传参）。
#define OW_REGISTER_COMPONENT(component_name, ComponentType)                             \
    static_assert(::std::is_default_constructible_v<ComponentType>,                      \
                  "注册到组件注册表的类型必须可默认构造");                              \
    namespace {                                                                          \
    ::std::unique_ptr<::ow::scene::Component> ow_component_factory_##component_name() {   \
        return ::std::make_unique<ComponentType>();                                       \
    }                                                                                    \
    [[maybe_unused]] const bool ow_component_registration_##component_name =              \
        ::ow::scene::ComponentRegistry::add(#component_name,                              \
                                            &ow_component_factory_##component_name);      \
    }

// 模板实现（头文件内：组合组件类型与容器语义）
namespace ow::scene {

template <typename T, typename... Args>
T& Entity::add(Args&&... args) {
    static_assert(std::is_base_of_v<Component, T>, "组件必须派生自 ow::scene::Component");
    const std::type_index index(typeid(T));
    auto it = components_.find(index);
    if (it != components_.end()) {
        return *static_cast<T*>(it->second.get());
    }
    auto component = std::make_unique<T>(std::forward<Args>(args)...);
    T& reference = *component;
    components_.emplace(index, std::move(component));
    return reference;
}

template <typename T>
T* Entity::get() noexcept {
    static_assert(std::is_base_of_v<Component, T>, "组件必须派生自 ow::scene::Component");
    auto it = components_.find(std::type_index(typeid(T)));
    return it == components_.end() ? nullptr : static_cast<T*>(it->second.get());
}

template <typename T>
const T* Entity::get() const noexcept {
    static_assert(std::is_base_of_v<Component, T>, "组件必须派生自 ow::scene::Component");
    auto it = components_.find(std::type_index(typeid(T)));
    return it == components_.end() ? nullptr : static_cast<const T*>(it->second.get());
}

template <typename T>
bool Entity::remove() noexcept {
    static_assert(std::is_base_of_v<Component, T>, "组件必须派生自 ow::scene::Component");
    return components_.erase(std::type_index(typeid(T))) > 0;
}

} // namespace ow::scene
