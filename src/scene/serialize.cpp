// 场景序列化实现：JSON 文档结构 <-> 场景实体。
// 文档结构（version 1）：
// {
//   "version": 1,
//   "entities": [
//     { "visible": true,
//       "transform": { "position": [x,y,z], "rotation": [x,y,z,w], "scale": [x,y,z] },
//       "components": { "MeshComponent": { ... } } }
//   ]
// }

#include "ow/scene/serialize.hpp"

#include <algorithm>
#include <cstddef>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "ow/log.hpp"

namespace ow::scene {
namespace {

constexpr int SCENE_FORMAT_VERSION = 1;

Json vec3ToJson(const glm::vec3& value) {
    return Json::array({value.x, value.y, value.z});
}

Json quatToJson(const glm::quat& value) {
    return Json::array({value.x, value.y, value.z, value.w});
}

glm::vec3 jsonToVec3(const Json& json, const glm::vec3& fallback) {
    if (!json.is_array() || json.size() != 3) {
        return fallback;
    }
    return {json[0].get<float>(), json[1].get<float>(), json[2].get<float>()};
}

glm::quat jsonToQuat(const Json& json, const glm::quat& fallback) {
    if (!json.is_array() || json.size() != 4) {
        return fallback;
    }
    return {json[3].get<float>(), json[0].get<float>(), json[1].get<float>(),
            json[2].get<float>()};  // glm::quat(w, x, y, z)
}

} // namespace

std::string saveScene(const Scene& scene) {
    Json document;
    document["version"] = SCENE_FORMAT_VERSION;
    Json entities = Json::array();

    scene.forEachEntity([&](life::Handle<Entity>, const Entity& entity) {
        Json node;
        node["visible"] = entity.visible();

        const Transform& transform = entity.transform();
        node["transform"] = {
            {"position", vec3ToJson(transform.position_)},
            {"rotation", quatToJson(transform.rotation_)},
            {"scale", vec3ToJson(transform.scale_)},
        };

        Json components = Json::object();
        // 组件容器是哈希表：按名字排序，保证存档内容稳定（便于 diff）
        std::vector<std::pair<std::string, std::string>> encoded;
        entity.forEachComponent([&](const Component& component) {
            const ComponentRegistry::Info info = ComponentRegistry::describe(component);
            if (info.name_.empty()) {
                throw std::runtime_error(
                    "组件类型未注册，无法序列化（用 OW_REGISTER_COMPONENT_SERIALIZED 注册）");
            }
            if (info.codec_.save_ == nullptr) {
                throw std::runtime_error(std::format(
                    "组件 {} 未提供序列化编解码（用 OW_REGISTER_COMPONENT_SERIALIZED 注册）",
                    info.name_));
            }
            encoded.emplace_back(std::string(info.name_), info.codec_.save_(component));
        });
        std::sort(encoded.begin(), encoded.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [name, text] : encoded) {
            components[name] = Json::parse(text);
        }
        if (!components.empty()) {
            node["components"] = std::move(components);
        }
        entities.push_back(std::move(node));
    });

    document["entities"] = std::move(entities);
    return document.dump(2);
}

void loadScene(Scene& scene, std::string_view json_text) {
    Json document;
    try {
        document = Json::parse(json_text.begin(), json_text.end());
    } catch (const std::exception& error) {
        throw std::runtime_error(std::format("场景 JSON 解析失败：{}", error.what()));
    }

    const auto version = document.find("version");
    if (version == document.end() || !version->is_number_integer()) {
        throw std::runtime_error("场景文档缺少 version 字段");
    }
    if (version->get<int>() > SCENE_FORMAT_VERSION) {
        throw std::runtime_error(
            std::format("场景版本 {} 高于当前支持的 {}", version->get<int>(),
                        SCENE_FORMAT_VERSION));
    }

    const auto entities = document.find("entities");
    if (entities == document.end() || !entities->is_array()) {
        throw std::runtime_error("场景文档缺少 entities 数组");
    }

    // 清空后重建：句柄不复用旧场景，避免悬垂引用
    scene.clear();

    std::size_t loaded = 0;
    for (const Json& node : *entities) {
        if (!node.is_object()) {
            throw std::runtime_error("场景实体节点必须是对象");
        }
        const life::Handle<Entity> handle = scene.createEntity();
        Entity* entity = scene.getEntity(handle);
        if (entity == nullptr) {
            throw std::runtime_error("创建实体失败");
        }

        entity->setVisible(node.value("visible", true));

        const auto transform = node.find("transform");
        if (transform != node.end() && transform->is_object()) {
            Transform& target = entity->transform();
            target.position_ = jsonToVec3(transform->value("position", Json::array()),
                                          target.position_);
            target.rotation_ = jsonToQuat(transform->value("rotation", Json::array()),
                                          target.rotation_);
            target.scale_ = jsonToVec3(transform->value("scale", Json::array()), target.scale_);
        }

        const auto components = node.find("components");
        if (components != node.end()) {
            if (!components->is_object()) {
                throw std::runtime_error("components 字段必须是对象");
            }
            for (auto& [name, value] : components->items()) {
                Component* component = entity->createComponent(name);
                if (component == nullptr) {
                    throw std::runtime_error(
                        std::format("场景引用了未注册的组件：{}", name));
                }
                const ComponentRegistry::Info info = ComponentRegistry::describe(*component);
                if (info.codec_.load_ == nullptr) {
                    throw std::runtime_error(
                        std::format("组件 {} 未提供反序列化编解码", name));
                }
                try {
                    info.codec_.load_(*component, value.dump());
                } catch (const std::exception& error) {
                    throw std::runtime_error(
                        std::format("组件 {} 反序列化失败：{}", name, error.what()));
                }
            }
        }
        ++loaded;
    }

    OW_LOG_INFO("场景已加载：{} 个实体（版本 {}）", loaded, version->get<int>());
}

void saveSceneFile(const Scene& scene, std::string_view path) {
    const std::string text = saveScene(scene);
    std::ofstream file(std::string(path), std::ios::binary | std::ios::trunc);
    if (!file.is_open()) {
        throw std::runtime_error(std::format("无法写入场景文件：{}", path));
    }
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!file.good()) {
        throw std::runtime_error(std::format("写入场景文件失败：{}", path));
    }
    OW_LOG_INFO("场景已保存：{}（{} 字节）", path, text.size());
}

void loadSceneFile(Scene& scene, std::string_view path) {
    std::ifstream file(std::string(path), std::ios::binary);
    if (!file.is_open()) {
        throw std::runtime_error(std::format("无法读取场景文件：{}", path));
    }
    std::ostringstream buffer;
    buffer << file.rdbuf();
    loadScene(scene, buffer.str());
}

} // namespace ow::scene
