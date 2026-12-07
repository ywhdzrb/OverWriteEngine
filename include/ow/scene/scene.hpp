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
#include <optional>
#include <string>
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

    // 静态标记：大场景中不变的实体（植被/建筑）。Renderer 收集缓存按空间网格
    // 组织静态实体，每帧只遍历相机视锥覆盖的单元；标记后需调用
    // Renderer::invalidateCollectCache() 重建缓存。静态实体约定不再移动。
    [[nodiscard]] bool isStatic() const noexcept { return static_; }
    void setStatic(bool is_static) noexcept { static_ = is_static; }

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

    // 遍历全部组件（序列化/调试用）；回调签名 void(Component&)（const 版本传 const Component&）。
    // 回调内不得增删组件（会失效迭代器）。
    template <typename F>
    void forEachComponent(F&& fn) {
        for (auto& entry : components_) {
            fn(*entry.component_);
        }
    }

    template <typename F>
    void forEachComponent(F&& fn) const {
        for (const auto& entry : components_) {
            fn(*entry.component_);
        }
    }

    // 按注册名创建组件（编辑器/脚本入口）；类型未注册返回 nullptr。
    // 已存在同类型组件时返回现有实例。
    [[nodiscard]] Component* createComponent(std::string_view name);

private:
    // 组件槽：组件类型通常只有 1-4 个，小 vector 线性查找比哈希表更快（无哈希、缓存友好）
    struct ComponentEntry {
        std::type_index type_;
        std::unique_ptr<Component> component_;
    };

    Transform transform_{};
    bool visible_ = true;
    bool static_ = false;
    std::vector<ComponentEntry> components_;
};

// 组件序列化编解码（JSON 文本）：由 OW_REGISTER_COMPONENT_SERIALIZED 生成。
// 只依赖字符串，注册表本身不引入 JSON 库。
struct ComponentCodec {
    std::string (*save_)(const Component&) = nullptr;
    void (*load_)(Component&, std::string_view) = nullptr;
};

// 组件类型注册表：名字 → 工厂（静态初始化期注册，运行期创建）+ 可选序列化编解码。
class ComponentRegistry {
public:
    using Factory = std::unique_ptr<Component> (*)();  // 函数指针：静态初始化期安全
    using Codec = ComponentCodec;

    // 注册（供 OW_REGISTER_COMPONENT 宏调用）。重名拒绝后来者。
    static bool add(const char* name, Factory factory, std::type_index type,
                    ComponentCodec codec = ComponentCodec{}) noexcept;

    // 按名字创建；类型未注册返回 nullptr
    [[nodiscard]] static std::unique_ptr<Component> create(std::string_view name);

    // 全部已注册组件名（字典序；编辑器/调试用）
    [[nodiscard]] static std::vector<const char*> registeredNames();

    // 按组件实例反查注册信息（场景序列化用）；未注册时 name_ 为空
    struct Info {
        std::string_view name_;
        Codec codec_;
    };
    [[nodiscard]] static Info describe(const Component& component) noexcept;
};

