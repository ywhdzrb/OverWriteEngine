# OverWriteEngine

自研 C++20 游戏引擎，Linux / Wayland 优先。引擎只提供通用设施，玩法、工具和演示放在 `examples/` 与 `plugins/`。

## 特性

| 模块 | 内容 |
| --- | --- |
| 平台 | SDL3 / Wayland，Vulkan 1.3 动态渲染，自研 RHI |
| 渲染 | Lambert / PBR / Toon、HDRI 天空、GGX 预过滤 IBL、4 级 CSM（alpha test / LOD / PCSS 软阴影）、点光与聚光、Bloom/ACES/曝光/白平衡、TAA、SSR、实例化与 LOD、billboard impostor、CPU 粒子、地形/植被（高度图导入、笔刷编辑、分块 LOD + 风摆）、地形 splat、顶点风摆 |
| 着色器 | GLSL 运行时编译（glslc）、SPIR-V 反射（set/binding、push constant、顶点输入）、内存/磁盘缓存 |
| 虚拟几何 | cluster 拆分、GPU 视锥剔除、HZB 遮挡剔除、间接绘制 |
| 全局光照 | 场景 SDF 裁剪图 + 屏幕空间软光追 GI + 世界空间 GI 缓存，时间累积与重投影 |
| 场景 | 实体组件、组件注册、JSON 序列化、空间网格、分块流送 |
| 资产 | OBJ / glTF / GLB / FBX、骨骼动画、异步加载、文件热重载、BC7 压缩、EXR 贴图与法线、纹理 2K 上限与各向异性 |
| 物理 | Jolt 封装：多个独立物理 World、刚体、距离/铰链/滑块/六自由度/摆动扭转约束、角色控制器 |
| 网络 | 快照/输入编解码、快照增量、快照缓冲插值、客户端预测回滚、服务器延迟补偿、实体所有权/相关性过滤/复制优先级/多客户端路由、可靠消息通道（含 AIMD 拥塞控制）、UDP socket |
| 脚本与音频 | Lua 5.4 + sol2（沙箱/指令预算）、miniaudio |
| 工具 | ImGui 调试层、场景编辑器（gizmo、多选、撤销栈、资源浏览器）、自动 LOD 与 Poly Haven ORM 生成 |
| 测试 | CTest 覆盖 CPU 逻辑与 GPU 像素回读 |

## 环境要求

- Linux（Wayland 优先，X11 可用）
- Clang 或 GCC（C++20）、CMake ≥ 3.28、Ninja
- SDL3、Vulkan loader / headers、GLM、glslc（shaderc）
- 第三方库已 vendored 在 `third_party/`：Jolt Physics、Dear ImGui、Lua 5.4、sol2、
  stb_image、tinyobjloader、cgltf、ufbx、meshoptimizer、bc7enc、miniaudio、nlohmann/json

系统包按发行版安装，需要提供 CMake 包或 pkg-config 的 SDL3、GLM、Vulkan 与 shaderc。

## 构建与测试

```bash
cmake -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
```

## 接入项目（最简）

```cmake
set(BUILD_TESTING OFF)
add_subdirectory(external/OverWriteEngine overwrite_engine EXCLUDE_FROM_ALL)

add_executable(my_game src/main.cpp)
target_link_libraries(my_game PRIVATE OverWriteEngine::engine)
```

```cpp
#include <ow/ow.hpp>
```

链接 `OverWriteEngine::engine` 会自动构建 `build/shaders/*.spv`，并通过接口宏提供
`OW_SHADER_DIR`；不需要再手写 `add_dependencies(ow_shaders)` 或编译定义。

## 运行

```bash
./build/ow_sandbox
```

示例列表、操作说明和性能数据见 [示例与性能](docs/examples.md)。

## 文档

- [架构总览](docs/architecture.md)：模块划分、关键契约、一帧数据流
- [API 参考](docs/api/README.md)：按模块分篇
  - [基础](docs/api/base.md) / [RHI](docs/api/rhi.md) / [图形](docs/api/gfx.md)
  - [场景](docs/api/scene.md) / [资产](docs/api/asset.md) / [动画](docs/api/anim.md)
  - [物理](docs/api/physics.md) / [音频与脚本](docs/api/audio-script.md) / [工具与插件](docs/api/tooling.md)
- [示例与性能](docs/examples.md)
- [资产管线：贴图与自动 LOD](docs/asset_pipeline.md)
- [已知边界](docs/limitations.md)
- [插件系统](docs/plugin_system.md)
- [GPU 显存验证](docs/gpu_memory_verification.md)
