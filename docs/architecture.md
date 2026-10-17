# 架构总览

> 2026-10-17 · 与当前代码同步。规划类文档见 [api_selection](api_selection.md)、[plugin_system](plugin_system.md)。

## 分层

```text
examples/           示例游戏（沙箱、第一人称场景）——全部玩法逻辑在此
plugins/            内置功能插件（物理 / 旋转 / 水体）——玩法与扩展
─────────────────────────────────────────────
include/ow/ + src/  引擎本体（不含任何游戏逻辑）
    plugin/         插件注册表与生命周期编排
    scene/          实体-组件模型与场景容器
    rhi/            渲染硬件接口（后端无关）
    gfx/            窗口 / 摄像机 / 网格 / 渲染器 / 网格组件 / 平台层
    input/          键盘鼠标事件状态机
    life/           句柄化对象池与子系统编排
    log/            分级日志
    asset/          命名资产表（头文件）
```

依赖方向自上而下：示例与插件依赖引擎；引擎内部 `gfx` 依赖 `rhi`/`scene`/`life`，`rhi` 不反向依赖 `gfx`（公共头零图形 API 类型）。

## 模块要点

### 日志 `ow::log`

- 6 级过滤（Trace..Fatal，默认 Info），过滤发生在格式化之前
- `OW_LOG_*` 宏携带 `std::source_location`，格式串经 `std::format_string` 编译期检查
- 控制台 Warn+ 走 stderr、TTY 下级别标签着色；可选文件输出（追加、逐条 flush）

### 生命周期 `ow::life`

- `Pool<T>`：句柄化对象池
  - 句柄 = `index + generation`，槽位复用后代数递增，旧句柄自动失效
  - `destroy()` 立即逻辑死亡（get 为 null），`collect()` 在安全点批量回收
  - 槽位经 `unique_ptr` 间接存储：**存活对象的指针不因后续扩容失效**
  - 可选 `onStart()`/`onStop()` 成员钩子（concept 编译期检测）
- `SystemManager`：编译期类型的子系统编排（顺序启动、逆序关闭、启动失败回滚）

### 场景 `ow::scene`

- `Entity` = 内置 `Transform` + 类型擦除组件容器（每类型至多一个组件）
- `Scene` = `life::Pool<Entity>`，句柄/回收语义完全继承
- `ComponentRegistry`：组件类型按名字注册（`OW_REGISTER_COMPONENT`），供命名创建；
  注册类型必须默认可构造
- 性能演进：组件目前为哈希容器存储；大规模时演进为按类型分池（SoA）

### RHI `ow::rhi`

- 公共接口：`Device`（帧管理、资源工厂、命令入口）、`Buffer`、`Pipeline`、`CommandList`
- 关键边界：
  - 只抽象引擎实际需要的能力（当前无纹理/材质/多 pass）
  - 资源由 `Device` 工厂创建、调用方持有，`Device` 最后销毁
  - 动态缓冲（主机可见持久映射）支撑每帧更新的几何；
    `Mesh::updateGeometry` + 容量缓冲支撑顶点/索引数可变的等值面
  - 视口固定为交换链范围（后端 `beginFrame` 设置）
- Vulkan 后端（`src/rhi/vulkan/`）：动态渲染、in-flight 2 帧槽、MAILBOX 优先、
  交换链自动重建、D32_SFLOAT 深度

### 图形 `ow::gfx`

- `Platform`（SDL 引用计数）、`Window`（仅窗口与事件，surface 归渲染后端）
- `Camera`：位置/朝向/透视参数；绑定窗口后宽高比自动跟随
- `Mesh`：基于 RHI 缓冲；静态上传或动态（顶点/索引每帧可变）
- `Renderer`：顶点色管线遍历场景实体绘制（push constant = viewProj + model，128B）
- `MeshComponent`：实体对共享网格的引用

### 输入 `ow::input`

- 纯事件状态机：`beginFrame()` 开帧，`processEvent(WindowEvent)` 喂事件，查询按键/鼠标
- 不依赖窗口与 GPU，全部语义可在测试中伪造事件序列验证

### 插件 `ow::plugin`

- 构建期插件：插件 = OBJECT 库 + `OW_PLUGIN` 宏 + CMake 链接即安装
- `Module`：`onStart` / `onUpdate` / `onStop`；`onStart` 失败不回滚已成功模块，
  且失败模块不接收 `onStop`（资源请放构造函数）
- `Context`：以 const 引用注入引擎设施（scene/camera/window/device/renderer/input），
  测试可为空指针；指针指向的对象共享可变
- 插件之间不承诺初始化顺序、不互相 include（约定见 [plugin_system](plugin_system.md)）

## 关键契约（改代码前必读）

1. **绕序契约（三处绑定）**：`Camera::projectionMatrix` 做 Y 翻转（GLM 是 GL 约定、
   Vulkan NDC Y 向下）+ 顶点按"从面外看 CCW"排列 + 管线 `frontFace=CCW` 背面剔除。
   改任意一处必须同步另外两处，否则表现为"看到内壁/面消失"。
2. **Pool 指针稳定**：`get()`/`forEach` 返回的指针在对象存活期间永远有效；
   槽位必须经 `unique_ptr` 间接存储。
3. **组件注册约束**：`OW_REGISTER_COMPONENT` 的类型必须默认可构造（命名创建无法传参）。
4. **插件边界**：插件不互相依赖；跨插件协作走引擎设施或主程序注入的共享数据。
5. **单线程**：所有子系统限主线程；尚无任务系统与线程归属规则。

## 一帧数据流（first_person 示例）

```text
输入采集（Window 事件 → Input 状态机）
    ↓
插件更新：PluginHost::update(dt)（物理 Jolt 步进 / 旋转）
    ↓
游戏逻辑：相机控制、鼠标相对模式
    ↓
渲染：device->beginFrame()          （acquire、清屏、深度、动态渲染开始）
      renderer.render(命令列表, 场景, 相机)（遍历实体 → 绑定 → 推送常量 → draw）
      device->endFrame()            （提交、呈现）
```

## 演进方向（未排期）

- 渲染：纹理 / 材质 / 光照 / 透明混合 / 后处理；第二图形后端（RHI 已验证可扩展点）
- 场景：组件序列化元数据、层级、空间索引；编辑器
- 脚本（备选 Lua + sol2）与反射绑定
- 任务系统与渲染命令的并行录制