// 场景：实体容器（life::Pool 管理生命周期）
// 场景变更记录：Renderer 增量维护收集缓存（避免流送挂载时全量重建）
enum class SceneChangeType : std::uint8_t { Created, Destroyed, Cleared };
struct SceneChange {
    SceneChangeType type_ = SceneChangeType::Created;
    life::Handle<Entity> handle_{};
};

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
    // 安全点回收：销毁标记的实体在此真正析构（主循环每帧调用；回调外调用）
    void collect();
    // 销毁全部实体（加载场景/切换关卡用）
    void clear();

    [[nodiscard]] Entity* getEntity(life::Handle<Entity> handle) noexcept;
    [[nodiscard]] const Entity* getEntity(life::Handle<Entity> handle) const noexcept;
    [[nodiscard]] std::size_t entityCount() const noexcept;

    // 父子层级：子实体的世界矩阵 = 父世界矩阵 * 本地矩阵。
    // setParent 校验句柄有效、非自指、不成环；失败返回 false（不改动现有关系）。
    bool setParent(life::Handle<Entity> child, life::Handle<Entity> parent);
    // 解除父子关系（子实体的本地变换不变；世界位置会跳变）
    void clearParent(life::Handle<Entity> child);
    [[nodiscard]] std::optional<life::Handle<Entity>> parentOf(
        life::Handle<Entity> child) const;
    // 世界矩阵：沿父链累乘；父链中失效的句柄按根处理
    [[nodiscard]] glm::mat4 worldMatrix(life::Handle<Entity> handle) const;
    // 场景修订号：实体增删/清空时递增（Renderer 大场景收集缓存的有效性依据）
    [[nodiscard]] std::uint64_t revision() const noexcept { return revision_; }

    // 变更日志：自上次 clearChanges 以来的实体增删；Renderer 增量重建收集缓存
    [[nodiscard]] const std::vector<SceneChange>& changes() const noexcept { return changes_; }
    void clearChanges() const noexcept { changes_.clear(); }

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
    // child key -> parent；键 = generation<<32 | index（与实体池句柄一致）
    std::unordered_map<std::uint64_t, life::Handle<Entity>> parents_;
    std::uint64_t revision_ = 1;
    // mutable：变更日志的消费（clearChanges）不改变场景内容，允许 const Scene 上增量更新缓存
    mutable std::vector<SceneChange> changes_;
};

} // namespace ow::scene

// 组件注册宏：在组件实现文件里写一行（同一 TU 不可注册两个同名组件）。
// 注册的组件类型必须可默认构造（注册表按名字创建时无法传参）。
// 需要场景序列化支持的组件改用 OW_REGISTER_COMPONENT_SERIALIZED（见 scene/serialize.hpp）。
#define OW_REGISTER_COMPONENT(component_name, ComponentType)                             \
    static_assert(::std::is_default_constructible_v<ComponentType>,                      \
                  "注册到组件注册表的类型必须可默认构造");                              \
    namespace {                                                                          \
    ::std::unique_ptr<::ow::scene::Component> ow_component_factory_##component_name() {   \
        return ::std::make_unique<ComponentType>();                                       \
    }                                                                                    \
    [[maybe_unused]] const bool ow_component_registration_##component_name =              \
        ::ow::scene::ComponentRegistry::add(                                             \
            #component_name, &ow_component_factory_##component_name,                     \
            ::std::type_index(typeid(ComponentType)));                                    \
    }

// 模板实现（头文件内：组合组件类型与容器语义）
namespace ow::scene {

template <typename T, typename... Args>
T& Entity::add(Args&&... args) {
    static_assert(std::is_base_of_v<Component, T>, "组件必须派生自 ow::scene::Component");
    const std::type_index index(typeid(T));
    for (const ComponentEntry& entry : components_) {
        if (entry.type_ == index) {
            return static_cast<T&>(*entry.component_);
        }
    }
    auto component = std::make_unique<T>(std::forward<Args>(args)...);
    T& reference = *component;
    components_.push_back(ComponentEntry{index, std::move(component)});
    return reference;
}

template <typename T>
T* Entity::get() noexcept {
    static_assert(std::is_base_of_v<Component, T>, "组件必须派生自 ow::scene::Component");
    const std::type_index index(typeid(T));
    for (const ComponentEntry& entry : components_) {
        if (entry.type_ == index) {
            return static_cast<T*>(entry.component_.get());
        }
    }
    return nullptr;
}

template <typename T>
const T* Entity::get() const noexcept {
    static_assert(std::is_base_of_v<Component, T>, "组件必须派生自 ow::scene::Component");
    const std::type_index index(typeid(T));
    for (const ComponentEntry& entry : components_) {
        if (entry.type_ == index) {
            return static_cast<const T*>(entry.component_.get());
        }
    }
    return nullptr;
}

template <typename T>
bool Entity::remove() noexcept {
    static_assert(std::is_base_of_v<Component, T>, "组件必须派生自 ow::scene::Component");
    const std::type_index index(typeid(T));
    for (auto it = components_.begin(); it != components_.end(); ++it) {
        if (it->type_ == index) {
            components_.erase(it);
            return true;
        }
    }
    return false;
}

} // namespace ow::scene
