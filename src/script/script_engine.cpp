// 脚本系统实现：Lua 状态、引擎绑定与错误隔离。

#include "ow/script/script_engine.hpp"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

extern "C" {
#include <lauxlib.h>
#include <lua.h>
}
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
    // Lua 自定义分配器的统计与预算；必须声明在 lua 之前（构造时传入指针）
    struct MemoryAllocator {
        std::size_t budget = 0;  // 0 = 不限制
        std::size_t max_single = 64U << 20U;  // 单次分配上限，0 = 不限制
        std::size_t used = 0;
        std::size_t peak = 0;
        bool failed = false;
    };

    MemoryAllocator memory;
    sol::state lua;
    struct UpdateCallback {
        sol::protected_function function;
        std::uint64_t generation = 0;
    };
    scene::Scene* scene = nullptr;
    const input::Input* input = nullptr;
    const asset::AssetManager* assets = nullptr;
    std::vector<UpdateCallback> update_callbacks;
    std::string last_error;
    std::size_t error_count = 0;
    std::size_t instruction_budget = 1'000'000;
    bool budget_exceeded = false;

    // 热重载：监视文件 mtime；每次重载使用新 generation 标记本次注册的回调
    std::optional<std::filesystem::path> watched_path;
    std::optional<std::filesystem::file_time_type> watched_mtime;
    std::uint64_t watched_generation = 0;
    std::uint64_t next_generation = 1;
    std::uint64_t current_generation = 0;

    Impl() : lua(&sol::default_at_panic, &Impl::luaAllocate, &memory) {
        *static_cast<Impl**>(lua_getextraspace(lua.lua_state())) = this;
    }

    // Lua 分配器：只统计 Lua 堆；超预算返回 nullptr 触发 Lua 的内存错误。
    static void* luaAllocate(void* user, void* pointer, std::size_t old_size,
                             std::size_t new_size) noexcept {
        auto* allocator = static_cast<MemoryAllocator*>(user);
        if (new_size == 0U) {
            if (pointer != nullptr) {
                std::free(pointer);
                allocator->used = allocator->used >= old_size ? allocator->used - old_size : 0U;
            }
            return nullptr;
        }
        const std::size_t previous = pointer != nullptr ? old_size : 0U;
        const std::size_t base =
            allocator->used >= previous ? allocator->used - previous : 0U;
        // 单次分配上限：只拒绝增长，避免单条 C 指令一次吃掉宿主内存
        if (allocator->max_single != 0U && new_size > previous &&
            new_size > allocator->max_single) {
            allocator->failed = true;
            return nullptr;
        }
        // 只拒绝增长；收缩即使当前已超预算也允许，便于 GC/降预算后恢复
        if (allocator->budget != 0U && new_size > previous &&
            (base > allocator->budget || new_size > allocator->budget - base)) {
            allocator->failed = true;
            return nullptr;
        }
        void* result = std::realloc(pointer, new_size);
        if (result == nullptr) {
            allocator->failed = true;
            return nullptr;
        }
        allocator->used = base + new_size;
        allocator->peak = std::max(allocator->peak, allocator->used);
        return result;
    }

    void recordError(const std::string& message) {
        last_error = message;
        ++error_count;
        OW_LOG_ERROR("脚本错误：{}", message);
    }

    static void instructionHook(lua_State* state, lua_Debug*) {
        auto* impl = *static_cast<Impl**>(lua_getextraspace(state));
        if (impl != nullptr) {
            // 粘滞标记：pcall 捕获错误后宿主仍能判定本次执行已超预算；
            // 把 hook count 降为 1，使脚本无法继续跑大段代码。
            impl->budget_exceeded = true;
            lua_sethook(state, instructionHook, LUA_MASKCOUNT, 1);
        }
        luaL_error(state, "脚本指令预算耗尽（疑似死循环）");
    }

    void beginSandbox() {
        budget_exceeded = false;
        memory.failed = false;
        if (instruction_budget == 0) {
            lua_sethook(lua.lua_state(), nullptr, 0, 0);
            return;
        }
        const int count = static_cast<int>(
            std::min<std::size_t>(instruction_budget, static_cast<std::size_t>(INT_MAX)));
        lua_sethook(lua.lua_state(), instructionHook, LUA_MASKCOUNT, count);
    }

    void endSandbox() {
        lua_sethook(lua.lua_state(), nullptr, 0, 0);
    }

    void removeCallbacksForGeneration(std::uint64_t generation) {
        std::erase_if(update_callbacks, [generation](const UpdateCallback& callback) {
            return callback.generation == generation;
        });
    }

    // 以指定 generation 执行文件；重载时据此清理上一次注册的 onUpdate
    bool runFileWithGeneration(const std::string& path, std::uint64_t generation) {
        current_generation = generation;
        beginSandbox();
        sol::protected_function_result result =
            lua.safe_script_file(path, sol::script_pass_on_error);
        const bool exceeded = budget_exceeded;
        const bool memory_failed = memory.failed;
        endSandbox();
        current_generation = 0;
        // 执行失败时丢弃本版注册的回调：半初始化脚本残留的回调会每帧报错。
        // generation 0 属于 runFile/runString 一次性执行，失败时保留既有回调。
        auto discard_generation = [this, generation] {
            if (generation != 0) {
                removeCallbacksForGeneration(generation);
            }
        };
        if (!result.valid()) {
            const sol::error error = result;
            recordError(error.what());
            discard_generation();
            return false;
        }
        if (exceeded) {
            recordError("脚本指令预算耗尽（被脚本捕获）");
            discard_generation();
            return false;
        }
        if (memory_failed) {
            recordError("脚本内存预算耗尽（被脚本捕获）");
            discard_generation();
            return false;
        }
        return true;
    }
};

