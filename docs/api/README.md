# OverWriteEngine API 参考

以 `include/ow/` 的头文件为准，本文补充用法、失败条件和生命周期。

按依赖顺序读：

| 篇目 | 内容 |
| --- | --- |
| [基础模块](base.md) | 日志、生命周期与对象池、任务调度、输入 |
| [RHI](rhi.md) | 后端无关渲染接口：资源、管线、命令、pass |
| [图形设施](gfx.md) | 窗口/相机、纹理/网格/材质、2D 精灵、模型导入、渲染器、后处理、SDF/GI、流送 |
| [场景](scene.md) | 实体组件、组件注册、JSON 序列化 |
| [资产](asset.md) | 命名资产表、异步加载、热重载 |
| [动画与蒙皮](anim.md) | 骨骼、剪辑、动画器、状态机、蒙皮模型 |
| [物理](physics.md) | Jolt 包装：刚体、约束、查询、角色 |
| [音频与脚本](audio-script.md) | miniaudio、Lua 绑定 |
| [网络](net.md) | 快照/输入编解码、快照增量、客户端插值、预测回滚、服务器延迟补偿、实体所有权与生命周期事件、复制相关性过滤、可靠消息通道、UDP socket、数据报加密接缝 |
| [UI 与 2D 文本](ui.md) | 字体烘焙、文本绘制、保留模式控件树与指针路由 |
| [工具与插件](tooling.md) | ImGui 调试层、编辑器辅助、插件系统 |

## 通用约定

### 命名空间与头文件

模块与命名空间一一对应：

| 命名空间 | 头文件目录 | 内容 |
| --- | --- | --- |
| `ow::log` | `ow/log.hpp` | 分级日志 |
| `ow::life` | `ow/life.hpp` | 句柄池、系统管理器 |
| `ow` | `ow/task.hpp` | 任务调度 |
| `ow::input` | `ow/input.hpp` | 键鼠状态 |
| `ow::rhi` | `ow/rhi/` | 渲染硬件接口 |
| `ow::gfx` | `ow/gfx/` | 窗口、网格、材质、渲染器、流送 |
| `ow::scene` | `ow/scene/` | 实体组件与场景序列化 |
| `ow::asset` | `ow/asset/` | 资产表、异步加载、热重载 |
| `ow::anim` | `ow/anim/` | 骨骼、剪辑、动画器、状态机 |
| `ow::physics` | `ow/physics/` | Jolt 封装的刚体世界 |
| `ow::audio` | `ow/audio/` | 音频设备与声音 |
| `ow::script` | `ow/script/` | Lua 脚本引擎 |
| `ow::net` | `ow/net/` | 快照/输入编解码、增量压缩、插值缓冲、预测回滚、延迟补偿、实体所有权与生命周期事件、复制相关性过滤、可靠消息、UDP socket |
| `ow::debug` | `ow/debug/` | ImGui 叠加层 |
| `ow::editor` | `ow/editor/` | 编辑器辅助（gizmo 数学、多选、撤销栈） |
| `ow::ui` | `ow/ui/` | UI 控件树、字体与 2D 文本 |
| `ow::plugin` | `ow/plugin/` | 插件注册与生命周期 |

构建目标为 `ow_engine`（静态库），外部项目使用别名 `OverWriteEngine::engine`。链接后即可使用以上全部模块。

便捷头：

```cpp
#include <ow/ow.hpp>    // 全部公共子系统
#include <ow/gfx.hpp>   // 只要图形
#include <ow/scene.hpp> // 只要场景
#include <ow/rhi.hpp>   // RHI + Vulkan 工厂
```

`<ow/ow.hpp>` 只做 include 汇总，不引入额外依赖；插件/严格依赖控制仍建议按子系统精确 include。

### 错误处理

- 构造/工厂函数失败抛 `std::runtime_error` 或 `std::invalid_argument`，不会返回半成品对象。
- 运行时查询类接口用返回值表达失败：空指针、`false`、无效句柄。
- 日志系统自身不抛异常（`noexcept`）；脚本错误只记日志并返回 `false`。
- 音频设备缺失时 `AudioEngine` 构造抛异常，调用方应捕获后降级为静音。

### 线程模型

引擎本身是单线程设计：窗口、输入、场景、渲染、资产注册都在主线程。

例外与并发设施：

