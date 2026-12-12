# 工具与插件

[API 索引](README.md) · 上一篇：[音频与脚本](audio-script.md)

ImGui 调试层、编辑器辅助工具、插件接入。都是可选项，游戏本体不依赖。

## 调试 UI

头文件：`ow/debug/overlay.hpp`

```cpp
ow::debug::DebugOverlay overlay(device, window);
window.setEventSink([&](const void* e) { /* ImGui 后端处理 */ });

overlay.beginFrame();
overlay.setStats({fps, frame_ms, stats.draw_calls_, entity_count});
overlay.setPanel([&] { ImGui::Text("Hello"); });
overlay.endFrame(cmd);
```

| 接口 | 说明 |
| --- | --- |
| `beginFrame/endFrame(cmd)` | 每帧包住面板绘制 |
| `setStats(FrameStats)` | fps/帧时/draw call/实体数 |
| `setPanel(fn)` | 自定义面板，仅面板可见时调用 |
| `setHud(fn)` | 每帧调用，不受可见性影响 |
| `setVisible/toggleVisible/visible` | 显示控制 |
| `wantsMouse/wantsKeyboard` | 游戏输入是否该让位 |

只支持 Vulkan 后端，属于工具层逃口，不在 RHI 抽象契约里。面板中文字体已内置（NotoSansCJK）。

## 编辑器辅助

头文件：`ow/editor/`

### Gizmo 数学

`gizmo_math.hpp` 全是纯函数，NDC 为 Vulkan 约定（y 向下，深度 0..1）：

| 函数 | 说明 |
| --- | --- |
| `screenRay(inv_vp, ndc_x, ndc_y)` | 屏幕射线 |
| `rayClosestPointOnAxis(ray, origin, dir, out_t)` | 射线与轴的最近点参数 |
| `rayPlaneIntersection(ray, normal, point, out)` | 平面交点 |
| `axisDragDelta(start, current, origin, dir)` | 轴向拖拽位移 |
| `worldDeltaToLocal(parent_world, delta)` | 世界位移转父空间 |
| `worldPositionToLocal/localPositionToWorld` | 坐标换算 |
| `projectToViewport(vp, world, viewport, out)` | 世界转屏幕像素 |
| `pickAxis(mouse, origin, ends, threshold)` | 选轴，返回 0/1/2 或 -1 |
| `rotationAngleOnAxis(axis, pivot, start, current)` | 绕轴旋转角 |
| `distanceToRotationRing(...)` | 鼠标到旋转环的距离 |
| `scaleFactorAlongAxis(drag, reference)` | 缩放因子，下限 0.01 |

### 多选

`Selection`：`select/toggle/clear/contains/items/primary/prune`。主选中是最后选中的成员，gizmo 和属性面板只作用于它；批量操作作用于全部成员。

### 撤销栈

```cpp
ow::editor::UndoStack undo;
undo.push("move", [=] { restore_position(old); }, [=] { restore_position(new_pos); });
undo.undo();
undo.redo();
```

`push` 截断当前位置之后的重做分支，容量默认 100，超出丢最旧。`undoName/redoName` 给 UI 显示。调用方先执行操作再 push。

## 插件

头文件：`ow/plugin/plugin.hpp`

插件是构建期 OBJECT 库，通过宏注册，没有 dlopen/ABI 契约。

```cpp
class MyPlugin final : public ow::plugin::Module {
public:
    void onStart(const ow::plugin::Context& ctx) override {}
    void onUpdate(const ow::plugin::Context& ctx, float dt) override {}
    void onStop(const ow::plugin::Context& ctx) override {}
};

OW_PLUGIN(my_plugin, MyPlugin);
```

`Context` 字段：`scene / camera / window / device / renderer / input / physics`。主程序接线时填，插件使用前自行判空。

`PluginHost` 负责编排：

```cpp
ow::plugin::Context context;
context.scene = &scene;
context.device = &device;
context.renderer = &renderer;
ow::plugin::PluginHost host(context);
host.start();
while (running) {
    host.update(delta_seconds);
}
host.stop();
```

