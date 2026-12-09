# 路线图：2D 能力与游戏 UI 系统

记录尚未实现的 2D 渲染与 UI 子系统的实施计划。`docs/limitations.md` 只描述当前边界，
本文件描述后续阶段、接口与验收标准；每完成一个阶段就更新本文件并从 limitations
删掉对应条目。

长期产品目标是让外部开发者零改引擎完成并发行游戏，见
[`docs/shipping_roadmap.md`](shipping_roadmap.md)。本文件的 2D/UI 阶段是其中的
基础能力建设，优先级服从发行闭环。

## 约定

- 每个阶段独立提交：实现 + 测试 + 子代理验证 + 全量 `ctest` 通过。
- 新增测试必须进 CTest（隐藏窗口 `OW_HIDDEN=1`），像素断言使用 `Device::readTexture`。
- 不引入新的第三方依赖，除非阶段明确列出（字体：stb_truetype，单头 MIT，需 vendored）。
- ImGui 仅用于调试层/编辑器，不作为游戏 UI 基础。

## 优先级

| 顺序 | 阶段 | 内容 | 依赖 |
| --- | --- | --- | --- |
| 1 | 2D-A | 正交相机 + SpriteBatch | RHI、现有透明管线 |
| 2 | UI-A | 控件树 + 布局 + 2D 文本 + 输入路由 | 2D-A 的 2D 绘制、字体 |
| 3 | 2D-B | Sprite 动画 + 图集打包 | 2D-A |
| 4 | UI-B | 主题/动画/滚动列表 | UI-A |
| 5 | 2D-C | 瓦片地图 + 2D 碰撞 | 2D-A |
| 6 | UI-C | 富文本/本地化/手柄与触摸 | UI-A |

2D-A 与 UI-A 共用 2D 绘制层（正交矩阵、纹理批处理、裁剪），先做 2D-A 可以避免
UI 重复实现。

## 阶段 2D-A：正交相机与精灵批处理

目标：能渲染带图集 UV、锚点、顶点色、层级排序的 2D 精灵。

改动：

- `include/ow/gfx/camera.hpp`：增加 `setOrthographic(float view_height, float aspect)`
  或按宽高显式指定；投影矩阵沿用现有 Y 翻转约定（与 `setPerspective` 一致）。
- `include/ow/gfx/sprite_batch.hpp` + `src/gfx/sprite_batch.cpp`（新增）：
  - `SpriteBatch(Device&, max_sprites)`：一个动态实例缓冲 + 共享 quad。
  - `begin(const Camera&, Texture& atlas)` / `draw(Sprite)` / `flush()`。
  - `Sprite{position, size, anchor, uv_rect, color, rotation, flip_x, flip_y, layer}`。
  - 按 `layer` 与 y 坐标稳定排序；不写深度、alpha 混合；支持简单裁剪矩形。
- `Renderer` 或独立 pass：2D 绘制在场景之后、UI 之前；可复用 `object` 管线族或新增
  专用 sprite 管线（正交 + 顶点色 + 图集）。
- 测试 `tests/test_sprite_batch.cpp`：
  - 正交矩阵：世界坐标到 NDC 的已知映射。
  - 两个重叠精灵按 layer/深度排序（像素断言）。
  - 图集 UV 子矩形采样正确（四色图集，像素断言）。
  - 锚点/翻转/顶点色（像素断言）。
- 示例 `examples/sprite_demo`：图集滚动/多图层，验证零错误退出。

验收：上述测试全绿；示例冒烟通过；`docs/api/gfx.md` 增加 SpriteBatch 章节。

## 阶段 UI-A：控件树与 2D 文本

目标：游戏内 HUD/菜单的最小闭环，不依赖 ImGui。

新增 `include/ow/ui/` + `src/ui/`：

- `widget.hpp`：`Widget` 基类（bounds、可见、层级、父/子、失效标记）；输入事件接口
  （hover/press/release/focus）。
- `layout.hpp`：Panel、HBox/VBox、固定/弹性尺寸、边距、锚点。
- `text.hpp`：`Font`（stb_truetype 动态图集）与 `Label`（换行、对齐、字号、颜色）。
- `button.hpp`：按下/悬停/禁用状态，回调。
- `ui_renderer.hpp`：2D 绘制（复用 SpriteBatch 或独立四边形批处理），裁剪与层级。
- `ui_context.hpp`：控件树根、每帧布局、输入路由（鼠标命中 + 键盘焦点）。

测试 `tests/test_ui.cpp`：

- 布局：固定/弹性/边距/锚点的 bounds 断言。
- 命中测试：点在按钮内/外、重叠控件取最上层。
- 文本：字形图集生成、文本像素非空（GPU）。
- 按钮：点击回调、悬停/禁用状态。

示例 `examples/ui_demo`：HUD + 菜单，键盘/鼠标交互。

验收：布局/输入为纯 CPU 测试；渲染为隐藏窗口 GPU 测试；示例零错误。

## 阶段 2D-B：Sprite 动画与图集

- `gfx/sprite_animation.hpp`：sprite sheet 帧序列、时长、循环/单次、事件帧；
  采样接口与 `anim::AnimationClip` 风格一致。
- 图集打包工具 `tools/sprite_atlas`：输入 PNG 列表 → 图集 PNG + JSON（帧矩形）；
  不引入新依赖，用 stb_image + zlib。
- 测试：帧采样边界、循环/单次、图集 JSON 往返、动画像素。
- 示例扩展 `sprite_demo`：行走/待机动画切换。

## 阶段 UI-B：主题与动画

- 主题令牌：颜色（种子色经 oklch 推导，遵循 frosted-glass 规范）、字号、间距、
  圆角、九宫格。
- 过渡：按钮/面板/提示的弹簧动画（复用现有弹簧曲线）。
- 滚动列表/滚动区：裁剪、惯性、触摸/滚轮。
- 测试：主题切换、滚动边界、动画进度（像素/状态断言）。

## 阶段 2D-C：瓦片地图与 2D 碰撞

- `gfx/tilemap.hpp`：分块瓦片、图集、自动图块（四邻接/八邻接）、碰撞层。
- `physics` 或独立 `2d/physics2d.hpp`：AABB/圆/胶囊碰撞、静态瓦片碰撞、简单响应；
  不依赖 Jolt 3D（可后续用 Jolt 平面约束映射）。
- 测试：瓦片坐标映射、自动图块规则、碰撞推出与滑动、像素渲染。
- 示例 `tilemap_demo`。

## 阶段 UI-C：富文本与多输入

- 字体 fallback/多字号、富文本标记（颜色/加粗/图标）。
- 本地化：字符串表 + 运行时切换；布局按新文本重算。
- 手柄/触摸：焦点导航（方向键/摇杆）、触摸滚动与点击。
- 测试：字符串表查表、焦点导航顺序、触摸命中。

## 风险与取舍

- 字体依赖：需 vendored `stb_truetype.h`（单头，MIT）。在此之前 UI 文本只能用
  ImGui 图集只读采样，不能作为正式方案。
- 2D 管线与 3D 透明管线的状态隔离：SpriteBatch 使用独立正交矩阵与深度关闭，
  避免污染 3D pass。
- 2D 物理与 Jolt 3D 不做统一抽象，保持独立轻量实现；如后续需要统一，另立阶段。
- UI 布局/样式序列化推迟到 UI-B 之后（先保证代码内声明式构建）。
