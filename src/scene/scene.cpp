// 场景模块实现：Transform 矩阵、实体容器转发、组件注册表。

#include "ow/scene/scene.hpp"

#include <algorithm>
#include <string_view>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

namespace ow::scene {
namespace {

std::uint64_t handleKey(life::Handle<Entity> handle) noexcept {
    return (static_cast<std::uint64_t>(handle.generation) << 32U) |
           static_cast<std::uint64_t>(handle.index);
}

life::Handle<Entity> handleFromKey(std::uint64_t key) noexcept {
    life::Handle<Entity> handle;
    handle.index = static_cast<std::uint32_t>(key & 0xFFFFFFFFULL);
    handle.generation = static_cast<std::uint32_t>(key >> 32U);
    return handle;
}

struct Entry {
    const char* name_;
    std::unique_ptr<Component> (*factory_)();
    std::type_index type_;
    ComponentRegistry::Codec codec_;
};

struct Storage {
    std::vector<Entry> entries_;
};

// 函数内静态：规避静态初始化顺序问题（SIOF）
Storage& storage() {
    static Storage instance;
    return instance;
}

} // namespace

glm::mat4 Transform::matrix() const noexcept {
    glm::mat4 model = glm::translate(glm::mat4(1.0f), position_);
    model *= glm::mat4_cast(rotation_);
    return glm::scale(model, scale_);
}

Transform& Entity::transform() noexcept {
    return transform_;
}

const Transform& Entity::transform() const noexcept {
    return transform_;
}

bool Entity::visible() const noexcept {
    return visible_;
}

void Entity::setVisible(bool visible) noexcept {
    visible_ = visible;
}

std::size_t Entity::componentCount() const noexcept {
    return components_.size();
}

Component* Entity::createComponent(std::string_view name) {
    auto created = ComponentRegistry::create(name);
    if (!created) {
        return nullptr;
    }
    const std::type_index index(typeid(*created));
    for (ComponentEntry& entry : components_) {
        if (entry.type_ == index) {
            return entry.component_.get();  // 已存在同类型：返回现有实例，丢弃新建的
        }
    }
    Component* reference = created.get();
    components_.push_back(ComponentEntry{index, std::move(created)});
    return reference;
}

bool ComponentRegistry::add(const char* name, Factory factory, std::type_index type,
                            Codec codec) noexcept {
    try {
        Storage& s = storage();
        for (const Entry& entry : s.entries_) {
            if (std::string_view(entry.name_) == name) {
                return false;  // 重名拒绝后来者
            }
        }
        s.entries_.push_back(Entry{name, factory, type, codec});
        return true;
    } catch (...) {
        return false;  // 注册期内存不足：视为注册失败
    }
}

std::unique_ptr<Component> ComponentRegistry::create(std::string_view name) {
    Storage& s = storage();
    for (const Entry& entry : s.entries_) {
        if (std::string_view(entry.name_) == name) {
            return entry.factory_();
        }
    }
    return nullptr;
}

ComponentRegistry::Info ComponentRegistry::describe(const Component& component) noexcept {
    const Storage& s = storage();
    const std::type_index type(typeid(component));
    for (const Entry& entry : s.entries_) {
        if (entry.type_ == type) {
            return Info{entry.name_, entry.codec_};
        }
    }
    return Info{};
}

std::vector<const char*> ComponentRegistry::registeredNames() {
    Storage& s = storage();
    std::vector<const char*> names;
    names.reserve(s.entries_.size());
    for (const Entry& entry : s.entries_) {
        names.push_back(entry.name_);
    }
    std::sort(names.begin(), names.end(), [](const char* a, const char* b) {
        return std::string_view(a) < std::string_view(b);
    });
    return names;
}

life::Handle<Entity> Scene::createEntity() {
    ++revision_;
    const life::Handle<Entity> handle = entities_.create();
    changes_.push_back(SceneChange{SceneChangeType::Created, handle});
    return handle;
}

void Scene::destroyEntity(life::Handle<Entity> handle) {
    ++revision_;
    changes_.push_back(SceneChange{SceneChangeType::Destroyed, handle});
    entities_.destroy(handle);
    // 子实体解除父子关系（本地变换不变）；自身作为子也清理
    const std::uint64_t key = handleKey(handle);
    std::erase_if(parents_, [this, key](const auto& entry) {
        return entry.first == key || handleKey(entry.second) == key;
    });
}

void Scene::collect() {
    entities_.collect();
    // 清理指向已回收实体的父引用
    std::erase_if(parents_, [this](const auto& entry) {
        return entities_.get(handleFromKey(entry.first)) == nullptr ||
               entities_.get(entry.second) == nullptr;
    });
}

void Scene::clear() {
    ++revision_;
    changes_.push_back(SceneChange{SceneChangeType::Cleared, {}});
    entities_.clear();
    parents_.clear();
}

bool Scene::setParent(life::Handle<Entity> child, life::Handle<Entity> parent) {
    if (child == parent || entities_.get(child) == nullptr ||
        entities_.get(parent) == nullptr) {
        return false;
    }
    // 防环：沿 parent 链查找 child
    std::optional<life::Handle<Entity>> cursor = parent;
    std::size_t guard = 0;
    while (cursor.has_value() && guard < 4096) {
        if (*cursor == child) {
            return false;
        }
        const auto found = parents_.find(handleKey(*cursor));
        cursor = found != parents_.end() ? std::optional<life::Handle<Entity>>(found->second)
                                         : std::nullopt;
        ++guard;
    }
    parents_[handleKey(child)] = parent;
    ++revision_;  // 层级变化让渲染收集缓存失效
    return true;
}

void Scene::clearParent(life::Handle<Entity> child) {
    if (parents_.erase(handleKey(child)) > 0U) {
        ++revision_;
    }
}

std::optional<life::Handle<Entity>> Scene::parentOf(life::Handle<Entity> child) const {
    const auto found = parents_.find(handleKey(child));
    if (found == parents_.end()) {
        return std::nullopt;
    }
    return found->second;
}

glm::mat4 Scene::worldMatrix(life::Handle<Entity> handle) const {
    const Entity* entity = entities_.get(handle);
    if (entity == nullptr) {
        return glm::mat4(1.0f);
    }
    glm::mat4 matrix = entity->transform().matrix();
    life::Handle<Entity> cursor = handle;
    std::size_t guard = 0;
    while (guard < 4096) {
        const auto found = parents_.find(handleKey(cursor));
        if (found == parents_.end()) {
            break;
        }
        const Entity* parent_entity = entities_.get(found->second);
        if (parent_entity == nullptr) {
            break;
        }
        matrix = parent_entity->transform().matrix() * matrix;
        cursor = found->second;
        ++guard;
    }
    return matrix;
}

Entity* Scene::getEntity(life::Handle<Entity> handle) noexcept {
    return entities_.get(handle);
}

const Entity* Scene::getEntity(life::Handle<Entity> handle) const noexcept {
    return entities_.get(handle);
}

std::size_t Scene::entityCount() const noexcept {
    return entities_.aliveCount();
}

} // namespace ow::scene
