# 架构总览

## 技术栈

- 语言与构建：C++20、CMake 3.28+、Ninja、Clang 或 GCC
- 平台：SDL3，Wayland 优先，X11 可用
- 图形：Vulkan 1.3 动态渲染，自研 RHI，GLSL 经 `glslc` 编译为 SPIR-V
- 第三方库（`third_party/`）：Jolt Physics、Dear ImGui、Lua 5.4、sol2、stb（image/
  truetype）、tinyobjloader、cgltf、ufbx、meshoptimizer、bc7enc、miniaudio、
  nlohmann/json、tinyexr、Basis Universal（KTX2 转码）、zstd（KTX2 解压）

## 分层

```text
examples/ plugins/            玩法、演示、编辑工具
        │
        ▼
gfx/                         窗口、相机、网格、材质、2D 精灵、渲染器、流送、SDF/GI、后处理
        │
        ├── anim/            骨骼、剪辑、动画器、状态机、根运动
        ├── ui/              控件树、字体与 2D 文本
        ├── physics/         Jolt 封装（刚体/约束/查询/角色）
        ├── audio/           miniaudio
        ├── script/          Lua + sol2
        └── debug/ editor/   ImGui、gizmo 数学、选择、撤销栈
        │
        ▼
scene/   实体组件、组件注册表、JSON 序列化
asset/   命名资产表、异步加载、热重载
        │
        ▼
rhi/     Device/Buffer/Texture/RenderTarget/Pipeline/CommandList
        │
        ▼
基础层   life（Pool/SystemManager）、task、input、log
```

依赖只能向下：基础层不知道图形，RHI 不知道场景，场景不知道渲染器。`gfx::Renderer` 依赖 `scene`、`rhi`、`anim`，反过来不成立。

## 目录结构

```text
include/ow/        引擎公共头（log / life / task / input / rhi / gfx / scene / asset /
                   anim / physics / audio / script / debug / editor / ui / plugin）
src/               引擎实现
plugins/           内置插件（物理：physics / physics_joints / physics_sensor /
                   physics_character / physics_ragdoll / physics_fracture /
                   physics_vehicle / physics_buoyancy；渲染：render_pbr / render_npr；
                   water / spin / webview / raytrace / gpu_sort / nav_grid / nav_mesh /
                   mmd）
examples/          示例与示例资产
shaders/           GLSL 着色器（构建期编译为 SPIR-V）
tests/             自检（CTest，CPU 逻辑 + GPU 像素回读）
docs/              架构、API、示例、限制等文档
third_party/       第三方源码（Jolt / ImGui / Lua / sol2 / stb / tinyobj / cgltf /
                   ufbx / miniaudio / nlohmann json / meshoptimizer / bc7enc / tinyexr）
tools/             开发脚本（示例资产生成、LOD 生成、CPU 基准、SDK 冒烟）
```

## 关键契约

1. **绕序**：面外 CCW；相机投影做 Y 翻转；管线 `frontFace = CCW`、`cullMode = BACK`。导入的模型必须遵守，否则只能看到内面。
2. **Pool 指针稳定**：`life::Pool` 槽位用 `unique_ptr` 间接存储，对象存活期间地址不变；句柄代数防悬垂。
3. **组件默认可构造**：注册到 `ComponentRegistry` 的类型必须可默认构造，否则宏编译失败。
4. **插件边界**：插件只通过 `plugin::Context` 访问引擎，不互相 include；引擎头里不出现插件类型。
5. **主线程独占**：场景、渲染、资产注册、输入都在主线程。后台并发只经 `TaskScheduler`，且后台任务不碰 GPU/场景/资产表。
6. **RHI 资源先于 Device 销毁**：纹理、目标、管线析构会归还描述符；Device 最后析构。
7. **描述符布局固定**：set0 帧 UBO（binding0 帧参数、binding1 关节矩阵），set1..15 纹理槽，set14 留给 pass 级 UBO。管线声明自己使用的槽位，槽位号不随材质变。
8. **序列化不静默丢数据**：组件没注册或没编解码时 `saveScene` 直接抛异常。
9. **物理多 World**：Jolt 全局注册按引用计数初始化，支持多个 `physics::World` 共存；每个 World 的 PhysicsSystem/JobSystem 独立；`BodyId` 带 World 标签，跨 World/失效句柄是安全无操作；`Character` 先于创建它的 `World` 销毁。
10. **MSAA 后端注入**：采样数由 `VulkanDeviceDesc::sample_count_` 控制，管线默认跟随交换链；depth-only 阴影管线单独设 1。
11. **pass 不嵌套**：交换链 pass 与离屏 pass 二选一；`RenderTarget` 先于 Device 销毁。
12. **HDR 格式一致**：场景颜色目标用 `Rgba16Float` 时，所有场景管线（含天空、后处理输入）的 `color_format_` 必须一致。

