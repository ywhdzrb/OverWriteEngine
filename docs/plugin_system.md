# 插件系统

插件在构建期链接进程序，不支持运行期扫描加载。插件 = 独立 OBJECT 库（普通 C++ 编译单元）+ 一行注册宏 + CMake 链接，没有 dlopen、`extern "C"` 或版本校验。插件只能通过 `Context` 访问引擎。

## 接入

源文件写模块并注册：

```cpp
#include <ow/plugin/plugin.hpp>
struct MyModule final : ow::plugin::Module {
    void onUpdate(const ow::plugin::Context&, float) override {}
};
OW_PLUGIN(my_plugin, MyModule);
```

CMake 里加插件目标：

```cmake
ow_add_plugin(my_plugin SOURCES src/my_plugin.cpp INCLUDE_DIRS src)
```

主程序链接：

```cmake
target_link_libraries(my_game PRIVATE ow_engine my_plugin)
```

不需要 `dlopen`、`extern "C"`、手动注册表或手动 `add_library`。

## 接口

```text
Module      生命周期接口（插件实现）
Context     插件访问引擎服务的上下文（主程序构造，回调传入）
Registry    注册表（静态初始化期登记，运行期实例化；重名诊断）
PluginHost  可选的接线助手，也可以手动调 Registry
OW_PLUGIN   注册宏
```

## Context

```cpp
struct Context {
    scene::Scene* scene = nullptr;
    gfx::Camera* camera = nullptr;
    gfx::Window* window = nullptr;
    rhi::Device* device = nullptr;
    gfx::Renderer* renderer = nullptr;
    input::Input* input = nullptr;
    physics::World* physics = nullptr;
};
```

- 主程序接线时填入全部可用对象；测试或特殊场景允许部分为空，插件使用前自行判空。
- `Context` 由主程序持有。插件可以保存指针，但不能在 `onStop` 之后使用。
- 回调签名是 `const Context&`，插件改不了指针本身；指针指向的对象是共享的，插件修改内容会影响其他插件。
- 运行中切换场景 = 主程序改 Context 里的指针，插件下次回调看到新值。
- 没有 `AssetManager` 字段：资源由主程序加载后交给插件，免得插件绕开应用自己的资产管理。

## 生命周期

```cpp
class Module {
public:
    virtual ~Module() = default;
    virtual void onStart(const Context& context) {}
    virtual void onUpdate(const Context& context, float delta_seconds) {}
    virtual void onStop(const Context& context) {}
};
```

- `createAll()` 按名称字典序实例化，与静态初始化和链接顺序无关。必须在引擎基础设施（Vulkan、窗口、场景）就绪之后调用。
- `onStart` 按顺序调用；抛异常的模块不启动，也收不到 `onStop`，其他模块继续。
- `onUpdate` 每帧调用；异常被捕获记录，不中断循环。
- `onStop` 逆序调用；异常被捕获记录。

`onStart`/`onStop` 不是构造/析构的配对。`onStart` 抛异常就不会有 `onStop`；资源在构造函数里拿（RAII），`onStart` 只做启动后的动作。`onStop` 执行时其他插件已经停了，不要依赖它们还活着。

### PluginHost

| 场景 | 行为 |
| --- | --- |
| Context 持有 | 引用；Context 必须比 host 活得久 |
| 重复 start / stop | no-op |
| stop 后 start | 重新实例化全部插件 |
| start 前 update | no-op |
| onStart 部分失败 | 已成功的继续运行，失败的跳过，不调用其 onStop |

## 重名

同一名字注册多次时，后来者被拒绝，`createAll()` 时打一条警告：

```text
[WARN] 插件重名被拒：dup（保留先注册的同名插件）
```

## 注册宏

`OW_PLUGIN(plugin_name, PluginType)` 的第一个参数必须是合法 C++ 标识符，它同时用作注册名和内部符号名；`OW_PLUGIN(hello-plugin, X)` 编译不过。

- 同一翻译单元不能注册两个同名插件（内部符号会重定义）。
- 跨翻译单元重名由 Registry 拒绝并告警。

## 插件间边界

- 插件之间不承诺初始化顺序。名称序只保证确定性，不能拿来当依赖。
- 插件之间不要互相 include 头文件或直接调用。要协作就走引擎设施，或用主程序注入的共享数据。

## 构建

插件必须是 OBJECT 库。STATIC 归档会丢弃未被引用的翻译单元，注册会无声丢失。`ow_add_plugin` 自动处理 OBJECT、链接 `ow_engine`、include 目录、C++20 和警告：

```cmake
ow_add_plugin(ow_plugin_hello
    SOURCES examples/plugins/hello_plugin/hello_plugin.cpp
    INCLUDE_DIRS examples/plugins/hello_plugin)

target_link_libraries(ow_first_person PRIVATE ow_plugin_hello)
```

外部项目在 `add_subdirectory(OverWriteEngine ...)` 之后直接调用同一个函数。安装 SDK 后，包配置会自动加载该函数，插件工程不需要引擎源码：

```cmake
find_package(OverWriteEngine 0.1 CONFIG REQUIRED)
ow_add_plugin(my_plugin SOURCES src/plugin.cpp)
target_link_libraries(my_game PRIVATE my_plugin OverWriteEngine::engine)
```

手工写法等价：

```cmake
add_library(ow_plugin_hello OBJECT examples/plugins/hello_plugin/hello_plugin.cpp)
target_link_libraries(ow_plugin_hello PUBLIC ow_engine)
target_include_directories(ow_plugin_hello PUBLIC examples/plugins/hello_plugin)
target_compile_options(ow_plugin_hello PRIVATE ${OW_WARNINGS})
```

运行：

```cpp
ow::plugin::Context context{.scene = &scene, .input = &input};  // 只填用到的字段
ow::plugin::PluginHost host(context);
host.start();
while (running) {
    host.update(delta_seconds);
    // … 其余游戏逻辑 …
}
host.stop();  // 析构时也会尽力 stop
```

## 编写注意

- 插件构造函数不要依赖其他插件，也不要假设 Vulkan、窗口、场景已经就绪，这些在 `onStart` 时才有。
- 模块析构时不要访问其他插件。
