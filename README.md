# OverWriteEngine

自研 C++20 游戏引擎（Linux / Wayland 优先）。目标是可扩展的引擎骨架：
通用设施由引擎提供，玩法与功能扩展以插件形式挂载。

## 特性

| 模块 | 内容 |
| --- | --- |
| 平台与窗口 | SDL3 窗口 / 事件 / 相对鼠标模式，Wayland 原生 |
| 渲染 | 自研 RHI 抽象 + Vulkan 1.3 后端（动态渲染、交换链自动重建、纹理与 mipmap、Lambert/PBR/Toon、法线/ORM 贴图、IBL 环境光、视锥剔除、4 级级联阴影（4096 图集 + texel snapping）、Bloom/ACES 后处理、离屏多 pass、MSAA 4x）；实例化渲染（不透明/透明/蒙皮实例，实例属性矩阵）+ 距离 LOD |
| 场景 | 实体-组件模型（Entity = 内置 Transform + 任意组件），组件注册表（命名创建 + 序列化编解码） |
| 序列化 | JSON 场景存读（实体/Transform/可见性/组件），资源引用按资产名解析 |
| 资产 | PNG/JPG 纹理（stb_image）、OBJ/glTF/GLB/FBX 模型（几何 + glTF 材质/贴图/静态蒙皮）、命名共享资产表 |
| 动画 | glTF 与 FBX 骨骼/蒙皮/关键帧/基础色/法线/ORM 贴图导入、拓扑排序与关节重映射、剪辑采样与交叉淡化、GPU 蒙皮、透明蒙皮、蒙皮阴影；状态机（触发器 + float/bool 参数转移/交叉淡化/剪辑事件）、骨骼遮罩叠加、根运动（循环回绕语义） |
| 并行 | 固定线程池任务调度、任务句柄等待、并行 for、协助式等待（防线程池饥饿）；异步资产加载（后台解码/解析 + 主线程 GPU 上传与注册） |
| 测试 | 27 个 CTest（数学/逻辑/并发/生命周期/热重载）；离屏渲染冒烟测试（渲染 → 读回像素断言，无显示环境自动跳过）；编辑器场景保存/加载自检 |
| 流送 | 场景分块按相机距离加载/卸载：后台解析场景文件、主线程增量挂载、shared_ptr 引用计数自动释放 |
| 编辑器 | 场景编辑器：实体列表、变换编辑、可见性、添加/删除、世界空间轴手柄（X/Y/Z 屏幕投影与轴选择、轴向拖拽）与平面拖拽、资源浏览器（AssetManager 枚举，点击 Mesh 添加实例）、撤销/重做栈（Ctrl+Z / Ctrl+Shift+Z）、JSON 保存/加载（F5/F9），资源按资产名解析 |
| 热重载 | 通用 HotReloader（mtime → 后台构建 → 主线程替换，失败回滚）；纹理/网格/骨骼模型热重载（后台解码解析 + 主线程重建 GPU 资源）；着色器热重载（管线整体重建，失败恢复旧管线） |
| 生命周期 | 句柄化对象池（代数防悬垂、延迟回收、指针稳定）、子系统编排 |
| 插件 | 构建期插件（OBJECT 库 + 注册宏 + 链接即安装），PluginHost 生命周期编排 |
| 物理插件族 | 引擎级 `ow::physics` 世界（Jolt）：盒/球/胶囊刚体、距离/铰链约束、触发区域、角色控制器；四类插件共享同一物理世界 |
| 内置插件 | 物理同步（physics）、关节（physics_joints）、触发区（physics_sensor）、角色（physics_character）、自动旋转、SPH 粒子流体（water）、PBR 与 NPR 渲染风格（render_pbr / render_npr） |
| 音频 | miniaudio（设备/混音/一次性音效/循环声音） |
| 脚本 | 嵌入式 Lua 5.4 + sol2（场景/输入/资产绑定、onUpdate 回调、错误隔离） |
| 调试 UI | Dear ImGui（SDL3 + Vulkan 动态渲染，中文面板、帧统计、自定义面板） |
| 输入 | 纯事件状态机（按键 / 鼠标 / 滚轮），脱离窗口可单测 |
| 日志 | 分级过滤、编译期格式检查、彩色控制台 + 文件输出 |

## 环境要求

- Arch Linux（其他 Linux 发行版应可运行，未验证）
- Clang（C++20）、CMake ≥ 3.28、Ninja
- SDL3、Vulkan loader / headers、GLM、glslc（shaderc）
- 第三方库已 vendored 在 `third_party/`：Jolt Physics、Dear ImGui、Lua 5.4、sol2、
  stb_image、tinyobjloader、cgltf、ufbx、miniaudio、nlohmann/json

