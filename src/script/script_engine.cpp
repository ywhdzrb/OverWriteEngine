// 脚本系统实现：Lua 状态、引擎绑定与错误隔离。

#include "ow/script/script_engine.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <glm/gtc/quaternion.hpp>
#include <sol/sol.hpp>

#include "ow/asset/asset_manager.hpp"
#include "ow/gfx/material.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/gfx/mesh_component.hpp"
#include "ow/input.hpp"
#include "ow/log.hpp"
#include "ow/scene/scene.hpp"

namespace ow::script {
namespace {

std::uint64_t packHandle(life::Handle<scene::Entity> handle) noexcept {
    return (static_cast<std::uint64_t>(handle.generation) << 32U) | handle.index;
}

life::Handle<scene::Entity> unpackHandle(std::uint64_t value) noexcept {
    return {static_cast<std::uint32_t>(value & 0xFFFFFFFFULL),
            static_cast<std::uint32_t>(value >> 32U)};
}

std::string lowerCopy(std::string_view text) {
    std::string result(text);
    std::transform(result.begin(), result.end(), result.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return result;
}

// 字符串键名 → 引擎键码：支持 "w"、"space"、"left_shift"、"f1" 等写法
std::optional<input::Key> keyFromName(std::string_view name) {
    const std::string lower = lowerCopy(name);
    if (lower.size() == 1) {
        const char c = lower[0];
        if (c >= 'a' && c <= 'z') {
            return static_cast<input::Key>(static_cast<int>(input::Key::A) + (c - 'a'));
        }
        if (c >= '0' && c <= '9') {
            return static_cast<input::Key>(static_cast<int>(input::Key::Num0) + (c - '0'));
        }
    }

    static const std::pair<std::string_view, input::Key> keys[] = {
        {"space", input::Key::Space},
        {"escape", input::Key::Escape},
        {"esc", input::Key::Escape},
        {"enter", input::Key::Enter},
        {"return", input::Key::Enter},
        {"tab", input::Key::Tab},
        {"backspace", input::Key::Backspace},
        {"insert", input::Key::Insert},
        {"delete", input::Key::Delete},
        {"home", input::Key::Home},
        {"end", input::Key::End},
        {"pageup", input::Key::PageUp},
        {"pagedown", input::Key::PageDown},
        {"up", input::Key::Up},
        {"down", input::Key::Down},
        {"left", input::Key::Left},
        {"right", input::Key::Right},
        {"shift", input::Key::LeftShift},
        {"left_shift", input::Key::LeftShift},
        {"right_shift", input::Key::RightShift},
        {"ctrl", input::Key::LeftCtrl},
        {"left_ctrl", input::Key::LeftCtrl},
        {"right_ctrl", input::Key::RightCtrl},
        {"alt", input::Key::LeftAlt},
        {"left_alt", input::Key::LeftAlt},
        {"right_alt", input::Key::RightAlt},
        {"super", input::Key::LeftSuper},
        {"left_super", input::Key::LeftSuper},
        {"right_super", input::Key::RightSuper},
        {"f1", input::Key::F1},
        {"f2", input::Key::F2},
        {"f3", input::Key::F3},
        {"f4", input::Key::F4},
        {"f5", input::Key::F5},
        {"f6", input::Key::F6},
        {"f7", input::Key::F7},
        {"f8", input::Key::F8},
        {"f9", input::Key::F9},
        {"f10", input::Key::F10},
        {"f11", input::Key::F11},
        {"f12", input::Key::F12},
    };
    for (const auto& [key_name, key] : keys) {
        if (key_name == lower) {
            return key;
        }
    }
    return std::nullopt;
}

} // namespace

struct ScriptEngine::Impl {
    sol::state lua;
    scene::Scene* scene = nullptr;
    const input::Input* input = nullptr;
    const asset::AssetManager* assets = nullptr;
    std::vector<sol::protected_function> update_callbacks;
    std::string last_error;
    std::size_t error_count = 0;

