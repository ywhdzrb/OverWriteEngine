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
    auto it = components_.find(index);
    if (it != components_.end()) {
        return it->second.get();  // 已存在同类型：返回现有实例，丢弃新建的
    }
    Component* reference = created.get();
    components_.emplace(index, std::move(created));
    return reference;
}

bool ComponentRegistry::add(const char* name, Factory factory) noexcept {
    try {
        Storage& s = storage();
        for (const Entry& entry : s.entries_) {
            if (std::string_view(entry.name_) == name) {
                return false;  // 重名拒绝后来者
            }
        }
        s.entries_.push_back(Entry{name, factory});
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
    return entities_.create();
}

void Scene::destroyEntity(life::Handle<Entity> handle) {
    entities_.destroy(handle);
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
