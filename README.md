# OverWriteEngine

自研 C++20 游戏引擎（Linux / Wayland 优先）。目标是可扩展的引擎骨架：
通用设施由引擎提供，玩法与功能扩展以插件形式挂载。

## 特性

| 模块 | 内容 |
| --- | --- |
| 平台与窗口 | SDL3 窗口 / 事件 / 相对鼠标模式，Wayland 原生 |
| 渲染 | 自研 RHI 抽象 + Vulkan 1.3 后端（动态渲染、交换链自动重建、动态缓冲与动态几何） |
| 场景 | 实体-组件模型（Entity = 内置 Transform + 任意组件），组件注册表（命名创建） |
| 生命周期 | 句柄化对象池（代数防悬垂、延迟回收、指针稳定）、子系统编排 |
| 插件 | 构建期插件（OBJECT 库 + 注册宏 + 链接即安装），PluginHost 生命周期编排 |
| 内置插件 | Jolt 物理、自动旋转、SPH 粒子流体（实验，暂未挂入示例） |
| 输入 | 纯事件状态机（按键 / 鼠标 / 滚轮），脱离窗口可单测 |
| 日志 | 分级过滤、编译期格式检查、彩色控制台 + 文件输出 |
| 资产 | 命名共享资产表（类型校验） |

## 环境要求

- Arch Linux（其他 Linux 发行版应可运行，未验证）
- Clang（C++20）、CMake ≥ 3.28、Ninja
- SDL3、Vulkan loader / headers、GLM、glslc（shaderc）
- Jolt Physics 已 vendored 在 `third_party/`，无需额外安装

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

## 运行示例

```bash
./build/ow_sandbox        # 最小示例：窗口 + 一个自转立方体
./build/ow_first_person   # 第一人称场景：物理 / 旋转插件 + 鼠标视角
```

`ow_first_person` 操作：

| 操作 | 效果 |
| --- | --- |
| 左键点击窗口 | 捕获鼠标（进入第一人称视角） |
| W / A / S / D | 移动 |
| Space / 左 Ctrl | 升 / 降 |
| 左 Shift | 冲刺 |
| 滚轮 | 调整视场角 |
| ESC | 释放鼠标；再按一次退出 |

两个示例都支持：

- `--frames N`：渲染 N 帧后自动退出（用于冒烟验证）
- `--no-validation`：关闭 Vulkan 验证层
- 退出码 0 表示验证层无错误，可直接用于自动化检查

## 目录结构

```text
include/ow/        引擎公共头（log / life / input / rhi / gfx / scene / asset / plugin）
src/               引擎实现
plugins/           内置插件（physics / spin / water）
examples/          示例（sandbox / first_person）
shaders/           GLSL 着色器（构建期编译为 SPIR-V）
tests/             自检（CTest，纯 CPU 逻辑覆盖）
docs/              设计与规划文档
third_party/       第三方源码（Jolt Physics）
```

## 设计约束（摘要）

- 引擎（`include/ow`、`src`）**不含任何游戏逻辑**：玩法与扩展属于 `plugins/` 与 `examples/`
- 渲染统一经 RHI 抽象，公共头不出现图形 API 类型
- 对象句柄在存活期间指针稳定；生命周期由 `life::Pool` 管理（代数防悬垂、延迟回收）
- 插件之间不承诺初始化顺序、不互相直接引用（细节见插件系统文档）
- 进程内单线程（主线程）执行；并发化（任务系统）是明确列出的演进项

## 文档

- [架构总览](docs/architecture.md)：模块划分、关键契约、一帧数据流
- [API 选型](docs/api_selection.md)：技术栈规划与理由
- [插件系统](docs/plugin_system.md)：插件契约、生命周期语义、接入手册

## 当前状态与已知边界

- 渲染只有顶点色管线：无纹理、无光照、无透明；RHI 仅 Vulkan 后端
- 水体插件（SPH + Surface Nets）可运行，视觉未达预期，暂从示例撤下
- 无编辑器、无脚本系统、无多线程任务系统；场景组件尚无可序列化元数据