- `TaskScheduler` 提供后台 worker，供异步资产加载、SDF 构建、流送解析使用。
- Jolt 物理内部有自己的 JobSystem，单个 `World` 的公开接口仍限主线程；不同 `World`
  之间没有共享可变状态，可分别从不同线程并发 step。
- `life::Pool`、`scene::Scene`、`AssetManager` 都不是线程安全的。
- 后台任务不得触碰 `rhi::Device`、场景、资产表；这些只能在完成回调（主线程）里操作。

### 资源生命周期

违反下面任意一条，会出现验证层报错或崩溃：

1. `rhi::Device` 最后销毁。纹理、缓冲、管线、渲染目标都持有设备资源。
2. `gfx::Platform` 先于窗口和后端创建，最后销毁。
3. `gfx::Window` 晚于 `Platform` 创建，早于 `Platform` 销毁。
4. `debug::DebugOverlay` 晚于 `Device` 和 `Window` 创建，早于两者销毁。
5. 支持多个 `physics::World` 共存；`Character` 必须先于创建它的 `World` 销毁。
6. `SceneStreamer`、`AsyncLoader` 析构会等在途任务，其引用的场景/资产表必须活得更久。

### 一帧的典型顺序

直接画到交换链（低开销路径）：

```cpp
if (device.beginFrame()) {
    device.beginSwapchainPass();
    renderer.render(device.commandList(), device.extent(), scene, camera);
    device.endSwapchainPass();
    device.endFrame();
}
```

HDR 离屏 + 后处理：

```cpp
if (device.beginFrame()) {
    auto& cmd = device.commandList();
    renderer.renderShadow(cmd, scene, camera);          // 可选，必须在场景 pass 之前
    cmd.beginPass(scene_pass);                          // scene_pass 的附件用 Rgba16Float
    renderer.drawSky(cmd);
    renderer.render(cmd, extent, scene, camera);
    cmd.endPass();
    post_process.prepare(cmd, *scene_color);            // Bloom
    device.beginSwapchainPass();
    post_process.composite(cmd, *scene_color);          // ACES + 暗角
    device.endSwapchainPass();
    device.endFrame();
}
```

离屏 pass 与交换链 pass 不能嵌套；`beginPass` 和 `beginSwapchainPass` 只能二选一。

## 头文件索引

| 头文件 | 主要类型 |
| --- | --- |
| `ow_engine.hpp` | 引擎版本 `version()` |
| `ow/log.hpp` | `Level`、日志宏 |
| `ow/life.hpp` | `Handle/Pool/SystemManager` |
| `ow/task.hpp` | `TaskScheduler/TaskHandle` |
| `ow/input.hpp` | `Input/Key/MouseButton` |
| `ow/rhi/rhi.hpp` | `Device/Buffer/Texture/RenderTarget/Pipeline/CommandList` |
| `ow/rhi/vulkan.hpp` | `createVulkanDevice` |
| `ow/gfx/platform.hpp` | `Platform` |
| `ow/gfx/window.hpp` | `Window/WindowEvent` |
| `ow/gfx/camera.hpp` | `Camera` |
| `ow/gfx/texture.hpp` | `Texture` |
| `ow/gfx/mesh.hpp` | `Vertex/Mesh` |
| `ow/gfx/material.hpp` | `Material/ShadingModel` |
| `ow/gfx/renderer.hpp` | `Renderer/RendererStats/EnvironmentProbe` |
| `ow/gfx/mesh_loader.hpp` | `MeshData/ModelMaterial/load*` |
| `ow/gfx/mesh_batcher.hpp` | `MeshBatcher` |
| `ow/gfx/mesh_component.hpp` | `MeshComponent/resolve*Assets` |
| `ow/gfx/scene_streaming.hpp` | `SceneStreamer` |
| `ow/gfx/environment.hpp` | `Environment` |
| `ow/gfx/post_process.hpp` | `PostProcess` |
| `ow/gfx/fullscreen_pass.hpp` | `FullscreenPass` |
| `ow/gfx/frustum.hpp` | `Frustum` |
| `ow/gfx/shadow_cascade.hpp` | 级联阴影数学 |
| `ow/gfx/render_batch.hpp` | 实例分组/LOD 选择 |
| `ow/gfx/clusterized_mesh.hpp` | `MeshCluster/buildMeshClusters` |
| `ow/gfx/streamed_mesh_pool.hpp` | `StreamedMeshPool` |
| `ow/gfx/sdf.hpp` | `SdfVolume/build*Sdf` |
| `ow/gfx/sdf_clipmap.hpp` | `SceneSdfClipmap` |
| `ow/gfx/gi_pass.hpp` | `GiPass` |
| `ow/gfx/gi_temporal.hpp` | 时间累积数学 |
| `ow/gfx/skinned_model.hpp` | `SkinnedVertex/SkeletalModel/loadSkeletalModel` |
| `ow/gfx/skinned_mesh.hpp` | `SkinnedMesh/SkinnedMeshComponent` |
| `ow/gfx/async_assets.hpp` | `load*Async` |
| `ow/gfx/hot_assets.hpp` | `watch*` |
| `ow/asset/asset_manager.hpp` | `AssetManager` |
| `ow/asset/async_loader.hpp` | `AsyncLoader` |
| `ow/asset/hot_reloader.hpp` | `HotReloader` |
| `ow/scene/scene.hpp` | `Entity/Scene/ComponentRegistry` |
| `ow/scene/serialize.hpp` | `saveScene/loadScene` |
| `ow/anim/skeleton.hpp` | `Bone/Skeleton/Pose` |
| `ow/anim/clip.hpp` | `AnimationClip` |
| `ow/anim/animator.hpp` | `Animator` |
| `ow/anim/state_machine.hpp` | `StateMachine/PoseMask` |
| `ow/anim/root_motion.hpp` | `computeRootMotionDelta` |
| `ow/physics/world.hpp` | `World/BodyDesc/JointDesc/Character` |
| `ow/audio/audio.hpp` | `AudioEngine/Sound` |
| `ow/script/script_engine.hpp` | `ScriptEngine` |
| `ow/debug/overlay.hpp` | `DebugOverlay/FrameStats` |
| `ow/editor/gizmo_math.hpp` | gizmo 数学 |
| `ow/editor/selection.hpp` | `Selection` |
| `ow/editor/undo_stack.hpp` | `UndoStack` |
| `ow/plugin/plugin.hpp` | `Module/Context/PluginHost/OW_PLUGIN` |