```bash
sudo pacman -S --needed clang cmake ninja sdl3 vulkan-icd-loader vulkan-headers \
    vulkan-tools glm shaderc
```

## 构建与测试

```bash
cmake -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
```

## 性能基线

```bash
./build/ow_bench_perf
```

当前基线（clang -O2，1000 粒子水体）：

| 项目 | 耗时 |
| --- | --- |
| 场景遍历 + 组件查询（10000 实体） | ~0.4 ms |
| 单次组件查询 | ~6 ns |
| 水体 SPH 模拟步（1000 粒子） | ~2.6 ms |
| Surface Nets 等值面重建 | ~1.8 ms |

`water_demo` 在 1280×720 下约 3600 FPS（MAILBOX 不锁帧）；水体物理固定 60Hz。

## 运行示例

```bash
./build/ow_sandbox             # 最小示例：窗口 + 贴图/光照立方体
./build/ow_first_person        # 完整示例：物理 / 纹理地面 / 透明 / 音频 / 脚本 / 调试 UI / 场景存读
./build/ow_physics_playground  # 物理游乐场：刚体形状 / 约束 / 触发区 / 角色控制器
./build/ow_water_demo          # 水体 SPH：PBF 粒子流体 + Surface Nets 等值面
./build/ow_shooter             # Demo 游戏：第一人称物理射击场（撞倒 6 个瓶子）
./build/ow_render_styles       # 渲染风格对比：左侧 NPR/Toon，右侧 PBR（金属/粗糙/塑料/玻璃）
./build/ow_model_viewer        # 模型格式：OBJ / GLB / FBX 同场景加载（含节点变换）
./build/ow_offscreen           # 离屏渲染 + 全屏后处理 + 静态网格批处理（RHI 多 pass 验证）
./build/ow_forest_demo         # 程序化森林：地形/树林/湖泊 + IBL/阴影/Bloom（移植 atelier）
```

`ow_first_person` 操作：

| 操作 | 效果 |
| --- | --- |
| 左键点击窗口 | 捕获鼠标（进入第一人称视角；调试面板可见时不捕获） |
| W / A / S / D | 移动 |
| Space / 左 Ctrl | 升 / 降 |
| 左 Shift | 冲刺 |
| 滚轮 | 调整视场角 |
| F1 | 开关调试面板（打开时自动释放鼠标） |
| F5 / F9 | 保存 / 加载场景（`/tmp/ow_first_person_scene.json`） |
| F | 播放提示音（Lua 脚本同时打印日志） |
| ESC | 关闭面板 → 释放鼠标 → 退出 |

`ow_physics_playground` 操作：

| 操作 | 效果 |
| --- | --- |
| W / A / S / D | 第三人称角色移动（角色控制器，带斜坡/台阶/跳跃） |
| Space | 跳跃 |
| ESC | 退出 |

场景包含：四个球体刚体、一个胶囊刚体、摆锤（距离约束）、铰链门（角度限制）、
玻璃触发区域（进入/离开时日志），角色走入触发区可观察检测结果。

`ow_water_demo`：瓷砖地面上的石砌水池，1000 粒子水柱落入池中，相机环绕观察水面高光；
每 0.6 秒在池心制造一次涟漪。ESC 退出。

`ow_shooter`（Demo 游戏）：第一人称物理射击场。左键发射无重力重球，把平台上的 6 个瓶子
全部撞倒；每倒一个 +100，全部击倒 +500。展示角色控制器、刚体、SPH 水池（浮力会托起
落水球并激起波纹）、音频、Lua 装饰脚本、ImGui HUD 与调试面板。

| 操作 | 效果 |
| --- | --- |
| 左键点击窗口 | 捕获鼠标 |
| 左键 | 发射重球（10 发弹药） |
| W / A / S / D | 移动（Shift 冲刺） |
| Space | 跳跃 |
| R | 重置回合 |
| F1 | 调试面板（初速/音量/重置） |
| F | Lua 提示日志 |
| ESC | 关闭面板 → 释放鼠标 → 退出 |

`ow_render_styles`：同一光照下的风格对比。左侧 NPR（Toon 色阶、阈值高光、边缘光），
右侧 PBR（GGX、metallic/roughness、程序化环境反射）、玻璃球；相机自动小幅摆动。ESC 退出。

`ow_model_viewer`：同场景展示 OBJ 环面、GLB 立方体、GLB Monkey、FBX Monkey。
`--model PATH` 可加载任意模型并自动居中/缩放到 3m 高；glTF/GLB 会按材质拆子网格、
加载 base color 贴图并应用静态骨骼蒙皮（MMD 物理刚体辅助网格自动跳过）。ESC 退出。

