// 场景模块实现：Transform 矩阵、实体容器转发、组件注册表。

#include "ow/scene/scene.hpp"

#include <algorithm>
#include <string_view>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>

namespace ow::scene {
namespace {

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
}

void Scene::collect() {
    entities_.collect();
}

void Scene::clear() {
    ++revision_;
    changes_.push_back(SceneChange{SceneChangeType::Cleared, {}});
    entities_.clear();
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
