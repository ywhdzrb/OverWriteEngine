# 第三方组件许可

本项目以 Apache License 2.0 发布。下列组件随源码分发或在构建、运行时使用，各自保留
原许可证。分发本项目或其产物时，需保留本文件与各组件许可证声明。

## 随源码分发

| 组件 | 版本 | 许可证 | 版权 |
| --- | --- | --- | --- |
| Jolt Physics | 5.6.0 | MIT | Copyright 2021 Jorrit Rouwe |
| Dear ImGui | 1.91.9b | MIT | Copyright 2014-2025 Omar Cornut |
| Lua | 5.4.8 | MIT | Copyright 1994-2025 Lua.org, PUC-Rio |
| sol2 | vendored | MIT | Copyright 2013-2022 Rapptz, ThePhD and contributors |
| stb_image | 2.30 | Public domain / MIT | Sean Barrett |
| stb_truetype | 1.28 | Public domain / MIT | Sean Barrett |
| tinyobjloader | vendored | MIT | Copyright 2012-Present Syoyo Fujita and contributors |
| cgltf | vendored | MIT | Copyright 2018-2021 Johannes Kuhlmann |
| ufbx | vendored | MIT（双许可，本项目选择 MIT） | Copyright 2020 Samuli Raivio |
| miniaudio | 0.11.25 | Public domain / MIT-0 | David Reid |
| nlohmann/json | 3.12.0 | MIT | Copyright 2013-2026 Niels Lohmann |
| meshoptimizer | vendored | MIT | Copyright 2016-2026 Arseny Kapoulkine |
| bc7enc | vendored | MIT / public domain | Richard Geldreich, Jr. |
| tinyexr | vendored | BSD-3-Clause | Copyright 2014-2021 Syoyo Fujita and contributors |
| Basis Universal (transcoder) | vendored | Apache-2.0 | Copyright 2019-2025 Binomial LLC |

完整许可证文本位于各组件目录（`LICENSE`/`COPYING` 或源文件头部）。cgltf 内嵌的
string view 实现版权归 Serge A. Zaitsev，MIT。

## 系统依赖（不随源码分发）

| 依赖 | 许可证 | 用途 |
| --- | --- | --- |
| SDL3 | zlib | 窗口、输入、平台 |
| Vulkan Loader / Headers | Apache-2.0 | 图形后端 |
| OpenGL Mathematics (GLM) | MIT | 数学类型 |
| zlib | zlib | 压缩 |
| zstd（可选） | BSD-3-Clause | KTX2 的 Zstd 超压缩解压（Basis 转码）；缺失时只支持无 Zstd 的 KTX2 |
| WebKitGTK 4.1（可选） | LGPL-2.1-or-later | WebView 插件；缺失时不构建 |
| Noto Sans CJK（可选） | SIL OFL-1.1 | 调试 UI 运行时从系统加载字体；随游戏分发字体文件时需遵守 OFL |

发行游戏或工具时，请同时遵守上述系统依赖的许可证，尤其是 SDL3 与 WebKitGTK 的
分发条款。

## 说明

`examples/forest_demo` 的程序化世界与地形生成源自本项目作者的另一原型工程
vulkan-atelier，不属于第三方组件。

本文件用于合规审计，不构成法律意见。分发前请按实际使用的版本与链接方式复核。
