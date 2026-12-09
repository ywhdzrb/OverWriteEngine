# OverWriteEngine

<p align="center">
  <img src="docs/assets/logo.svg" width="180" alt="OverWriteEngine">
</p>

C++20 游戏引擎，Linux / Wayland 优先。引擎只提供通用设施，玩法、工具和演示放在 `examples/` 与 `plugins/`。

## 能做什么

- 3D 场景与渲染：材质、光照、实时阴影、全局光照、后处理
- 角色动画：骨骼动画、动画状态机、蒙皮
- 物理：刚体、关节、角色控制器，多个独立物理世界
- 大世界：分块流送、自动 LOD、地形与植被
- 联机：快照同步、客户端预测与回滚、延迟补偿、可靠消息通道
- 玩法脚本：Lua 沙箱、指令与内存预算、热重载
- 工具：场景编辑器、运行时调试面板、网格减面、贴图处理

## 环境要求

- Linux（Wayland 优先，X11 可用）
- C++20 编译器（Clang 或 GCC）、CMake 3.28+、Ninja
- SDL3、Vulkan loader 与 headers、GLM、glslc
- 第三方库已 vendored 在 `third_party/`，不需要单独安装

## 构建与运行

```bash
cmake -B build -G Ninja
cmake --build build
./build/ow_sandbox
```

测试：

```bash
ctest --test-dir build --output-on-failure
```

示例列表、操作说明和性能数据见 [示例与性能](docs/examples.md)。

## 接入项目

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
`OW_SHADER_DIR`，不需要手写 `add_dependencies(ow_shaders)` 或编译定义。

## 文档

- [架构总览](docs/architecture.md)：技术栈、分层、关键契约、一帧数据流
- [API 参考](docs/api/README.md)：按模块分篇
  - [基础](docs/api/base.md) / [RHI](docs/api/rhi.md) / [图形](docs/api/gfx.md)
  - [场景](docs/api/scene.md) / [资产](docs/api/asset.md) / [动画](docs/api/anim.md)
  - [物理](docs/api/physics.md) / [音频与脚本](docs/api/audio-script.md) / [工具与插件](docs/api/tooling.md)
- [示例与性能](docs/examples.md)
- [资产管线：贴图与自动 LOD](docs/asset_pipeline.md)
- [已知边界](docs/limitations.md)
- [插件系统](docs/plugin_system.md)
- [2D 与 UI 路线图](docs/roadmap.md)
- [发行路线图](docs/shipping_roadmap.md)
- [GPU 显存验证](docs/gpu_memory_verification.md)

本项目使用 AI 工具辅助编码、测试与文档撰写。如遇到问题欢迎提Issues和PR!