## 生命周期与任务

- `life::Pool<T>`：`create` 返回句柄，`destroy` 立即失效，`collect` 在安全点批量回收。`onStart/onStop` 是可选成员，编译期检测。
- `life::SystemManager`：按注册顺序启动，失败回滚已启动项，逆序关闭。适合窗口/RHI/物理这类有明确依赖顺序的子系统。
- `TaskScheduler`：固定 worker 数（默认 CPU-1），协助式等待避免嵌套等待死锁。`parallelFor` 用于 CPU 批处理。
- `asset::AsyncLoader`：把加载拆成后台 CPU 解析与主线程 GPU 上传两段，完成回调按完成顺序执行。
- `asset::HotReloader`：mtime 轮询 → 后台构建 → 主线程应用，失败保留旧资产。

## RHI

后端只有 Vulkan，但接口不暴露 Vulkan 类型。

- 帧管理：`beginFrame` 获取交换链图像并开始录制，`endFrame` 提交呈现。最小化时 `beginFrame` 返回 false。
- 帧槽：`frameSlotCount()` 等于交换链图像数。帧 UBO、关节 UBO、实例缓冲、间接命令缓冲都按帧槽分副本，避免覆盖在途帧。
- 渲染目标：`RenderTargetDesc` 支持 `Rgba8Unorm/Srgb/Bgra8Unorm/Srgb/Rgba16Float/Depth32Float`。深度目标带 `TRANSFER_SRC`，可以 `readTexture`。
- 纹理：2D/cube/volume、mip 生成、storage image、逐级 blit 预过滤。
- 管线：图形管线支持实例布局、push constant（128B）、MRT（最多 2 个颜色附件）；计算管线支持 storage buffer 数组、storage image、采样纹理。
- 硬件光追：`RayTracingGeometry` / `RayTracingScene` 封装 BLAS/TLAS 构建，计算管线可追加一个 TLAS 描述符供 `ray_query` 使用；设备不支持时工厂抛异常。
- 命令：离屏 pass、交换链 pass、索引/实例/间接绘制、`drawIndexedIndirectCount`、compute dispatch 与屏障。
- 上传：同步区间上传（暂存缓冲 + 队列拷贝）与异步暂存环；`uploadBufferRangeAsync` 无空闲槽位返回 false。
- 读回：`readTexture` 支持 RGBA8、Rgba16Float、Rgba32Float volume，用于像素断言与调试。

## 渲染器

### 管线组合

网格模型三种（普通/蒙皮/实例化）× 着色模型三种（Lambert/PBR/Toon）× 单双面 × 不透明/透明/alpha test，加上天空、阴影、全屏通道。管线在构造时一次性建好，`reloadShaders` 整体重建。

### 收集与剔除

- 场景变更日志（`Scene::changes`）让渲染器增量维护绘制项缓存，流送挂载不会全量重建。
- 静态实体按 64m 空间网格分桶，每帧只遍历视锥覆盖的单元；动态实体逐帧检测跨单元迁移。
- 主相机与阴影 pass 都做包围球视锥剔除，`stats.culled_` 记录数量。
- 虚拟几何路径逐 cluster 剔除：CPU 默认，GPU compute 可选；GPU 结果写到间接命令与计数缓冲，`drawIndexedIndirectCount` 绘制。HZB 用于遮挡剔除，超过 64 个 cluster 实体回退 CPU。

### 实例化与 LOD

- 不透明实体按网格+材质分组，同一组用实例缓冲一次画完；透明实体按组距降序、独立实例缓冲。
- 蒙皮实例按骨架+剪辑+1/60s 量化共享关节槽，淡化中的实例不共享。
- LOD 链按距离选级，切换带占上限前 15%；近/远级各画一份，用 8x8 Bayer 互补 discard 做 dither 过渡。过渡项带唯一 tag 退出实例化，避免 push constant 冲突。
- 阴影 pass 也按主相机距离选 LOD，并保留阴影专用的 alpha test（0.5）与双面光栅化；单级联分辨率可在 2048/4096 间切换。
- 天空直接按视线方向采样 equirect HDRI；全局 IBL 用 6 级 GGX 预过滤图集，cube 探针捕获后也用同一套 GPU prefilter 逐面/mip 渲染，不再依赖普通 box mip。
- 自动 LOD：`gfx::generateMeshLods` 用 QEM 边折叠生成减面链（meshoptimizer 后端，UV/法线参与误差，边界默认锁定）；alpha 卡片模式先按 island 面积丢弃小叶片，再 QEM。`ow_lodgen` 离线批量输出 LOD 与距离清单，高模植被不需要在 Blender 手工减面。
- 远景 billboard impostor：MeshComponent 提供 impostor 贴图/尺寸/切换距离，超过距离后由 billboard.vert 生成相机朝向 quad，object.frag 做 alpha test 与光照；不参与阴影和 SDF。
- 着色器：构建期 `glslc` 生成 SPIR-V；`gfx::ShaderLibrary` 额外支持运行时编译 GLSL、反射 set/binding/push constant/顶点输入，并按内容哈希做内存与磁盘缓存。反射结果只用于查询和填 `PipelineDesc`，描述符布局仍是 RHI 固定契约。

