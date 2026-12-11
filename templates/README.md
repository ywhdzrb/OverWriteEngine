# 模板

通过安装后的 SDK 构建，不需要源码树。安装与 `find_package` 用法见
[`docs/sdk.md`](../docs/sdk.md)。

| 模板 | 内容 |
| --- | --- |
| [blank](blank) | 最小渲染循环：窗口、相机、一个自转立方体 |
| [first_person](first_person) | 鼠标视角、WASD 移动、立方体场景 |

```bash
cmake -S blank -B /tmp/blank -G Ninja -DCMAKE_PREFIX_PATH=<SDK 前缀>
cmake --build /tmp/blank
/tmp/blank/blank --frames 60
```

两个模板都支持 `--frames N`（渲染 N 帧退出）与 `--no-validation`。

2D 模板依赖 2D 渲染与 UI 能力，尚未实现，见
[`docs/roadmap.md`](../docs/roadmap.md) 的 2D-A/UI-A 阶段。