## 常见错误

| 现象 | 原因 |
| --- | --- |
| 验证层报 pass 嵌套 | `beginSwapchainPass` 里又开了 `beginPass`，或者没 `endPass` |
| 画面全黑 / 管线格式不匹配 | 离屏目标格式与 `PipelineDesc::color_format_` 不一致 |
| 第二帧开始花屏 | 每帧资源没按 `frameSlot()` 分副本 |
| 崩溃在 Device 析构 | 纹理/目标/管线还有 `unique_ptr` 没释放 |
| `Scene::getEntity` 返回 nullptr | 实体已 `destroy`，或者忘了每帧 `collect()` |
| 流送卸载后内存不降 | 卸载后没调 `Scene::collect()`，实体没真正析构 |
| 加载场景后网格为空 | 加载后没调 `resolveSceneAssets`，或者资产名没注册 |
| 脚本 `set_mesh` 没效果 | 没调 `bindAssets`，或资产名拼错 |
| 物理约束创建失败 | `body_a_` 无效，或引用了已销毁的 body |
| 角色穿地/不落地 | `CharacterDesc::position_` 是脚底位置，不是胶囊中心 |
| 探针反射是黑的 | 探针 cube 纹理没生成 mip，或 `reflectivity_ = 0` |
| `wantsMouse()` 一直 true | 鼠标悬停在 ImGui 窗口上，面板会独占输入 |
| 热重载不触发 | 文件 mtime 没变；或者 `poll()` 没在主循环调用 |

## 相关文档

- [架构总览](../architecture.md)：模块边界、一帧数据流、关键契约
- [示例与性能](../examples.md)：示例程序、操作键位、基准数据
- [2D 与 UI 路线图](../roadmap.md)：2D-A/UI-A/2D-B 已实现，剩余阶段计划
- [发行路线图](../shipping_roadmap.md)：外部开发者发行闭环
- [已知边界](../limitations.md)：当前实现的限制
- [插件系统](../plugin_system.md)：插件的接入方式与生命周期
- [GPU 显存验证](../gpu_memory_verification.md)：显存外部测量方法

文档问题请提 Issues。许可证与第三方组件见
[许可证说明](../licensing.md) 和 [THIRD_PARTY_NOTICES](../../THIRD_PARTY_NOTICES.md)。
