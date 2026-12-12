<p align="center">
  <img src="docs/assets/logo.svg" width="160" alt="OverWriteEngine">
</p>

<h1 align="center">OverWriteEngine</h1>

<p align="center">
  一个在linux / wayland下的游戏引擎～ (∠・ω< )⌒★<br>
  <sub>你说的对，但是《OverWriteEngine》是由 ywhdzrb 自主研发的一款以 Linux / Wayland 为优先目标的全新 C++20 游戏引擎。引擎构建在一个被称作「Wayland」的显示协议之上，在这里，被引擎选中的开发者将被授予「Vulkan RHI」，导引渲染与计算之力。你将扮演一位名为「引擎开发者」的神秘角色，在自由的构建与调试中邂逅性格各异、能力独特的插件们——物理、水体、NPR 渲染、SDF GI——和它们一起击败帧率瓶颈，找回失散的 Linux 游戏开发体验；同时，逐步发掘「OverWriteEngine」的真相。</sub>
</p>

<p align="center">
  <img src="https://img.shields.io/badge/C%2B%2B-20-00599C?style=flat-square&logo=cplusplus&logoColor=white" alt="C++20">
  <img src="https://img.shields.io/badge/CMake-3.28%2B-064F8C?style=flat-square&logo=cmake&logoColor=white" alt="CMake">
  <img src="https://img.shields.io/badge/platform-Linux-FCC624?style=flat-square&logo=linux&logoColor=black" alt="Linux">
  <img src="https://img.shields.io/badge/Vulkan-1.3-AC162C?style=flat-square&logo=vulkan&logoColor=white" alt="Vulkan">
  <img src="https://img.shields.io/badge/license-Apache--2.0-blue?style=flat-square" alt="License">
  <br>
  <img src="https://img.shields.io/github/stars/ywhdzrb/OverWriteEngine?style=flat-square&logo=github&label=stars" alt="GitHub stars">
  <img src="https://img.shields.io/github/forks/ywhdzrb/OverWriteEngine?style=flat-square&logo=github&label=forks" alt="GitHub forks">
  <img src="https://img.shields.io/github/watchers/ywhdzrb/OverWriteEngine?style=flat-square&logo=github&label=watchers" alt="GitHub watchers">
  <img src="https://img.shields.io/github/issues/ywhdzrb/OverWriteEngine?style=flat-square&logo=github&label=issues" alt="GitHub issues">
  <img src="https://img.shields.io/github/last-commit/ywhdzrb/OverWriteEngine?style=flat-square&logo=github&label=last%20commit" alt="Last commit">
</p>

## 快速开始

需要 Linux（Wayland 优先，X11 可用）、C++20 编译器（Clang 或 GCC）、CMake 3.28+、
Ninja、SDL3、Vulkan loader 与 headers、GLM、glslc。第三方库已 vendored 在
`third_party/`，不需要单独安装。

```bash
cmake -B build -G Ninja
cmake --build build
./build/ow_sandbox
```

发行构建加 `-DCMAKE_BUILD_TYPE=Release`，调试构建用 `Debug`。测试：

```bash
ctest --test-dir build --output-on-failure
```

示例列表、操作说明和性能数据见 [示例与性能](docs/examples.md)。

## 接入项目

安装为 SDK 后直接用 `find_package`：

```cmake
find_package(OverWriteEngine 0.1 CONFIG REQUIRED)
add_executable(my_game src/main.cpp)
target_link_libraries(my_game PRIVATE OverWriteEngine::engine)
```

安装步骤、模板和版本策略见 [作为 SDK 使用](docs/sdk.md)。

也可以把源码树作为子目录接入：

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

| 文档 | 内容 |
| --- | --- |
| [架构总览](docs/architecture.md) | 技术栈、分层、关键契约、一帧数据流 |
| [API 参考](docs/api/README.md) | 按模块分篇 |
| [示例与性能](docs/examples.md) | 示例程序、操作键位、基准数据 |
| [资产管线](docs/asset_pipeline.md) | 贴图与自动 LOD |
| [插件系统](docs/plugin_system.md) | 插件接入与生命周期 |
| [作为 SDK 使用](docs/sdk.md) | 安装、`find_package`、模板 |
| [已知边界](docs/limitations.md) | 当前实现的限制 |
| [2D 与 UI 路线图](docs/roadmap.md) | 2D-A/UI-A/2D-B 已实现，剩余阶段计划 |
| [发行路线图](docs/shipping_roadmap.md) | 外部开发者发行闭环 |
| [GPU 显存验证](docs/gpu_memory_verification.md) | 显存外部测量方法 |

## 许可证与贡献

Apache License 2.0。第三方组件许可见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)，
商业使用与商标说明见 [docs/licensing.md](docs/licensing.md)。

构建、测试与提交规范见 [CONTRIBUTING.md](CONTRIBUTING.md)；安全问题按
[SECURITY.md](SECURITY.md) 报告。
