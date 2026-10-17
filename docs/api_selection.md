# API 选型规划

> OverWriteEngine · 2026-10-17 · 状态：待拍板
> 语言已定：C++20 · 目标平台：Linux / Wayland 优先

## 结论速览

| 层 | 选型 | 获取方式 | 本机状态 |
| --- | --- | --- | --- |
| 窗口 / 输入 / 事件 | SDL3 | pacman: sdl3 | 已装 3.4.18 |
| 图形 / 计算 | Vulkan（C API + 自研 RAII 封装） | 系统 loader + 驱动 | 1.4.363 就绪 |
| Shader | GLSL 源 → glslc → SPIR-V | pacman: shaderc | 已装 2026.4 |
| 数学 | GLM | pacman: glm | 已装 1.0.3 |
| 音频 | miniaudio | vendored 单头 | - |
| 物理 | Jolt Physics（阶段二） | vendored 源码 | - |
| UI / 调试 | Dear ImGui | vendored 源码 | - |
| 模型加载 | tinyobjloader 一期 → cgltf / assimp 二期 | vendored | - |
| 贴图解码 | stb_image | vendored 单头 | - |
| 构建 | CMake + Ninja + Clang（C++20） | 已装 | cmake 4.4 / ninja 1.13 / clang 23 |
| 脚本 | 暂缓（备选 Lua 5.4 + sol2） | - | 待决 |

## 各层选型与理由

### 窗口 / 输入 / 事件：SDL3

- Wayland 原生支持，Hyprland 下直接跑，不走 XWayland；键鼠、手柄、剪贴板、高 DPI 全套
- `SDL_Vulkan_CreateSurface` 一步把窗口桥到自己的 VkInstance，官方示例完整
- 备选 GLFW（更轻，但手柄与剪贴板要另找库）、直接写 Wayland 协议（成本不成比例）
- 附带的 sdl3_ttf 已装，将来做文本 UI 可用

### 图形 / 计算：Vulkan，直写

- 本机单设备环境清爽：只有 RTX 4060 一块，无设备选择歧义
- 验证层 1.4.363 与 loader 同版本，开发期直接开 `VK_LAYER_KHRONOS_validation`
- 写 C API + 自研薄 RAII 封装（对齐全局规范：构造申请、析构释放），对外收敛成引擎自己的 RHI 接口；样板量实在扛不住时可局部换 Vulkan-Hpp——隔离在同一层内，替换不影响上层
- 不采用：OpenGL（原型跑得快，架构是旧的）、bgfx（多后端抽象省事，但学不到底层，也失去控制力）

### Shader 管线

- 写 GLSL，构建期 glslc 离线编成 SPIR-V（运行时不带编译器）
- 反射需求出现后接 SPIRV-Cross / spirv-reflect，都在这条链上，不急

### 数学：GLM

- header-only、语法对齐 GLSL、零构建成本，已装 1.0.3
- 全局约定定死在这一层：`GLM_FORCE_DEPTH_ZERO_TO_ONE`（Vulkan 深度 0..1）、右手系、列主序

### 音频：miniaudio

- 单头文件，内置 wav / mp3 / flac 解码 + 混音，零外部依赖
- 不选 SDL3 自带音频：不带解码器，迟早要补
- 备选 SoLoud（更全的 3D 音频），有实际需求再换，接口留好

### 物理：Jolt Physics（阶段二）

- 现代高性能力学库（Horizon Forbidden West 同款），维护活跃、结果确定
- Arch 官方源没有（注意 `extra/jolt` 是同名电池监控工具，不是物理引擎），用源码 vendored + `add_subdirectory`
- 备选 Bullet、PhysX 均趋于停更，排除

### UI / 调试：Dear ImGui

- 引擎 debug 面板与编辑器的行业事实标准，官方维护 SDL3 + Vulkan 后端
- 一期用途：debug overlay（帧时间、draw call、内存），编辑器后期叠加
- vendored 源码进 `third_party/`

### 资源 IO

- 一期最小集：stb_image（贴图）+ tinyobjloader（OBJ）——够跑通渲染管线
- 二期按真实需求升级：cgltf（glTF 2.0）→ assimp（全格式，重）
- 全部单头 / 单文件 vendored，不引入包管理复杂度

### 构建工具链

- CMake + Ninja + Clang 23，标准 C++20
- 依赖策略：系统库（sdl3 / glm / vulkan）用 `find_package` / `pkg-config`；纯头文件库 vendored 进 `third_party/`
- 调试链：validation layers（已装，开）+ RenderDoc（未装，建议 `pacman -S renderdoc`，抓帧用）

### 脚本（待决）

- 一期不嵌。要嵌时首选 Lua 5.4 + sol2（轻、成熟、游戏行业标准）
- 注意：脚本系统影响对象生命周期设计，接口隔离要早做，选型可以晚定

## 本机实测快照（2026-10-17）

- Vulkan：instance / loader 1.4.363；驱动 NVIDIA 615.78.08（Vulkan 1.4.351，conformance 1.4.3.3）
- 设备：仅 NVIDIA RTX 4060 Laptop GPU。AMD 780M 无 Vulkan ICD 不参与（装了 vulkan-intel，属历史遗留，无影响）
- 实例扩展：`VK_KHR_wayland_surface` rev 6 可用；验证层 `VK_LAYER_KHRONOS_validation` 1.4.363
- 工具链：clang 23.1.3 / cmake 4.4.4 / ninja 1.13.2 / shaderc 2026.4
- 已装：sdl3 3.4.18、glm 1.0.3、vulkan-tools、vulkan-headers、spirv-tools、mangohud-git

## 对接关系

```text
SDL3（窗口 / 输入 / 事件循环）
  └─ wl_display → VK_KHR_wayland_surface
                     │
Vulkan（实例 / 设备 / 交换链 / RHI）
  ├─ GLSL ─ glslc ─→ SPIR-V ─→ 管线
  ├─ GLM（变换 / 矩阵，深度 0..1）
  ├─ stb_image / tinyobjloader → 顶点与贴图数据
  └─ Dear ImGui（SDL3 + Vulkan 后端）→ debug overlay
miniaudio：独立线程混音，与渲染解耦
阶段二：Jolt 物理步进 → 变换写回
```

## 待决项

1. 物理：一期接入还是阶段二？
2. 脚本：嵌不嵌、何时嵌？
3. 编辑器：ImGui 场景编辑器的优先级？
4. RHI：先单后端直连，还是现在就抽接口层？（倾向先直连，等第二个需求出现再抽）
