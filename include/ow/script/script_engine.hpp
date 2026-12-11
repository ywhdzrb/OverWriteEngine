// 脚本系统：嵌入式 Lua（sol2）与引擎设施的绑定。
// 能力：
//   - 运行脚本文件/字符串；脚本注册 onUpdate 回调，由主循环驱动
//   - 监视脚本文件 mtime，变更后自动重载（重载移除该脚本旧回调）
//   - ow.scene：实体增删、Transform 读写、网格/材质挂接（资产按名解析）
//   - ow.input：按键状态查询（字符串键名）
//   - ow.log：分级日志
// 设计约束：
//   - 引擎不含玩法：脚本只拿到通用设施，具体行为写在脚本/示例里
//   - 错误隔离：脚本语法/运行错误只记录日志并返回 false，不向宿主抛异常；
//     onUpdate 回调失败后自动移除，避免每帧刷屏
//   - 生命周期：脚本创建的实体归场景所有；ScriptEngine 必须晚于场景/输入/资产销毁
// 线程安全：无。主线程使用。

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "ow/scene/scene.hpp"

namespace sol {
class state;
} // namespace sol

namespace ow::asset {
class AssetManager;
}

namespace ow::input {
class Input;
}

namespace ow::scene {
class Scene;
}

namespace ow::script {

class ScriptEngine {
public:
    ScriptEngine();
    ~ScriptEngine();
    ScriptEngine(const ScriptEngine&) = delete;
    ScriptEngine& operator=(const ScriptEngine&) = delete;
    ScriptEngine(ScriptEngine&&) = delete;
    ScriptEngine& operator=(ScriptEngine&&) = delete;

    // 绑定设施（可重复调用，指向对象必须比本引擎活得久）
    void bindScene(scene::Scene& scene);
    void bindInput(const input::Input& input);
    // 绑定资产表后，脚本可用 ow.scene.set_mesh(handle, "mesh_asset", "material_asset")
    void bindAssets(const asset::AssetManager& assets);

    // 执行脚本；失败返回 false，错误信息见 lastError()
    bool runString(std::string_view code, std::string_view chunk_name = "chunk");
    bool runFile(std::string_view path);

    // 运行并监视脚本文件：update() 自动轮询 mtime，变化后重新执行。
    // 重载前移除该脚本上一版注册的 onUpdate；执行失败时同样不保留旧回调。
    bool runWatchedFile(std::string_view path);
    // 手动检查一次；返回 true = 文件变化且重载成功，无变化/失败返回 false
    bool pollHotReload();
    // 停止监视并移除该脚本注册的回调
    void stopWatching();
    [[nodiscard]] bool isWatchingFile() const noexcept;

    // 驱动脚本 onUpdate 回调（每帧调用）
    void update(float delta_seconds);

    // 单次 Lua 执行（runString/runFile/每个 onUpdate 回调）的指令预算；
    // 0 = 不限制。默认 100 万条，超限以 Lua 错误中止（死循环防护）。
    void setInstructionBudget(std::size_t instructions) noexcept;
    [[nodiscard]] std::size_t instructionBudget() const noexcept;

    // Lua 堆内存预算（字节）；0 = 不限制（默认）。超限时分配失败，脚本以内存
    // 错误中止，不会拖垮宿主。统计只覆盖 Lua 状态，不含宿主侧 C++ 容器。
    void setMemoryBudget(std::size_t bytes) noexcept;
    [[nodiscard]] std::size_t memoryBudget() const noexcept;
    // 单次分配上限（字节）；0 = 不限制。默认 64MiB，防止 string.rep 等单次
    // 大分配拖垮宿主；只拒绝增长的分配，收缩始终允许。
    void setMaxAllocationSize(std::size_t bytes) noexcept;
    [[nodiscard]] std::size_t maxAllocationSize() const noexcept;
    [[nodiscard]] std::size_t memoryUsage() const noexcept;
    [[nodiscard]] std::size_t memoryPeak() const noexcept;
    // 最近一次 runString/runFile/onUpdate 是否发生过分配失败
    // （每次执行前复位；update 为整帧任一回调发生过失败）
    [[nodiscard]] bool memoryBudgetExceeded() const noexcept;

    [[nodiscard]] std::size_t updateCallbackCount() const noexcept;
    [[nodiscard]] std::size_t errorCount() const noexcept;
    [[nodiscard]] const std::string& lastError() const noexcept;

    // 与脚本共享全局变量（示例：把主程序创建的实体句柄交给脚本）
    void setNumber(std::string_view name, double value);
    void setString(std::string_view name, std::string_view value);
    // 把实体句柄以整数写入 Lua 全局变量（供 ow.scene.* 使用）
    void setEntityHandle(std::string_view name, life::Handle<scene::Entity> handle);
    [[nodiscard]] bool getNumber(std::string_view name, double& out) const;

    // 高级逃生口：直接操作 Lua 状态（自定义绑定）
    [[nodiscard]] sol::state& state() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace ow::script
