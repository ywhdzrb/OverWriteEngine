# 插件系统方案

> 状态：已实施（`include/ow/plugin/plugin.hpp`、`src/plugin/registry.cpp`、`tests/test_plugin.cpp`）
> 红线：引擎（include/ow、src/）不含任何游戏逻辑；插件系统本身是引擎设施，插件内容属于插件目录

## 定位与取舍

构建期插件：插件 = 独立 OBJECT 库（普通 C++ 编译单元）+ 一行注册宏 + CMake 链接即安装。无 dlopen、无 `extern "C"`、无版本校验。引擎保持 STATIC。

牺牲"运行期扫描加载"（Mod 生态诉求，见演进方向），换零仪式与构建期错误即插件错误。

## 最简接入（3 步）

1. 源文件写模块并注册：

```cpp
#include <ow/plugin/plugin.hpp>
struct MyModule final : ow::plugin::Module {
    void onUpdate(const ow::plugin::Context&, float) override {}
};
OW_PLUGIN(my_plugin, MyModule);
```

1. CMake 一行：

```cmake
ow_add_plugin(my_plugin SOURCES src/my_plugin.cpp INCLUDE_DIRS src)
```

1. 主程序链接：

```cmake
target_link_libraries(my_game PRIVATE ow_engine my_plugin)
```

不需要 `dlopen`、`extern "C"`、手动注册表或手动 `add_library`。

## 引擎设施

```text
Module      生命周期接口（插件实现）
Context     插件访问引擎服务的上下文（主程序构造，回调传入）
Registry    注册表（静态初始化期登记，运行期实例化；重名诊断）
PluginHost  可选接线助手（createAll + 生命周期编排的标配实现，不强制）
OW_PLUGIN   插件注册宏（插件侧唯一仪式）
```

## 服务访问：Context（写死这一个通道）

插件拿不到 Renderer/Scene/Device 的问题经 **Context 显式注入**解决——不引入全局服务定位器（与对象式本体一致，可测）。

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

- 主程序接线时构造 Context 并填入全部可用对象（标准接线下物理字段也非空）
- 测试/特殊场景允许部分为空，插件使用前自行判空
- Context 生命周期由主程序持有，插件可保存指针但不得在 onStop 之后使用
- 回调签名统一为 `const Context&`：插件无法替换指针（避免污染其他插件）；但指针指向的对象**共享可变**，插件对其内容的修改会影响其他插件（有意取舍）
- 运行中切换场景 = 修改 Context 里的指针；PluginHost 持有 Context 引用，插件下次回调自动看到新值
- Context 没有 AssetManager 字段：资源由主程序加载后经组件/共享数据交给插件，避免插件绕过应用自己的资产管理
- 字段膨胀预警：超过 10 个字段时考虑分组（GfxContext / InputContext 等），当前 7 个，不动

## 生命周期与异常约定

Module 完整签名：

```cpp
class Module {
public:
    virtual ~Module() = default;
    virtual void onStart(const Context& context) {}
    virtual void onUpdate(const Context& context, float delta_seconds) {}
    virtual void onStop(const Context& context) {}
};
```

```text
createAll()     按名称字典序实例化（与静态初始化/链接顺序无关）
onStart(ctx)    顺序调用；抛异常 = 该模块未启动 → 移出运行集合，不调用其 onStop，其余继续
onUpdate(ctx,dt) 每帧；抛异常 → 捕获记录，不中断循环
onStop(ctx)     逆序调用；抛异常 → 捕获记录
```

**onStart / onStop 不是构造/析构的配对语义**：onStart 抛异常时不会收到 onStop。资源在构造函数获取（RAII），onStart 只做"启动后动作"。onStop 期间其他插件已经停止，不得依赖其存活。

### PluginHost 语义（实现约定）

| 场景 | 行为 |
| --- | --- |
| Context 持有 | 引用（主程序持有生命周期，Context 必须晚于 host 析构） |
| start 重复调用 | no-op |
| stop 重复调用 | no-op |
| stop 后 start | 允许，重新 createAll 实例化全部插件 |
| start 前 update | no-op |
| onStart 部分失败 | 不回滚：已成功模块继续运行，失败模块被跳过（不调用其 onStop） |

## 重名诊断

重名注册时拒绝后来者，Registry 记录到拒绝列表；`createAll()` 时统一 `OW_LOG_WARN` 输出（静态初始化期不能安全打日志，故延迟到此时）：

```text
[WARN] 插件重名被拒：dup（保留先注册的同名插件）
```

## 宏约束

