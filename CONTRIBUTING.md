# 贡献指南

## 报告问题

- 使用 GitHub Issues，附系统与显卡/驱动信息、CMake 配置、复现步骤和完整日志。
- 安全问题不要公开，按 [SECURITY.md](SECURITY.md) 报告。
- 提交前先搜索已有 issue 与讨论。

## 开发环境

Linux（Wayland 优先，X11 可用），C++20 编译器、CMake 3.28+、Ninja。系统依赖：
Vulkan loader 与 headers、SDL3、GLM；其余第三方库已 vendored。

```bash
cmake -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
```

GPU 测试需要可用的 Vulkan 设备和显示服务；无显示环境会跳过。测试窗口默认隐藏
（`OW_HIDDEN=1`，由 CTest 设置）。

## 代码规范

- 命名：类 `PascalCase`、函数 `camelCase`、变量 `snake_case`、成员 `xxx_`。
- 资源管理用 RAII，`std::unique_ptr` 优先，禁止手动内存管理。
- 注释使用简体中文，解释原因、约束和数学/管线步骤；不写复述代码的注释。
- 引擎内不加入游戏逻辑；玩法、控制器与场景内容放在 `examples/` 或 `plugins/`。
- 新依赖需先讨论；vendored 依赖必须记录许可证并更新
  [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。
- 格式化跟随现有文件：4 空格缩进，行宽约 100。

## 提交

- 原子提交；主题行用英文祈使句，不超过 50 字符；正文 72 列换行，说明“是什么”
  和“为什么”。
- 外部贡献请在提交信息中附 `Signed-off-by`（DCO，`git commit -s`），表示有权按
  Apache-2.0 提交该改动。
- 不提交 `build/`、编辑器配置、密钥或本机路径。

## 测试与文档

- 新功能附测试；提交前 `ctest --test-dir build --output-on-failure` 全绿。
- 修改公开 API、行为或限制时同步更新 `docs/api/` 与 `docs/limitations.md`。
- Markdown 通过 `markdownlint-cli2`，代码块标注语言，文件末尾保留换行。
- 公开头文件是 API 契约；内部实现头不要暴露到 `include/ow/`。

## 许可证

贡献按 Apache License 2.0 授权。提交即表示同意该条款，并确认贡献由你原创或有权提交。