ScriptEngine::ScriptEngine() : impl_(std::make_unique<Impl>()) {
    // 只开安全标准库：不放 io/os/debug/package，也不放 coroutine
    //（coroutine 会换 lua_State，指令 hook 不继承，可绕过预算）。
    impl_->lua.open_libraries(sol::lib::base, sol::lib::string, sol::lib::math, sol::lib::table);
    // base 库仍带 dofile/loadfile（直接走 C stdio，绕过 io 库），显式禁用。
    impl_->lua["dofile"] = sol::nil;
    impl_->lua["loadfile"] = sol::nil;
    impl_->lua["io"] = sol::nil;
    impl_->lua["os"] = sol::nil;
    impl_->lua["package"] = sol::nil;
    impl_->lua["debug"] = sol::nil;
    impl_->lua["require"] = sol::nil;
    impl_->lua["coroutine"] = sol::nil;
    impl_->lua["print"] = sol::nil;
    impl_->lua["warn"] = sol::nil;
    impl_->lua["collectgarbage"] = sol::nil;
    impl_->lua["load"] = sol::nil;
    sol::table string_library = impl_->lua["string"];
    string_library["dump"] = sol::nil;
    // 禁止脚本注册 __gc：Lua 在 GC 元方法执行期间会关闭 debug hook，
    // 否则终结器里的死循环可绕过指令预算、阻塞 collectgarbage/lua_close。
    // 元表字段用 raw 读取，避免 __index 副作用在检查后再写入 __gc。
    impl_->lua["setmetatable"] = [](sol::this_state ts, sol::table target,
                                    sol::object metatable) -> sol::table {
        lua_State* state = ts;
        target.push();
        const int target_index = lua_gettop(state);
        // 标准 setmetatable 会保护带 __metatable 的元表
        if (lua_getmetatable(state, target_index)) {
            lua_pushliteral(state, "__metatable");
            lua_rawget(state, -2);
            const bool protected_metatable = !lua_isnil(state, -1);
            lua_pop(state, 2);
            if (protected_metatable) {
                luaL_error(state, "cannot change a protected metatable");
                return target;
            }
        }
        const sol::type type = metatable.get_type();
        if (type == sol::type::nil || type == sol::type::none) {
            lua_pushnil(state);
            lua_setmetatable(state, target_index);
        } else if (type == sol::type::table) {
            sol::table meta = metatable.as<sol::table>();
            const sol::object finalizer = meta.raw_get<sol::object>("__gc");
            if (finalizer.valid() && finalizer.get_type() != sol::type::nil) {
                luaL_error(state, "沙箱禁止 __gc 终结器");
                return target;
            }
            meta.push();
            lua_setmetatable(state, target_index);
        } else {
            luaL_error(state, "bad argument #2 to 'setmetatable' (nil or table expected)");
            return target;
        }
        lua_pop(state, 1);  // target
        return target;
    };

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
        Impl::UpdateCallback entry;
        entry.function = std::move(callback);
        entry.generation = self->current_generation;
        self->update_callbacks.push_back(std::move(entry));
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
    impl_->beginSandbox();
    sol::protected_function_result result = impl_->lua.safe_script(
        std::string(code), sol::script_pass_on_error, std::string(chunk_name));
    const bool exceeded = impl_->budget_exceeded;
    const bool memory_failed = impl_->memory.failed;
    impl_->endSandbox();
    if (!result.valid()) {
        const sol::error error = result;
        impl_->recordError(error.what());
        return false;
    }
    if (exceeded) {
        impl_->recordError("脚本指令预算耗尽（被脚本捕获）");
        return false;
    }
    if (memory_failed) {
        impl_->recordError("脚本内存预算耗尽（被脚本捕获）");
        return false;
    }
    return true;
}