### 光照与后处理

- 方向光 + 4 级 CSM（2048/级、4096 图集、光空间纹素对齐），默认覆盖 80m。
- PBR：GGX + Smith + Schlick，IBL 用 radiance mip 按 roughness 采样；探针 cube 也生成完整 mip。
- 地形 splat：R/G 权重混合 layer1/layer2，Lambert 路径。
- 风摆：顶点着色器按高度加权 + 相位正弦，强度经 `params2.w`，Lambert/PBR/Toon 共用；PBR 探针捕获把 w 覆盖为 -1 跳过风摆。
- 后处理：亮部提取 → 双向模糊 Bloom → 曝光 → 白平衡 → ACES → 暗角；场景颜色可走 `Rgba16Float`。
- 局部光：帧 UBO 携带最多 16 盏点光/聚光灯，PBR 与 Lambert 逐光源计算；`cast_shadow_` 用场景 SDF 沿光线短步进做软阴影（alpha 卡片不在 SDF 内）。
- GI：`SceneSdfClipmap` 后台构建场景 SDF；`GiPass` 用深度重建表面，在 SDF 里软光追 1-4 次反弹，再重投影历史做时间累积。材质通过 set13 读 SDF 做 AO，set15 读屏幕 GI 累积结果。
- 世界 GI 缓存：`GiPass::render` 末尾把屏幕累积 GI 写进固定世界包围盒（128×64×128m、64³）的 3D 纹理，两段 compute 完成深度→体素索引和体素写入；材质 set16 采样，只在屏幕 GI 接近 0（屏外）时回退使用，强度减半。纹理按帧槽独立，写入与旧值混合 0.12 抑制闪烁。
- 动态 SDF：实例移动/增删走 `buildSceneSdfWithDeltaReuse` 局部重算；需要并行摊开时用 `updateSdfBricks` 把砖块（如 8³）分给 `TaskScheduler::parallelFor`，砖块互不重叠，结果与全量重建逐位一致。

### 透明与描边

- 透明关闭深度写入、按距离排序、默认双面；透明不投影。
- Toon 描边是 inverted hull，四条路径：逐物体、实例化、蒙皮、透明。

## 场景与流送

- `Entity` = `Transform` + 可见性 + 静态标记 + 类型擦除组件容器，每类型最多一个。
- `ComponentRegistry` 存名字 → 工厂 + `type_index` + 可选编解码；`OW_REGISTER_COMPONENT_SERIALIZED` 生成三件套。
- `Scene` 是 `Pool<Entity>`，维护 `revision` 与变更日志；`collect()` 每帧调用。
- 序列化存实体顺序、Transform、可见性、组件 JSON；网格/材质按资产名，加载后 `resolveSceneAssets`。
- `SceneStreamer`：分块状态 `Unloaded → Queued → Preloading → Preloaded → Loaded`。`update` 按相机距离做加载/预加载/卸载；后台解析场景文件为 `MountSpec` 列表，主线程重建组件与资产引用。预加载结果缓存，进入加载半径零等待。每帧资产上传有 2ms 预算，大网格分帧上传。
- 卸载先 `destroyEntity`，实体真正析构后组件里的 `shared_ptr` 释放资产；分块独占资产从 `AssetManager` 移除。

## 动画

- `Skeleton` 要求拓扑序（父索引 < 子索引），单遍前向累乘全局变换。
- `AnimationClip` 存 TRS 通道，采样二分查找 + 线性/slerp；循环取模，非循环夹紧。
- `Animator` 单层播放 + 交叉淡化；淡化期间两份剪辑各自推进。
- `StateMachine` 在 Animator 之上：触发器、float/bool 参数、任意状态转移、剪辑事件、骨骼遮罩叠加。
- 根运动从根骨骼通道提取增量；循环剪辑跨回绕按首尾分段计算。
- 导入：glTF 单 skin，FBX 按 animation stack 烘焙；关节索引与动画通道同步重映射。运行时 `computeSkinningMatrices` 零分配，渲染器按实体维护 16KB 关节槽。

## 物理

`physics::World` 封装 Jolt：