    void recordError(const std::string& message) {
        last_error = message;
        ++error_count;
        OW_LOG_ERROR("脚本错误：{}", message);
    }
};

ScriptEngine::ScriptEngine() : impl_(std::make_unique<Impl>()) {
    // 只开常用标准库：不放 io（脚本不应任意读写文件），不开 debug
    impl_->lua.open_libraries(sol::lib::base, sol::lib::string, sol::lib::math, sol::lib::table,
                              sol::lib::os, sol::lib::coroutine);

    sol::table ow = impl_->lua.create_named_table("ow");

    // 日志：ow.log.info/warn/error(msg)
    sol::table log = impl_->lua.create_table();
    log.set_function("info", [](const std::string& message) { OW_LOG_INFO("{}", message); });
    log.set_function("warn", [](const std::string& message) { OW_LOG_WARN("{}", message); });
    log.set_function("error", [](const std::string& message) { OW_LOG_ERROR("{}", message); });
    ow["log"] = log;

    // 更新回调：ow.onUpdate(function(dt) ... end)
    Impl* self = impl_.get();
    ow.set_function("onUpdate", [self](sol::protected_function callback) {
        self->update_callbacks.push_back(std::move(callback));
    });

    const std::string lua_version = impl_->lua["_VERSION"];
    OW_LOG_INFO("脚本引擎就绪：{}", lua_version);
}

ScriptEngine::~ScriptEngine() = default;

void ScriptEngine::bindScene(scene::Scene& scene) {
    impl_->scene = &scene;
    Impl* self = impl_.get();

    sol::table ow = impl_->lua["ow"];
    sol::table scene_table = impl_->lua.create_table();

    scene_table.set_function("create", [self]() -> std::uint64_t {
        if (self->scene == nullptr) {
            return 0;
        }
        return packHandle(self->scene->createEntity());
    });
    scene_table.set_function("destroy", [self](std::uint64_t handle) {
        if (self->scene != nullptr) {
            self->scene->destroyEntity(unpackHandle(handle));
        }
    });
    scene_table.set_function("count", [self]() -> std::size_t {
        return self->scene != nullptr ? self->scene->entityCount() : 0;
    });
    scene_table.set_function("all", [self]() {
        std::vector<std::uint64_t> handles;
        if (self->scene != nullptr) {
            handles.reserve(self->scene->entityCount());
            self->scene->forEachEntity(
                [&](life::Handle<scene::Entity> handle, scene::Entity&) {
                    handles.push_back(packHandle(handle));
                });
        }
        return handles;
    });
    scene_table.set_function("exists", [self](std::uint64_t handle) -> bool {
        return self->scene != nullptr &&
               self->scene->getEntity(unpackHandle(handle)) != nullptr;
    });

    const auto withEntity = [self](std::uint64_t handle) -> scene::Entity* {
        return self->scene != nullptr ? self->scene->getEntity(unpackHandle(handle)) : nullptr;
    };

    scene_table.set_function("set_position", [withEntity](std::uint64_t handle, float x, float y,
                                                          float z) {
        if (scene::Entity* entity = withEntity(handle); entity != nullptr) {
            entity->transform().position_ = {x, y, z};
        }
    });
    scene_table.set_function("get_position", [withEntity](std::uint64_t handle) {
        if (scene::Entity* entity = withEntity(handle); entity != nullptr) {
            const glm::vec3& position = entity->transform().position_;
            return std::make_tuple(position.x, position.y, position.z);
        }
        return std::make_tuple(0.0f, 0.0f, 0.0f);
    });
    scene_table.set_function("set_scale", [withEntity](std::uint64_t handle, float x, float y,
                                                       float z) {
        if (scene::Entity* entity = withEntity(handle); entity != nullptr) {
            entity->transform().scale_ = {x, y, z};
        }
    });
    // 欧拉角（度，XYZ 顺序）；glm::quat(vec3) 的构造顺序即 XYZ
    scene_table.set_function("set_euler", [withEntity](std::uint64_t handle, float x_degrees,
                                                       float y_degrees, float z_degrees) {
        if (scene::Entity* entity = withEntity(handle); entity != nullptr) {
            entity->transform().rotation_ =
                glm::quat(glm::radians(glm::vec3(x_degrees, y_degrees, z_degrees)));
        }
    });
    scene_table.set_function("add_yaw", [withEntity](std::uint64_t handle, float degrees) {
        if (scene::Entity* entity = withEntity(handle); entity != nullptr) {
            entity->transform().rotation_ =
                glm::angleAxis(glm::radians(degrees), glm::vec3(0.0f, 1.0f, 0.0f)) *
                entity->transform().rotation_;
        }
    });
    scene_table.set_function("set_visible", [withEntity](std::uint64_t handle, bool visible) {
        if (scene::Entity* entity = withEntity(handle); entity != nullptr) {
            entity->setVisible(visible);
        }
    });

    // 网格/材质按资产名挂接（需先 bindAssets）
    scene_table.set_function("set_mesh", [self, withEntity](std::uint64_t handle,
                                                            const std::string& mesh_name,
                                                            sol::optional<std::string> material) {
        scene::Entity* entity = withEntity(handle);
        if (entity == nullptr || self->assets == nullptr) {
            return false;
        }
        auto mesh = self->assets->find<gfx::Mesh>(mesh_name);
        if (mesh == nullptr) {
            self->recordError(std::format("网格资产不存在：{}", mesh_name));
            return false;
        }
        auto& component = entity->add<gfx::MeshComponent>();
        component.mesh_ = std::move(mesh);
        component.asset_name_ = mesh_name;
        if (material.has_value()) {
            auto material_asset = self->assets->find<gfx::Material>(material.value());
            if (material_asset == nullptr) {
                self->recordError(std::format("材质资产不存在：{}", material.value()));
            } else {
                component.material_ = std::move(material_asset);
                component.material_name_ = material.value();
            }
        }
        return true;
    });

    ow["scene"] = scene_table;

    sol::table input_table = impl_->lua.create_table();
    input_table.set_function("down", [self](const std::string& name) -> bool {
        if (self->input == nullptr) {
            return false;
        }
        const auto key = keyFromName(name);
        return key.has_value() && self->input->keyDown(*key);
    });
    input_table.set_function("pressed", [self](const std::string& name) -> bool {
        if (self->input == nullptr) {
            return false;
        }
        const auto key = keyFromName(name);
        return key.has_value() && self->input->keyPressed(*key);
    });
    ow["input"] = input_table;
}

void ScriptEngine::bindInput(const input::Input& input) {
    impl_->input = &input;
}

void ScriptEngine::bindAssets(const asset::AssetManager& assets) {
    impl_->assets = &assets;
}

bool ScriptEngine::runString(std::string_view code, std::string_view chunk_name) {
    sol::protected_function_result result = impl_->lua.safe_script(
        std::string(code), sol::script_pass_on_error, std::string(chunk_name));
    if (!result.valid()) {
        const sol::error error = result;
        impl_->recordError(error.what());
        return false;
    }
    return true;
}

bool ScriptEngine::runFile(std::string_view path) {
    sol::protected_function_result result =
        impl_->lua.safe_script_file(std::string(path), sol::script_pass_on_error);
    if (!result.valid()) {
        const sol::error error = result;
        impl_->recordError(error.what());
        return false;
    }
    return true;
}

void ScriptEngine::update(float delta_seconds) {
    if (impl_->update_callbacks.empty()) {
        return;
    }
    // 快照：回调里可以继续注册 onUpdate，新回调下一帧生效
    const std::vector<sol::protected_function> snapshot = impl_->update_callbacks;
    impl_->update_callbacks.clear();
    for (const sol::protected_function& callback : snapshot) {
        sol::protected_function_result result = callback(delta_seconds);
        if (!result.valid()) {
            const sol::error error = result;
            impl_->recordError(error.what());
            continue;  // 失败回调不再保留，避免每帧刷屏
        }
        impl_->update_callbacks.push_back(callback);
    }
}

std::size_t ScriptEngine::updateCallbackCount() const noexcept {
    return impl_->update_callbacks.size();
}

std::size_t ScriptEngine::errorCount() const noexcept {
    return impl_->error_count;
}

const std::string& ScriptEngine::lastError() const noexcept {
    return impl_->last_error;
}

void ScriptEngine::setNumber(std::string_view name, double value) {
    impl_->lua[std::string(name)] = value;
}

void ScriptEngine::setString(std::string_view name, std::string_view value) {
    impl_->lua[std::string(name)] = std::string(value);
}

void ScriptEngine::setEntityHandle(std::string_view name, life::Handle<scene::Entity> handle) {
    impl_->lua[std::string(name)] = packHandle(handle);
}

bool ScriptEngine::getNumber(std::string_view name, double& out) const {
    sol::object value = impl_->lua[std::string(name)];
    if (!value.valid() || value.get_type() != sol::type::number) {
        return false;
    }
    out = value.as<double>();
    return true;
}

sol::state& ScriptEngine::state() noexcept {
    return impl_->lua;
}

} // namespace ow::script