`OW_PLUGIN(plugin_name, PluginType)` 的第一个参数必须是**合法 C++ 标识符**——它同时用作注册名字符串与内部符号名，`OW_PLUGIN(hello-plugin, X)` 无法编译。此约束为有意设计（最简实现），文档写死。

- 同一翻译单元不能注册两个同名插件（宏内部符号 `ow_plugin_factory_<name>` 会重定义；同名注册本就该被拒绝）
- 跨 TU 重名由 Registry 拒绝并告警（见"重名诊断"）
- 宏内部符号只用参数拼接，不依赖 `__COUNTER__` / `__LINE__`（避免 factory 与注册变量取到不同展开值）

## 插件间边界

- 插件之间**不承诺初始化顺序**：名称序只保证确定性，不是依赖契约
- 插件之间**不要直接 include 对方头文件或相互调用**：需要协作时经引擎设施或主程序注入的共享数据
- v3 不做依赖声明；越界行为即架构债，评审时拒绝

## 构建接入

插件为 OBJECT 库（STATIC 归档会丢弃"未被引用"翻译单元的静态初始化器，注册会无声丢失）。引擎提供 `ow_add_plugin`，自动处理 OBJECT、`ow_engine` 链接、include、C++20 和警告：

```cmake
ow_add_plugin(ow_plugin_hello
    SOURCES examples/plugins/hello_plugin/hello_plugin.cpp
    INCLUDE_DIRS examples/plugins/hello_plugin)

# 安装插件：
target_link_libraries(ow_first_person PRIVATE ow_plugin_hello)
```

外部项目在 `add_subdirectory(OverWriteEngine ...)` 之后直接调用同一个函数。手工写法见下（等价）：

```cmake
add_library(ow_plugin_hello OBJECT examples/plugins/hello_plugin/hello_plugin.cpp)
target_link_libraries(ow_plugin_hello PUBLIC ow_engine)
target_include_directories(ow_plugin_hello PUBLIC examples/plugins/hello_plugin)
target_compile_options(ow_plugin_hello PRIVATE ${OW_WARNINGS})
```

使用方式（PluginHost 可选；不想用就手动 `Registry::createAll()` 接线）：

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

## 实现注意事项

- **SIOF**：Registry 存储必须是函数内静态（Meyers singleton），禁止 `static inline` 成员——跨 TU 静态初始化期访问安全
- **实例化时机**：createAll 按名称字典序执行构造函数，必须在引擎基础设施（Vulkan、窗口、场景等）就绪之后调用；插件构造函数不得依赖其他插件
- **析构顺序**：onStop 逆序调用后 vector 逆序析构，与 onStop 顺序一致；模块析构时不要访问其他插件
- **重名测试**：两个独立 TU 注册同名插件，链进同一测试可执行，断言恰好一个实例化成功且 WARN 可见

## 验证

- `tests/test_plugin`：注册表（名称序、重名拒绝、registeredNames）、生命周期（顺序/逆序/幂等 start）、onStart 异常不触发 onStop
- `examples/plugins/hello_plugin` 链入测试可执行，验证"链接即安装"链路与 Context 访问
- 内置插件各有测试：`test_physics_plugin`、`test_water_plugin`、`test_physics_extensions`、`test_water_interaction`、`test_physics_ragdoll`、`test_physics_fracture`、`test_physics_vehicle`、`test_physics_buoyancy`、`test_webview`、`test_raytrace`、`test_gpu_sort`、`test_nav_grid`
- `tests/test_render_styles` 验证 render_pbr / render_npr 的像素输出
- ctest 全绿；重名 WARN 与 hello 生命周期日志在测试输出可见

## 演进方向（不排期）

运行期加载（编辑器扫目录/用户 Mod）：引擎 SHARED 化 + dlopen + 稳定入口；`Module`/`Context`/`Registry` 接口原样复用，仅在前端加加载器。

## 落地清单

1. `include/ow/plugin/plugin.hpp`（Context/Module/Registry/PluginHost/OW_PLUGIN）+ `src/plugin/registry.cpp`
2. `examples/plugins/hello_plugin/`
3. `tests/test_plugin.cpp`（含双 TU 重名 fixture）
4. 内置插件目录：`plugins/{physics,physics_joints,physics_sensor,physics_character,physics_ragdoll,physics_fracture,physics_vehicle,physics_buoyancy,webview,raytrace,gpu_sort,nav_grid,spin,water,render_pbr,render_npr}`
5. CMake 安装（OBJECT 库链接到示例）与 ctest 验证
