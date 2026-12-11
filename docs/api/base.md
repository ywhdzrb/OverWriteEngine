# 基础模块

[API 索引](README.md) · 下一篇：[RHI](rhi.md)

日志、对象池、任务调度、输入。这些是其他模块的地基，不依赖渲染也能单独用。

## 日志

头文件：`ow/log.hpp`

```cpp
ow::log::setLevel(ow::log::Level::Debug);
ow::log::setLogFile("run.log");       // 追加模式，失败返回 false
OW_LOG_INFO("窗口尺寸 {}x{}", width, height);
```

| 接口 | 说明 |
| --- | --- |
| `Level` | `Trace / Debug / Info / Warn / Error / Fatal`，默认阈值 `Info` |
| `setLevel(Level)` | 运行期可改，线程安全 |
| `setConsoleEnabled(bool)` | 关闭后只写文件 |
| `setLogFile(std::string_view)` | 切换日志文件，返回是否成功；失败不改变现有输出 |
| `levelName(Level)` | `"TRACE"` 等大写名字 |
| `OW_LOG_{TRACE,DEBUG,INFO,WARN,ERROR,FATAL}(fmt, ...)` | 在调用点捕获文件和行号，格式串编译期检查 |

低于阈值的日志不会格式化，因此调试日志可以放心写在热路径。宏参数的顶层逗号会被拆参，`std::pair{1, 2}` 这类实参需要再套一层括号。

## 生命周期

头文件：`ow/life.hpp`

### Handle 与 Pool

`life::Handle<T>` 是 `{index, generation}` 两个 `uint32`，默认值永远无效。句柄不拥有对象，对象由 `Pool` 管。

```cpp
ow::life::Pool<MyObject> pool;
auto handle = pool.create(args...);   // 构造并调用 onStart（如果有）
MyObject* obj = pool.get(handle);     // 失效/越界返回 nullptr
pool.destroy(handle);                 // 立即失效，但内存留到 collect
pool.collect();                       // 安全点回收：onStop → 析构 → 槽位归还
```

| 接口 | 说明 |
| --- | --- |
| `create(...)` | 返回句柄；`onStart` 抛异常时创建完全回滚并重抛 |
| `destroy(Handle)` | 幂等；只标记，不析构 |
| `collect()` | 回收全部已标记对象；`onStop` 异常被吞掉 |
| `clear()` | 全部销毁并立即回收 |
| `get(Handle)` | 返回指针；对象存活期间地址稳定（槽位间接存储） |
| `forEach(fn)` | 遍历存活对象，回调内可以安全 `create/destroy` |
| `aliveCount()` | 逻辑存活数（不含待回收） |

`onStart` / `onStop` 是编译期检测的可选成员，不需要继承基类。回收时槽位按 LIFO 复用，代数递增，旧句柄自动失效。

### SystemManager

按注册顺序启动、逆序关闭，适合窗口/渲染器/物理这类子系统。

```cpp
struct RenderSystem {
    void onStart() { /* 创建渲染资源 */ }
    void onStop() { /* 释放 */ }
};

ow::life::SystemManager systems;
auto& window = systems.add<ow::gfx::Window>("title", 1280, 720);
auto& render = systems.add<RenderSystem>();
systems.start();   // 按注册顺序调 onStart，失败回滚已启动项并重抛
systems.stop();    // 逆序 onStop
```

`add<T>` 在 `start()` 之后调用会抛 `std::logic_error`，重复注册同一类型也是。所有系统实例在管理器存活期间地址稳定。

## 任务

头文件：`ow/task.hpp`

```cpp
ow::TaskScheduler tasks;                         // 默认 hardware_concurrency - 1 个 worker
auto handle = tasks.submit([]{ /* 后台工作 */ });
tasks.wait(handle);                              // 等待期间帮忙执行队列任务
tasks.parallelFor(count, [](size_t begin, size_t end) { /* 分块处理 */ });
```

| 接口 | 说明 |
| --- | --- |
| `TaskScheduler(unsigned thread_count = 0)` | 0 = 留一个核给调用线程 |
| `submit(std::function<void()>)` | 立即返回 `TaskHandle`；空函数视为已完成 |
| `wait(TaskHandle)` | 阻塞直到完成，期间协助执行其他任务 |
| `waitIdle()` | 等待队列清空 |
| `parallelFor(count, fn, grain = 0)` | 分块并行；任一块抛异常，其余块跑完后在调用线程重抛第一个 |
| `threadCount()` / `pendingCount()` | 诊断用 |

任务函数内部不能再调 `wait` / `waitIdle`，会自等死锁。任务之间不保证串行，共享数据自行同步。析构会等全部任务完成再 join。

## 输入

头文件：`ow/input.hpp`

```cpp
input.beginFrame();                  // 每帧最先调用
while (window.pollEvent(event)) {
    input.processEvent(event);
}
if (input.keyPressed(ow::input::Key::W)) { /* ... */ }
```

| 接口 | 说明 |
| --- | --- |
| `beginFrame()` | 清零"本帧按下/释放"和鼠标位移/滚轮；按住状态保留 |
| `processEvent(const gfx::WindowEvent&)` | 消费一条窗口事件 |
| `keyDown/keyPressed/keyReleased(Key)` | 按住 / 本帧刚按下 / 本帧刚释放 |
| `mouseButtonDown/Pressed/Released(MouseButton)` | 鼠标三个按键的同类查询 |
| `mousePosition()` | 逻辑像素坐标 |
| `mouseDelta()` | 本帧累计位移；相对模式下是原始运动量 |
| `wheelDelta()` / `wheelDeltaX()` | 垂直/水平滚轮累计值 |
| `textInput()` | 本帧提交的 UTF-8 文本（`beginFrame` 清空） |
| `textEditing()` | 当前输入法预编辑文本（空串表示结束） |
| `editingStart()` / `editingLength()` | 预编辑光标起点与选中长度（字节偏移） |

`Key` 是物理键位枚举（`A..Z`、`Num0..9`、`Escape/Enter/Tab/Space/方向键/修饰键/F1..F12` 等），与键盘布局无关。鼠标按钮只有 `Left / Middle / Right`。

文本输入需要先 `Window::setTextInputEnabled(true)`：之后 `textEditing()` 是输入法预编辑串，`textInput()` 是本帧提交文本。应用把两者转发到目标控件（例如 WebView 的 `imeCompose`）；候选窗口由系统输入法管理，位置基于引擎窗口而不是页面内控件。
