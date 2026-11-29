# 架构总览

> 2026-10-18 · 与当前代码同步。规划类文档见 [api_selection](api_selection.md)、[plugin_system](plugin_system.md)。

## 分层

```text
examples/           示例游戏（沙箱、第一人称场景）——全部玩法逻辑在此
plugins/            内置功能插件（物理 / 旋转 / 水体）——玩法与扩展
─────────────────────────────────────────────────────────────
include/ow/ + src/  引擎本体（不含任何游戏逻辑）
    debug/          调试 UI 叠加层（Dear ImGui，工具层）
    script/         嵌入式 Lua（sol2）与设施绑定
    audio/          音频设备与声音播放（miniaudio）
    plugin/         插件注册表与生命周期编排
    scene/          实体-组件模型、场景容器、JSON 序列化
    physics/        物理世界（Jolt 封装：刚体/约束/查询/角色控制器）
    rhi/            渲染硬件接口（后端无关）
    gfx/            窗口 / 摄像机 / 网格 / 纹理 / 材质 / 渲染器 / 调试 UI 之外的图形设施
    input/          键盘鼠标事件状态机
    life/           句柄化对象池与子系统编排
    log/            分级日志
    asset/          命名资产表（头文件）
```

依赖方向自上而下：示例与插件依赖引擎；引擎内部 `debug`/`script`/`audio` 依赖 `gfx`/`scene`/`rhi`，
`rhi` 不反向依赖 `gfx`（公共头零图形 API 类型）。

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
- `Scene` = `life::Pool<Entity>`，句柄/回收语义完全继承；`clear()` 用于加载场景前清空
- `ComponentRegistry`：组件类型按名字注册（`OW_REGISTER_COMPONENT` / `OW_REGISTER_COMPONENT_SERIALIZED`）
  - 注册项含工厂、`type_index` 与可选 `Codec`（JSON 文本编解码函数指针）
  - 序列化宏用 ADL 检测 `toJson(const T&, Json&)` / `fromJson(T&, const Json&)`
- 组件容器：小 vector + `type_index` 线性查找（典型 1-4 个组件，比哈希容器快约 7 倍）；
  大规模时演进为按类型分池（SoA）

### 场景序列化 `ow::scene`

- 文档结构：`version` + `entities[]`（`visible` / `transform` / `components`）
- 保存：组件未注册或未提供编解码时**显式报错**（不静默丢数据）
- 加载：先 `clear()` 再重建；未知组件、非法 JSON、版本过高均抛 `std::runtime_error`
- 资源引用只存资产名；`gfx::resolveSceneAssets` 在加载后按 `AssetManager` 解析，
  引擎不假设资产命名与存放策略
- 文件接口 `saveSceneFile` / `loadSceneFile`

### 物理 `ow::physics`

- `World`：Jolt Physics 封装（公共头无 Jolt 类型）
  - 固定步长 1/60 内部累加；地面 y=0 无限静态平面可开关
  - 刚体：盒/球/胶囊，动态/静态，初速度/反弹/摩擦/重力；`user_data` 用于插件反查（`findBody`）
  - 约束：距离（绳/链）与铰链（角度限制）；`body_b` 无效时自动创建世界锚点静态体
  - 查询：球/盒重叠、盒形重叠的 user_data 列表、射线
  - `Character`：Jolt CharacterVirtual（斜坡/台阶/跳跃）；内部刚体带 user_data，可被触发区感知
- 单例约束：Jolt 的 Factory/类型注册是全局的，同一进程只允许一个 `World`
- 玩家/插件的物理逻辑在 `plugins/physics*`：World 只提供设施，不含玩法

### RHI `ow::rhi`

- 公共接口：`Device`（帧管理、资源工厂、命令入口）、`Buffer`、`Texture`、`RenderTarget`、`Pipeline`、`CommandList`
- 描述符布局是固定契约：
  - `set 0 binding 0` = 帧级 uniform 缓冲（顶点 + 片段可见）
  - `set 1..6 binding 0` = 组合图像采样器（片段可见），槽位由 `rhi::TextureSlot` 定义：
    albedo / normal / metallic-roughness / environment / irradiance / shadow