bool ScriptEngine::runFile(std::string_view path) {
    return impl_->runFileWithGeneration(std::string(path), 0);
}

bool ScriptEngine::runWatchedFile(std::string_view path) {
    const std::string file_path(path);
    std::error_code error;
    const auto mtime = std::filesystem::last_write_time(file_path, error);
    if (impl_->watched_generation != 0) {
        impl_->removeCallbacksForGeneration(impl_->watched_generation);
    }
    const std::uint64_t generation = impl_->next_generation++;
    impl_->watched_generation = generation;
    impl_->watched_path = std::filesystem::path(file_path);
    if (error) {
        impl_->watched_mtime.reset();
    } else {
        impl_->watched_mtime = mtime;
    }
    return impl_->runFileWithGeneration(file_path, generation);
}

bool ScriptEngine::pollHotReload() {
    if (!impl_->watched_path.has_value()) {
        return false;
    }
    std::error_code error;
    const auto mtime = std::filesystem::last_write_time(*impl_->watched_path, error);
    if (error) {
        return false;
    }
    if (impl_->watched_mtime.has_value() && *impl_->watched_mtime == mtime) {
        return false;
    }
    impl_->watched_mtime = mtime;
    // 先移除上一版注册的回调；执行失败时该脚本不保留回调
    if (impl_->watched_generation != 0) {
        impl_->removeCallbacksForGeneration(impl_->watched_generation);
    }
    const std::uint64_t generation = impl_->next_generation++;
    impl_->watched_generation = generation;
    return impl_->runFileWithGeneration(impl_->watched_path->string(), generation);
}

void ScriptEngine::stopWatching() {
    if (impl_->watched_generation != 0) {
        impl_->removeCallbacksForGeneration(impl_->watched_generation);
    }
    impl_->watched_path.reset();
    impl_->watched_mtime.reset();
    impl_->watched_generation = 0;
}

bool ScriptEngine::isWatchingFile() const noexcept {
    return impl_->watched_path.has_value();
}

void ScriptEngine::update(float delta_seconds) {
    // 先检查脚本文件变更：重载后的回调在本帧即可参与
    if (impl_->watched_path.has_value()) {
        (void)pollHotReload();
    }
    if (impl_->update_callbacks.empty()) {
        return;
    }
    // 快照：回调里可以继续注册 onUpdate，新回调下一帧生效
    const std::vector<Impl::UpdateCallback> snapshot = impl_->update_callbacks;
    impl_->update_callbacks.clear();
    bool frame_memory_failed = false;
    for (const Impl::UpdateCallback& callback : snapshot) {
        impl_->beginSandbox();
        sol::protected_function_result result = callback.function(delta_seconds);
        const bool exceeded = impl_->budget_exceeded;
        const bool memory_failed = impl_->memory.failed;
        frame_memory_failed = frame_memory_failed || memory_failed;
        impl_->endSandbox();
        if (!result.valid()) {
            const sol::error error = result;
            impl_->recordError(error.what());
            continue;  // 失败回调不再保留，避免每帧刷屏
        }
        if (exceeded) {
            impl_->recordError("脚本指令预算耗尽（被脚本捕获）");
            continue;
        }
        if (memory_failed) {
            impl_->recordError("脚本内存预算耗尽（被脚本捕获）");
            continue;
        }
        impl_->update_callbacks.push_back(callback);
    }
    // 整帧语义：任一回调发生 OOM 都保留标记（下一次执行前复位）
    impl_->memory.failed = frame_memory_failed;
}

void ScriptEngine::setInstructionBudget(std::size_t instructions) noexcept {
    impl_->instruction_budget = instructions;
}

std::size_t ScriptEngine::instructionBudget() const noexcept {
    return impl_->instruction_budget;
}

void ScriptEngine::setMemoryBudget(std::size_t bytes) noexcept {
    impl_->memory.budget = bytes;
    impl_->memory.failed = false;
}

std::size_t ScriptEngine::memoryBudget() const noexcept {
    return impl_->memory.budget;
}

void ScriptEngine::setMaxAllocationSize(std::size_t bytes) noexcept {
    impl_->memory.max_single = bytes;
    impl_->memory.failed = false;
}

std::size_t ScriptEngine::maxAllocationSize() const noexcept {
    return impl_->memory.max_single;
}

std::size_t ScriptEngine::memoryUsage() const noexcept {
    return impl_->memory.used;
}

std::size_t ScriptEngine::memoryPeak() const noexcept {
    return impl_->memory.peak;
}

bool ScriptEngine::memoryBudgetExceeded() const noexcept {
    return impl_->memory.failed;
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