`ow_forest_demo`：移植 `vulkan-atelier` 的地形与世界生成。700m 见方的确定性高度场
（中央森林谷地、北侧雪山、东侧湖泊、西侧草原与南侧峡谷）；约 2400 棵冷杉、340 块岩石、
上万簇草由固定种子散布后用 `MeshBatcher` 合并为静态批次（每批 1 个 draw）；
场景颜色走 RGBA16F，接程序化天空、定向光阴影、HDR 环境光与 Bloom/ACES 后处理。
WASD 平移 / Q E 升降 / 方向键转向（按键后退出自动巡航）/ F1 面板 / ESC 退出。

两个示例都支持：

- `--frames N`：渲染 N 帧后自动退出（用于冒烟验证）
- `--no-validation`：关闭 Vulkan 验证层
- 退出码 0 表示验证层无错误，可直接用于自动化检查

示例资产在 `examples/assets/`，由 `tools/gen_assets.py` 程序化生成（可重复执行；
需要 Python 3 + Pillow，资产已随仓库提供，通常无需重跑）。

## 目录结构

```text
include/ow/        引擎公共头（log / life / input / rhi / gfx / scene / asset / physics / audio / script / debug / plugin）
src/               引擎实现
plugins/           内置插件（physics / physics_joints / physics_sensor / physics_character / spin / water / render_pbr / render_npr）
examples/          示例（sandbox / first_person / physics_playground / water_demo / shooter / render_styles / model_viewer / offscreen_demo / forest_demo）与示例资产
shaders/           GLSL 着色器（构建期编译为 SPIR-V）
tests/             自检（CTest，纯 CPU 逻辑覆盖）
docs/              设计与规划文档
third_party/       第三方源码（Jolt / ImGui / Lua / sol2 / stb / tinyobj / miniaudio / json）
tools/             开发脚本（示例资产生成等）
```

## 设计约束（摘要）

- 引擎（`include/ow`、`src`）**不含任何游戏逻辑**：玩法与扩展属于 `plugins/` 与 `examples/`
- 渲染统一经 RHI 抽象，公共头不出现图形 API 类型（调试 UI 通过 `NativeVulkanHandles` 逃口接原生句柄）
- 对象句柄在存活期间指针稳定；生命周期由 `life::Pool` 管理（代数防悬垂、延迟回收）
- 插件之间不承诺初始化顺序、不互相直接引用（细节见插件系统文档）
- 进程内单线程（主线程）执行；并发化（任务系统）是明确列出的演进项

## 文档

- [架构总览](docs/architecture.md)：模块划分、关键契约、一帧数据流
- [API 选型](docs/api_selection.md)：技术栈规划与理由
- [插件系统](docs/plugin_system.md)：插件契约、生命周期语义、接入手册

## 当前状态与已知边界

- 模型加载：glTF/GLB 支持材质（base color/金属度/粗糙度/alpha/双面）、贴图与静态蒙皮
  （绑定姿势，不播放骨骼动画）；OBJ/FBX 仍只导入几何；`.gltf` 的外部 `.bin` 需相对文件
  目录可访问（`.glb` 推荐）；透明材质按子网格距离排序，多层头发可能有排序伪影
- 渲染：三种着色模型（Lambert / PBR / Toon）共用同一套光照与透明管线；IBL 用等距柱状
  HDR + CPU 卷积 irradiance，环境反射按 roughness 取 radiance mip；定向光阴影为单级
  2048² 深度图 + PCF 3x3；后处理为 Bloom + ACES + 暗角；静态网格可用 `MeshBatcher`
  合并成单 draw。Toon 仍用边缘光代替几何描边，透明按模型原点排序；
  森林示例是世界生成移植（地形/植被/湖泊），不含 LOD、风摆与地形 splat 纹理，
  HDR 环境贴图只用于环境光/反射，天空为程序化渐变
- 物理：同一进程只允许一个 `ow::physics::World`（Jolt 全局单例）；约束锚点在创建时按世界坐标固定，
  之后不随实体移动；角色控制器（CharacterVirtual）与刚体系统独立更新（不参与刚体间碰撞响应）
- 水体：纯 CPU SPH/PBF（1000 粒子级），与动态刚体有浮力/阻尼/入水扰动；角色没有游泳（可穿过水面）；
  水面网格每 2 个固定子步重建一次；水体不参与场景序列化（粒子状态不存档）
- 场景序列化只存组件数据；资源（网格/材质）按资产名在加载后重新解析，不能保存运行时生成的匿名资源
- 脚本只绑定最小设施（场景/输入/日志/资产挂接），无热重载、无沙箱隔离（不开放 io/debug 库）
- 无编辑器、无多线程任务系统；大量实体时组件存储应演进为按类型分池（SoA）