- 关键边界：
  - 只抽象引擎实际需要的能力；`PipelineDesc` 按需声明 uniform/texture/blend
  - 资源由 `Device` 工厂创建、调用方持有，`Device` 最后销毁
  - 动态缓冲（主机可见持久映射）支撑每帧更新；uniform 缓冲按帧槽（`frameSlot()`）双缓冲
  - 视口固定为交换链范围（后端 `beginFrame` 设置）
  - pass 模型：`Device::beginSwapchainPass/endSwapchainPass` 管理交换链 pass；
    `CommandList::beginPass/endPass` 管理离屏 pass（附件由调用方创建的 `RenderTarget` 提供，end 后自动转可采样布局）
  - `RenderTargetFormat` 支持 RGBA8/BGRA8/RGBA16F/Depth32；离屏场景颜色应使用
    `Device::swapchainFormat()`（与交换链同格式，管线格式才能匹配）；
    需要 HDR 时把 `Renderer` 与 `PipelineDesc::color_format_` 都设为 `Rgba16Float`
  - 全屏后处理走 `gfx::FullscreenPass`（无顶点输入的全屏三角形 + 片段 shader）
  - `NativeVulkanHandles` 是调试工具逃口（ImGui），业务代码不得依赖
- Vulkan 后端（`src/rhi/vulkan/`）：动态渲染、in-flight 2 帧槽、MAILBOX 优先、
  交换链自动重建、D32_SFLOAT 深度、纹理暂存上传 + mipmap blit、描述符池每纹理一个采样器集、
  MSAA 4x（每个交换链图像一个多重采样颜色附件 + MSAA 深度，endFrame resolve 到交换链）

### 图形 `ow::gfx`

- `Platform`（SDL 引用计数）、`Window`（窗口/事件/原始事件接收器，surface 归渲染后端）
- `Camera`：位置/朝向/透视参数；绑定窗口后宽高比自动跟随
- `Mesh`：位置/法线/UV/顶点色顶点格式；静态上传或动态（顶点/索引每帧可变）；
  内置几何（三角形/立方体/棋盘/平面/球体）与模型导入（OBJ/glTF/GLB/FBX，见下）
- `Texture`：stb_image 解码（sRGB 颜色贴图或线性数据）+ RHI 上传
- `Material`：albedo / 法线 / ORM 贴图槽、基色、透明度、UV 平铺；`ShadingModel` 选择
  Lambert/PBR/Toon；PBR 字段（metallic/roughness/ao）、Toon 字段（色阶数/边缘光）；
  `alpha_cutoff_`（MASK alpha test）、`double_sided_`；`alpha < 1` 走透明 pass
- `Renderer`：三种着色模型 × 不透明单面/双面/透明双面/透明单面共 12 条管线；
  不透明 pass（深度写开、背面剔除）+ 透明 pass（深度写关、距离排序），
  按材质模型自动切换管线；方向光/环境光经帧 uniform（208B，含阴影矩阵与参数），
  材质参数经 128B 推送常量；管线采样数跟随交换链（MSAA 由后端注入，ImGui 的 MSAASamples 同步）
- 阴影：`Renderer::renderShadow` 内部开一个 2048² 深度 pass（depth-only 管线、单采样），
  正交投影覆盖调用方给出的球形范围；场景管线按 PCF 3x3 采样（`shadow_params` 控制开关与 bias）
- 环境 `Environment`：`.hdr` 经 stb_image float 解码为 RGBA32F 等距柱状纹理，
  漫反射 irradiance 用 8x8 余弦加权采样在 CPU 卷积（64x32）；`setEnvironment` 交给 Renderer，
  PBR 着色器按 roughness 选 radiance mip 做环境反射，缺失时用程序化天空/地面
- HDR 场景：`Renderer` 的构造参数 `scene_format` 决定所有场景管线（含天空）的输出格式，
  示例用 RGBA16F 离屏目标，Bloom 链固定 16F，最后合成到 8 位交换链
- 天空：`Renderer::drawSky` 在场景 pass 内绘制全屏三角形，按帧 UBO 的逆视投影还原
  视线方向，输出程序化渐变 + 太阳光晕（HDR 环境只用于 IBL）