语义：

- `start` 实例化全部插件并按名称序调用 `onStart`，幂等。
- `onStart` 抛异常的插件被跳过，不会收到 `onStop`，其他插件继续运行。
- `update` 每帧驱动 `onUpdate`，异常隔离，不中断循环。
- `stop` 逆序 `onStop` 并销毁，幂等；析构自动调用。
- 插件之间不承诺初始化顺序，不要互相 include 或直接调用。

`Registry::createAll()` / `registeredNames()` / `add()` 可以手动接线，不强制用 `PluginHost`。

## 导航插件

两个独立插件，按需求二选一：

- `ow_plugin_nav_grid`（`plugins/nav_grid`）：静态烘焙的格子 A*，向下射线取地面、
  双层球体净空、8 邻接禁切角、视线平滑；`setBlocked` 支持动态阻挡而不重烘焙。
  适合规则地形/原型。
- `ow_plugin_nav_mesh`（`plugins/nav_mesh`）：三角形输入的多边形 NavMesh。
  构建时用 Hertel-Mehlhorn 贪心把相邻三角形合并成更大的凸多边形（共线顶点
  过滤 + T-junction 顶点对齐），共享边（坐标量化匹配）自动建立邻接；
  `addChunk`/`removeChunk` 支持分块流式，跨块共享边自动连接或断开。
  `walkableTriangles`/`walkableTrianglesFromMesh` 把 3D 三角形按坡度（默认 45°）
  与高度范围投影成可走 XZ 三角形。`findPath` 用三角形 A* + 漏斗平滑，
  再按视线采样拉直路径，返回含起终点的路径点；`contains`/`nearestTriangle`
  用于吸附。构建前需要调用方过滤坡度/高度与不可行走三角形。

```cpp
nav_mesh::NavMesh mesh;
std::vector<nav_mesh::Triangle> triangles = /* 世界坐标 XZ 三角形 */;
mesh.addChunk(0, triangles);
const std::vector<glm::vec2> path = mesh.findPath(start_xz, end_xz);
```

## MMD 导入插件

`ow_plugin_mmd`（`plugins/mmd`）把 PMX 模型与 VMD 动作转换为引擎数据，纯 CPU：

```cpp
const mmd::PmxModel model = mmd::loadPmxFile("model.pmx");
ow::gfx::SkeletalModel skeletal = mmd::buildSkeletalModel(model);  // scale 默认 0.08
const mmd::VmdMotion motion = mmd::loadVmdFile("motion.vmd");
if (auto clip = mmd::buildAnimationClip(motion, skeletal.skeleton_)) {
    animator.play(&*clip);
}
if (auto morph = mmd::buildMorphClip(motion, model)) {
    // MorphClip 的 target 顺序与 part.morphs_ 一致，可对全部 parts 采样
}
```

- 坐标从 MMD 左手系镜像到引擎右手系（位置/法线/位移的 z 取反，旋转四元数 z 分量取反），`BuildOptions::scale_` 控制单位缩放。
- 骨架按拓扑序重排（parent < index），顶点权重索引同步重映射；支持 BDEF1/BDEF2/BDEF4/QDEF，SDEF 按 BDEF2 处理（球体参数忽略）。
- 按材质 `surface_count` 拆分 parts；每个 part 的形态键与 `model.vertex_morphs_` 顺序一致（无影响顶点的形态键为零偏移占位），同一个 `MorphClip` 可对全部 parts 采样。
- VMD 固定 30fps，忽略贝塞尔插值曲线；无关键帧的骨骼生成 rest 常量通道，避免采样塌到原点。
- 不导入 IK、物理刚体/关节与显示帧。材质纹理按 `PmxMaterial::texture_index_` 映射 `PmxModel::texture_paths_`，用 `gfx::loadImageFile` 加载；`edge_size_` 可映射到 `Material::outline_width_`（屏幕高度比例）。
- 完整示例见 [示例与性能](../examples.md) 的 `ow_mmd_viewer`（PMX+VMD、纹理、形态键面板、描边）。