- 固定步长 1/60，`step` 内部累加，单帧最多补 8 步。
- 形状：Box/Sphere/Capsule/ConvexHull/Compound/HeightField/TriangleMesh。
- 约束：Distance/Hinge/Slider/SixDof/SwingTwist；锚点世界坐标，创建后固定。
- 查询：球/盒重叠、盒查询返回 user_data、射线。
- 角色：`CharacterVirtual`，独立于刚体更新。
- `destroyBody` 自动清理关联约束，避免求解线程踩悬垂指针。

物理插件族（physics / joints / sensor / character）共享主程序注入的 `World`，各自只做场景数据与物理数据的同步。

## 编辑器

`editor_demo` 是 ImGui 场景编辑器：

- 实体列表、Transform 面板、可见性、增删。
- 平移/旋转/缩放 gizmo，数学在 `editor::gizmo_math`（射线、轴投影、平面交点、环拾取、缩放因子）。
- 多选：Ctrl 切换成员，主选中驱动 gizmo，批量删除/拖拽一次撤销。
- 撤销栈容量 100，`push` 截断重做分支。
- 资源浏览器遍历 `AssetManager::forEach`，点击 Mesh 添加实例。
- F5/F9 保存/加载 `editor_scene.json`，`--self-test` 跑持久化与 gizmo 模拟。

## 程序化世界（forest_demo）

`examples/forest_demo/terrain.{hpp,cpp}` 源自作者的另一原型项目 `vulkan-atelier`：高度场、坡度、生物群系权重（草/岩/沙/雪/泥土）、森林/草甸密度与湖盆距离都是确定性纯函数。`world_gen.cpp` 生成地形网格、冷杉（树干 + 层叠树冠）、岩石、草簇与湖面圆盘，`MeshBatcher` 烘焙静态批次。每棵树是独立实体，带高低模 LOD 链；地形用程序化 splat 纹理。

## 一帧数据流（forest_demo，HDR 路径）

```text
输入采集（Window 事件 → Input；ImGui 事件同时接管）
    ↓
相机移动（WASD / 方向键；按键后退出自动巡航）
    ↓
device->beginFrame()
renderer->renderShadow(cmd, scene, camera)        4 级级联 → 4096 图集
cmd.beginPass(scene_pass)                          Rgba16Float 颜色 + 深度
renderer->drawSky(cmd)
renderer->render(cmd, extent, scene, camera)      不透明 → 透明 → 蒙皮
cmd.endPass()
post_process.prepare(cmd, scene_color)            Bloom
device->beginSwapchainPass()
post_process.composite(cmd, scene_color)          ACES + 暗角
overlay->beginFrame() / setStats / endFrame(cmd)
device->endSwapchainPass()
device->endFrame()
```

## 一帧数据流（first_person，物理 + 脚本）

```text
输入采集（Window 事件 → Input；原始事件喂给 ImGui）
    ↓
全局快捷键（F1/F5/F9/F/ESC）与鼠标捕获决策
    ↓
插件更新：PluginHost::update(dt)（物理 Jolt 步进 / 旋转）
    ↓
脚本更新：ScriptEngine::update(dt)（Lua onUpdate 回调）
    ↓
游戏逻辑：第一人称相机移动/视角/碰撞
    ↓
device->beginFrame()
device->beginSwapchainPass()
overlay->beginFrame()
renderer.render(cmd, extent, scene, camera)
overlay->setStats + endFrame(cmd)
device->endSwapchainPass()
device->endFrame()
```

## 一帧数据流（gi_demo，SDF 流送 + GI）

```text
相机沿轨道移动
    ↓
clipmap.update(camera_position, scene)            需要时提交后台 SDF 重建
    ↓
device->beginFrame()
renderShadow → 场景 pass（天空/几何/透明）→ endPass
    ↓
若 clipmap 产生新体积：上传 3D 纹理，renderer.setSceneSdf(...)
gi.render(cmd, depth, sdf_texture, bounds, ...)   屏幕空间 GI + 时间累积 → 世界 GI 缓存
renderer.setGiTexture(&gi.result())
renderer.setWorldGi(gi.worldGiTexture(), ...)     屏外回退光源
    ↓
交换链 pass：合成 + ImGui → endFrame
```

## 演进方向（未排期）

- 渲染：cluster 层级化（层级 DAG）；透明 OIT；GPU 驱动管线缓存
- GI：SDF 从网格自动生成时做材质分色；与 CSM 结合的阴影降噪
- 场景：Prefab、组件依赖声明、场景分片
- 脚本：协程调度、更完整的绑定、调试器
- 编辑器：资源导入器、运行中拾取、Prefab 编辑
- 工具：RenderDoc 自动抓帧、GPU 性能回归套件
