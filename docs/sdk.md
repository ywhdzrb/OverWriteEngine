# 作为 SDK 使用

OverWriteEngine 可以像普通 CMake 包一样安装，游戏只 include `ow/**` 公开头。

## 前置依赖

系统需要 Vulkan loader 与 headers、SDL3、GLM 的开发包。第三方库（Jolt、Lua、ImGui、
stb、cgltf、ufbx、miniaudio 等）已 vendored，不需要单独安装。

## 构建与安装

安装必须使用共享库：静态构建的 Jolt/Lua/ImGui 等目标无法安全导出，安装包只暴露
公开头、一个 `.so` 和着色器。

```bash
cmake -S . -B build-sdk -G Ninja \
    -DBUILD_SHARED_LIBS=ON \
    -DBUILD_TESTING=OFF \
    -DCMAKE_INSTALL_PREFIX=/opt/OverWriteEngine
cmake --build build-sdk
cmake --install build-sdk
```

安装内容：

| 路径 | 内容 |
| --- | --- |
| `lib/libOverWriteEngine.so` | 引擎共享库，内部依赖静态链入 |
| `include/ow/**` | 公开头（唯一 API 契约） |
| `share/OverWriteEngine/shaders/*.spv` | 运行时着色器 |
| `share/OverWriteEngine/{LICENSE,NOTICE,THIRD_PARTY_NOTICES.md}` | 许可证与第三方声明 |
| `lib/cmake/OverWriteEngine/` | `find_package` 配置与版本文件 |

## 在游戏项目中使用

```cmake
cmake_minimum_required(VERSION 3.28)
project(my_game LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)

find_package(OverWriteEngine 0.1 CONFIG REQUIRED)

add_executable(my_game src/main.cpp)
target_link_libraries(my_game PRIVATE OverWriteEngine::engine)
```

`OverWriteEngine::engine` 提供公开包含路径、GLM 依赖和 `OW_SHADER_DIR`（指向安装的
着色器目录）。着色器路径由包配置按安装位置推导，`cmake --install --prefix` 重定位后
仍然有效。

运行产物需要能找到 `libOverWriteEngine.so`：安装到系统前缀、设置 `LD_LIBRARY_PATH`，
或让 CMake 写入构建树 RPATH（`find_package` 使用绝对库路径时默认会写）。

## 模板

| 模板 | 内容 |
| --- | --- |
| `templates/blank` | 最小渲染循环：窗口、相机、一个自转立方体 |
| `templates/first_person` | 鼠标视角、WASD 移动、立方体场景 |
| `templates/2d` | 正交相机、SpriteBatch、程序生成图集与旋转/混合 |

```bash
cmake -S templates/blank -B /tmp/blank -G Ninja \
    -DCMAKE_PREFIX_PATH=/opt/OverWriteEngine
cmake --build /tmp/blank
/tmp/blank/blank --frames 60
```

3D 与 2D 模板都已可用。UI 控件树仍在 [`docs/roadmap.md`](roadmap.md) 的 UI-A 阶段。

## 自动化冒烟

`tools/sdk_smoke.sh` 在 `/tmp` 下完成“共享库安装 → 源码树外构建两个模板 → 各运行
60 帧”，用于验证安装包没有依赖源码树：

```bash
tools/sdk_smoke.sh
```

无显示环境时只构建不运行。

## 版本策略

当前 `0.1.0`：公开 API 与 ABI 都可能变化。`1.0` 起按语义化版本，破坏性变更配套
`docs/migration/` 说明。

## 分发

SDK 安装包在 `share/OverWriteEngine/` 下附带 `LICENSE`、`NOTICE` 与
`THIRD_PARTY_NOTICES.md`。发行游戏时随产物保留这些文件，并按
[许可证说明](licensing.md) 处理第三方库与资产授权。

发布构建建议使用 `-DCMAKE_BUILD_TYPE=Release`；`RelWithDebInfo` 的共享库体积较大，
交付前可 `strip`，调试符号单独保留。

## 故障排查

- `find_package` 找不到：设置 `CMAKE_PREFIX_PATH` 或 `OverWriteEngine_DIR`。
- 启动报找不到 `.so`：设置 `LD_LIBRARY_PATH=<prefix>/lib` 或安装到系统前缀。
- 着色器缺失：确认安装包包含 `share/OverWriteEngine/shaders`，不要手动移动目录结构。
- 验证层错误：示例带 `--no-validation`，程序内用 `device->validationErrorCount()` 判断。