- 后处理 `PostProcess`：亮部提取（阈值可配）→ 半分辨率双向高斯模糊 → 合成
  （ACES 近似 + 暗角，Bloom 强度可配），全部用离屏 pass + 全屏三角形；Bloom 目标为单采样
- 批处理 `MeshBatcher`：把静态实例（变换已固定）烘焙进一个 `MeshData`，N 个 draw 合成 1 个；
  法线用逆转置矩阵变换，适合植被/岩石等重复道具
- `MeshComponent`：实体对共享网格/材质的引用 + 资产名（序列化用）

### 模型加载 `ow::gfx`（mesh_loader）

- `loadMeshData(path)` 按扩展名分发：`.obj`（tinyobjloader）/ `.gltf`·`.glb`（cgltf）/ `.fbx`（ufbx），
  输出纯 CPU 的 `MeshData`（顶点 + 索引）；`Mesh::load` 再上传 GPU
- `loadModelParts(path)` 按材质拆分：glTF/GLB 每个 primitive 一个 `SubMeshData`
  （几何 + `ModelMaterial`：base color/金属度/粗糙度/alpha 模式/双面/贴图）
- glTF/GLB：节点世界变换、多 primitive、base color 贴图（buffer_view 或外部 URI → RGBA8）、
  线性混合蒙皮（skin 的 inverseBindMatrices + 节点世界矩阵，静态绑定姿势）；
  MMD 的 `mmd_tools_rigid` 物理辅助网格自动跳过
- FBX：ufbx 统一转右手系 Y-up + 米、三角化、节点几何变换；OBJ：UV 翻转（1-v）
- 缺失法线：面积加权面法线累加后归一化；索引越界/空几何/未知扩展名显式报错
- 约束：骨骼动画不播放（只取绑定姿势）；glTF 法线/ORM 贴图已解析材质字段但未自动接入示例
- 单测：`tests/test_mesh_loading.cpp`（OBJ/GLB/FBX、贴图解码、蒙皮尺寸、节点变换）、
  `tests/test_mesh_batcher.cpp`（合并顶点/索引偏移、变换烘焙、法线归一化）

### 资产 `ow::asset`

- 命名共享资产表（`shared_ptr` + `type_index` 校验），为导入管线、GUID、热重载预留挂点
- 示例把网格/材质登记为命名资产，场景存读与脚本按名查找

### 输入 `ow::input`

- 纯事件状态机：`beginFrame()` 开帧，`processEvent(WindowEvent)` 喂事件，查询按键/鼠标
- 不依赖窗口与 GPU，全部语义可在测试中伪造事件序列验证

### 音频 `ow::audio`

- `AudioEngine`：miniaudio 高层引擎（设备 + 混音器），构造失败抛异常，调用方可降级静音
- `Sound`：加载后可重复播放/停止/循环/调音量；必须早于 `AudioEngine` 销毁
- `playOneShot`：一次性短音效，失败只记警告（不中断游戏）

### 脚本 `ow::script`

- `ScriptEngine`：Lua 5.4 + sol2；开启 base/string/math/table/os/coroutine（不开放 io/debug）
- 绑定：`ow.scene`（实体增删、Transform、网格/材质挂接）、`ow.input`（字符串键名）、
  `ow.log`、`ow.onUpdate(fn)`
- 错误隔离：语法/运行错误记录到 `lastError` 并返回 false；`onUpdate` 回调失败后自动移除
- `setEntityHandle` 把主程序创建的实体交给脚本（句柄打包为 64 位整数）

### 调试 UI `ow::debug`

- `DebugOverlay`：ImGui 上下文 + SDL3/Vulkan 后端（动态渲染）、中文常用字字体
- 通过 `Window::setEventSink` 接收原始事件；`wantsMouse/wantsKeyboard` 供游戏输入让位
- 内置帧统计窗口 + `setPanel` 自定义面板；仅 Vulkan 后端可用

### 插件 `ow::plugin`

- 构建期插件：插件 = OBJECT 库 + `OW_PLUGIN` 宏 + CMake 链接即安装
- `Module`：`onStart` / `onUpdate` / `onStop`；`onStart` 失败不回滚已成功模块，
  且失败模块不接收 `onStop`（资源请放构造函数）
