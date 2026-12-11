// 场景序列化：JSON 存档读档（引擎设施，不含玩法）。
// 设计：
//   - 场景文档保存实体顺序、可见性、Transform 与全部已注册组件
//   - 组件编解码由注册时挂接（OW_REGISTER_COMPONENT_SERIALIZED），
//     组件自身决定字段布局；未注册或未提供编解码的组件在保存时显式报错（不静默丢数据）
//   - 引用型资源优先保存资产名；匿名基础网格/材质内嵌几何与常用材质参数，
//     加载后经 gfx::resolveSceneAssets(scene, assets, device) 重建
//     （子网格、LOD 链与 load 的非压缩纹理可内嵌；KTX2/BC7 仍需资产名）
//   - 加载采用"清空后重建"：先清空目标场景，避免句柄混用
// 依赖：nlohmann/json（vendored 单头）。本头文件会展开 JSON 模板，仅序列化相关 TU 包含。
// 线程安全：无。主线程使用。

#pragma once

#include <format>
#include <stdexcept>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "ow/scene/scene.hpp"

namespace ow::scene {

// 有序 JSON：字段顺序稳定，便于人工 diff
using Json = nlohmann::ordered_json;

// 保存为 JSON 文本；组件不可序列化时抛 std::runtime_error
[[nodiscard]] std::string saveScene(const Scene& scene);

// 从 JSON 文本加载（先清空场景）；格式错误或组件未知时抛 std::runtime_error
void loadScene(Scene& scene, std::string_view json_text);

// 文件便捷接口（读写失败抛 std::runtime_error）
void saveSceneFile(const Scene& scene, std::string_view path);
void loadSceneFile(Scene& scene, std::string_view path);

namespace detail {

// 组件序列化契约：ADL 找到 toJson(const T&, Json&) 与 fromJson(T&, const Json&)
template <typename T>
concept JsonSerializableComponent =
    requires(const T& value, Json& json) { toJson(value, json); } &&
    requires(T& value, const Json& json) { fromJson(value, json); };

template <typename T>
std::string componentSaveThunk(const Component& component) {
    Json json = Json::object();
    toJson(static_cast<const T&>(component), json);
    return json.dump();
}

template <typename T>
void componentLoadThunk(Component& component, std::string_view text) {
    const Json json = Json::parse(text.begin(), text.end());
    fromJson(static_cast<T&>(component), json);
}

} // namespace detail

} // namespace ow::scene

// 注册可序列化组件：要求 ComponentType 提供 ADL 的 toJson/fromJson。
// 与 OW_REGISTER_COMPONENT 用法相同，只能二选一（同名重复注册会被拒绝）。
#define OW_REGISTER_COMPONENT_SERIALIZED(component_name, ComponentType)                    \
    static_assert(::std::is_default_constructible_v<ComponentType>,                        \
                  "注册到组件注册表的类型必须可默认构造");                                \
    static_assert(::ow::scene::detail::JsonSerializableComponent<ComponentType>,           \
                  "序列化组件必须提供 toJson(const T&, Json&) 与 fromJson(T&, const Json&)"); \
    namespace {                                                                            \
    ::std::unique_ptr<::ow::scene::Component> ow_scomponent_factory_##component_name() {   \
        return ::std::make_unique<ComponentType>();                                         \
    }                                                                                      \
    ::std::string ow_scomponent_save_##component_name(                                     \
        const ::ow::scene::Component& component) {                                          \
        return ::ow::scene::detail::componentSaveThunk<ComponentType>(component);           \
    }                                                                                      \
    void ow_scomponent_load_##component_name(::ow::scene::Component& component,             \
                                             ::std::string_view text) {                     \
        ::ow::scene::detail::componentLoadThunk<ComponentType>(component, text);            \
    }                                                                                      \
    [[maybe_unused]] const bool ow_scomponent_registration_##component_name =               \
        ::ow::scene::ComponentRegistry::add(                                                \
            #component_name, &ow_scomponent_factory_##component_name,                       \
            ::std::type_index(typeid(ComponentType)),                                       \
            ::ow::scene::ComponentRegistry::Codec{&ow_scomponent_save_##component_name,     \
                                                  &ow_scomponent_load_##component_name});    \
    }
