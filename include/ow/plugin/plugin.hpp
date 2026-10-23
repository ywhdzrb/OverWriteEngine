// 插件系统：构建期插件的注册与生命周期编排。
// 定位：插件 = 独立 OBJECT 库 + OW_PLUGIN 注册宏 + 链接即安装（无 dlopen / ABI 契约）。
// 红线：本模块是引擎设施；插件内容（玩法/工具）属于插件目录，不进 include/ow 与 src。
// 契约：
//   - OW_PLUGIN 第一个参数必须是合法 C++ 标识符（同时用作名字字符串与内部符号名）
//   - onStart 与 onStop 不是构造/析构的配对语义：onStart 抛异常时不会调用 onStop；
//     资源请在构造函数获取（RAII），onStart 只做"启动后动作"
//   - 插件之间不承诺初始化顺序（名称序仅保证确定性），不要互相 include 或直接调用
// 线程安全：注册发生在静态初始化期；运行期接口限主线程。

#pragma once

#include <memory>
#include <vector>

namespace ow::gfx {
class Camera;
class Renderer;
class Window;
} // namespace ow::gfx

namespace ow::rhi {
class Device;
} // namespace ow::rhi

namespace ow::scene {
class Scene;
} // namespace ow::scene

namespace ow::input {
class Input;
}

namespace ow::input {
class Input;
}

namespace ow::physics {
class World;
}

namespace ow::plugin {

// 插件访问引擎服务的上下文：主程序接线时构造，回调时传入。
// 标准接线会填满全部字段；测试/特殊场景允许部分为空，插件使用前自行判空。
// 生命周期由主程序持有：插件可保存指针，但不得在 onStop 之后使用。
struct Context {
    scene::Scene* scene = nullptr;
    gfx::Camera* camera = nullptr;
    gfx::Window* window = nullptr;
    rhi::Device* device = nullptr;    // 渲染后端（当前为 Vulkan）
    gfx::Renderer* renderer = nullptr;
    input::Input* input = nullptr;
    // 物理世界（主程序创建；物理类插件使用，其他插件可忽略）
    physics::World* physics = nullptr;
};

// 插件生命周期接口：插件实现它，通过 OW_PLUGIN 注册。
// 回调统一接收 const Context&：插件无法替换 Context 中的指针（避免污染其他插件）；
// 但指针指向的对象是共享可变的——插件对其内容的修改会影响其他插件（有意取舍）。
class Module {
public:
    virtual ~Module() = default;

    // 启动后动作（全部模块实例化后按名称序调用）；抛异常 = 未启动，不会收到 onStop
    virtual void onStart(const Context& /*context*/) {}
    // 每帧逻辑
    virtual void onUpdate(const Context& /*context*/, float /*delta_seconds*/) {}
    // 关闭前动作：逆序调用；此时其他插件可能已停止，不要依赖其存活
    virtual void onStop(const Context& /*context*/) {}
};

// 插件注册表：静态初始化期登记，运行期实例化。
class Registry {
public:
    using Factory = std::unique_ptr<Module> (*)();  // 函数指针：静态初始化期安全

    // 注册（供 OW_PLUGIN 宏调用）。重名时拒绝后来者并记录，createAll 时统一告警。
    // 静态初始化期不能安全打日志，故此处不输出。
    static bool add(const char* name, Factory factory) noexcept;

    // 实例化全部已注册模块（按名称字典序，与链接顺序无关）。
    // 同时输出被拒重名的 WARN 日志。
    [[nodiscard]] static std::vector<std::unique_ptr<Module>> createAll();

    // 全部已注册模块名（字典序；调试/展示用）
    [[nodiscard]] static std::vector<const char*> registeredNames();
};

// 可选的接线助手：Registry::createAll + 生命周期编排的标配实现。
// 语义约定：
//   - Context 以引用持有：主程序可在 start 后继续修改 Context（如切换场景只换指针），
//     插件下次回调即看到新值；Context 必须比 PluginHost 活得久（析构顺序：先 host 后 context）
//   - 幂等：start 重复调用 no-op；stop 重复调用 no-op；stop 后允许再次 start（重新实例化全部插件）
//   - start 之前调用 update 为 no-op
//   - onStart 部分失败不回滚：已成功的模块继续运行，失败的模块被跳过（不调用其 onStop）
// 不强制使用——也可以拿 createAll() 手动接线。
class PluginHost {
public:
    explicit PluginHost(const Context& context);
    ~PluginHost();
    PluginHost(const PluginHost&) = delete;
    PluginHost& operator=(const PluginHost&) = delete;
    PluginHost(PluginHost&&) = delete;
    PluginHost& operator=(PluginHost&&) = delete;

    // 实例化全部插件并 onStart（幂等）
    void start();
    // 每帧调用：驱动全部 onUpdate（异常隔离，不中断循环；start 前为 no-op）
    void update(float delta_seconds);
    // 逆序 onStop 并销毁模块（幂等；析构时自动调用，异常吞掉）
    void stop();

private:
    const Context& context_;  // 主程序持有生命周期
    std::vector<std::unique_ptr<Module>> modules_;
    bool started_ = false;
};

} // namespace ow::plugin

// 插件注册宏：在插件源文件里写一行即完成接入。
// 第一个参数必须是合法 C++ 标识符（同时用作注册名字符串与内部符号名）。
// 同一翻译单元内不允许注册两个同名插件（宏符号会重定义）；跨 TU 重名由 Registry 拒绝。
#define OW_PLUGIN(plugin_name, PluginType)                                                 \
    namespace {                                                                            \
    ::std::unique_ptr<::ow::plugin::Module> ow_plugin_factory_##plugin_name() {            \
        return ::std::make_unique<PluginType>();                                           \
    }                                                                                      \
    [[maybe_unused]] const bool ow_plugin_registration_##plugin_name =                     \
        ::ow::plugin::Registry::add(#plugin_name, &ow_plugin_factory_##plugin_name);       \
    }