- `Context`：以 const 引用注入引擎设施（scene/camera/window/device/renderer/input/physics），
  测试可为空指针；指针指向的对象共享可变
- 物理插件族共享同一个 `Context.physics`：
  - `physics`：RigidBody 组件 → 刚体（盒/球/胶囊），同步 Transform
  - `physics_joints`：DistanceJoint / HingeJoint 组件 → 约束（参数变化按哈希重建）
  - `physics_sensor`：TriggerBox 组件 → 每帧盒形查询，写 occupied_/overlap_count_
  - `physics_character`：CharacterBody 组件 → CharacterVirtual（脚底位置写回 Transform）
- `water`：Water 组件 → SPH/PBF 粒子流体 + Surface Nets 等值面
  - 首次更新时初始化粒子与动态网格，自动挂 `MeshComponent`（已有网格/材质保留）
  - 邻域网格为扁平数组（无哈希）：物理步 cell=h/2 + 5³ 邻域并预过滤 kernel 半径，
    采样场 cell=h + 3³ 邻域；密度与梯度在一次邻居遍历内完成
  - 等值面每 2 个固定子步重建一次；求解临时缓冲复用（无每步分配）
  - 水与刚体交互（`updateBuoyancy`）：动态刚体快照 → 垂直 PD 浮力（平衡在水面下 0.1m），
    加水平阻尼与入水瞬间附近粒子扰动；水面高度按粒子平均高度估计（抗飞溅），
    力按帧时间折算（避免高帧率下 AddForce 累积过量）
  - 等值面三角形按顶点法线统一绕序（背面剔除正确）；默认水体材质单面透明
  - 模拟坐标即世界坐标：Water 实体保持原点，边界以 `spawn_center_` 为中心
- 渲染风格插件（引擎提供管线，插件提供材质预设与光照基线）：
  - `render_pbr`：metallic/roughness 材质工厂 + 写实光照基线（太阳强度 2.4、低环境光）
  - `render_npr`：Toon 材质工厂（色阶数/边缘光/高光）+ 风格光照基线
- 插件之间不承诺初始化顺序、不互相 include（约定见 [plugin_system](plugin_system.md)）

## 关键契约（改代码前必读）

1. **绕序契约（三处绑定）**：`Camera::projectionMatrix` 做 Y 翻转（GLM 是 GL 约定、
   Vulkan NDC Y 向下）+ 顶点按"从面外看 CCW"排列 + 管线 `frontFace=CCW` 背面剔除。
   改任意一处必须同步另外两处，否则表现为"看到内壁/面消失"。
2. **Pool 指针稳定**：`get()`/`forEach` 返回的指针在对象存活期间永远有效；
   槽位必须经 `unique_ptr` 间接存储。
3. **组件注册约束**：注册类型必须默认可构造；序列化组件必须提供 ADL 的 toJson/fromJson。
4. **插件边界**：插件不互相依赖；跨插件协作走引擎设施或主程序注入的共享数据。
5. **单线程**：所有子系统限主线程；尚无任务系统与线程归属规则。
6. **RHI 资源生命周期**：纹理/缓冲/管线必须在 `Device` 之前销毁；纹理析构会归还描述符集。
7. **描述符布局固定**：新增 uniform/纹理绑定只能扩展 set 0/set 1 的约定，不能随意改槽位。
8. **序列化不丢数据**：组件不可序列化时保存必须失败，禁止静默跳过。
9. **物理世界单例**：同一进程只能有一个 `ow::physics::World`（Jolt 全局注册）；
   `Character` 与 `World` 创建的资源必须在该 World 之前销毁（插件保证）。
10. **约束锚点语义**：`JointDesc` 的锚点是世界坐标，在创建时计算；修改组件字段会重建约束，
   但实体移动不会自动更新锚点。
11. **MSAA 采样数由后端决定**：管线、ImGui 后端、交换链附件必须使用同一个采样数；
    不要在任何地方硬编码 `VK_SAMPLE_COUNT_1_BIT`（RHI 暴露 `Device::sampleCount()`）。
12. **pass 不嵌套**：交换链 pass 与离屏 pass 互斥；离屏 pass 结束（附件转可采样）后
    才能采样该 RenderTarget。RenderTarget 必须先于 Device 销毁。

## 程序化世界（forest_demo）

`examples/forest_demo/terrain.{hpp,cpp}` 移植自 `vulkan-atelier`：高度场、坡度、
生物群系权重（草/岩/沙/雪/泥土）、森林/草甸密度与湖盆距离全部是确定性纯函数。
`world_gen.cpp` 在 CPU 端生成地形网格、冷杉（树干 + 层叠树冠）、岩石、草簇与湖面圆盘，
用 `MeshBatcher` 烘焙成静态批次；`main.cpp` 负责材质（PBR）、HDR 场景目标、
阴影范围跟随相机、程序化天空与后处理。世界生成约 4 秒（288 段地形 + 约 2400 棵树）。

## 一帧数据流（physics_playground 示例）

```text
输入采集（Window 事件 → Input 状态机）
    ↓
角色输入：写 CharacterBody::velocity_ / jump_requested_
    ↓
插件更新（按名字序）：
    physics           刚体创建/回收 → World::step → 动态体 Transform 写回
    physics_character 角色输入 → CharacterVirtual::ExtendedUpdate → 脚底位置写回
    physics_joints    两端 body 就绪 → 创建/重建约束
    physics_sensor    TriggerBox 盒形查询 → occupied_ / overlap_count_
    ↓
视觉同步（角色胶囊）与触发区状态日志
    ↓
渲染：device->beginFrame() → renderer.render(场景, 相机) → device->endFrame()
```

## 一帧数据流（water_demo 示例）

```text
输入采集（Window 事件 → Input 状态机）
    ↓
插件更新：water
    固定子步累加（1/60）→ SPH/PBF（邻居缓存 → 密度约束 → 粘性 → 分离）
    → 按间隔重建 Surface Nets 等值面 → updateGeometry 上传
    ↓
示例扰动（池心水面向下压一下，制造涟漪）与相机环绕
    ↓
渲染：不透明 pass（地面/池壁）→ 透明 pass（水面，单面、不写深度、距离排序）
```

## 一帧数据流（shooter demo 游戏）

```text
输入采集（Window 事件 → Input 状态机；ImGui 事件接管）
    ↓
游戏输入：鼠标视角、角色 velocity/jump、发射球（生成实体 + 刚体初速度）
    ↓
插件更新：physics（同步刚体 → step → 写回）→ physics_character（角色移动）
          → water（池水 SPH + 刚体浮力/入水波纹）
    ↓
Scene::collect()（回收标记销毁的球/瓶子）
    ↓
脚本 update（Lua 驱动警示灯旋转）→ 计分判定（瓶子倾倒/位移）
    ↓
相机跟随角色眼位 → 渲染（不透明 → 透明水面）→ ImGui HUD/调试面板
```

## 一帧数据流（first_person 示例）

```text
输入采集（Window 事件 → Input 状态机；原始事件同时喂给 ImGui）
    ↓
全局快捷键（F1/F5/F9/F/ESC）与鼠标捕获决策
    ↓
插件更新：PluginHost::update(dt)（物理 Jolt 步进 / 旋转）
    ↓
脚本更新：ScriptEngine::update(dt)（Lua onUpdate 回调）
    ↓
游戏逻辑：第一人称相机移动/视角/碰撞
    ↓
渲染：device->beginFrame()              （acquire、清屏、深度、动态渲染开始）
      overlay->beginFrame()             （ImGui NewFrame）
      renderer.render(命令列表, 场景, 相机)（不透明 pass → 透明 pass）
      overlay->setStats + endFrame(命令列表)（ImGui 绘制覆盖层）
      device->endFrame()                （提交、呈现）
```

## 演进方向（未排期）

- 渲染：阴影 / PBR / 后处理 / 多光源 / 第二图形后端（RHI 已验证可扩展点）
- 物理：车辆/软体/多物理世界（当前 Jolt 单例）、约束锚点跟随实体（局部空间约束）
- 场景：组件序列化元数据自动反射、层级、空间索引；编辑器
- 脚本：热重载、协程调度、更完整的引擎 API 绑定
- 任务系统与渲染命令的并行录制
