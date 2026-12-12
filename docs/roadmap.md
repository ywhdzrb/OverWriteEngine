# 路线图：2D 能力与游戏 UI 系统

2D 渲染与 UI 系统的实施计划。2D-A、2D-B、UI-A 已实现；UI-B 的滚动列表已实现，
主题与过渡动画未开始；2D-C 与 UI-C 尚未开始。`docs/limitations.md` 记录当前边界。

长期产品目标是让外部开发者零改引擎完成并发行游戏，见
[`docs/shipping_roadmap.md`](shipping_roadmap.md)。本文件的 2D/UI 阶段是其中的
基础能力建设，优先级服从发行闭环。

## 优先级

| 顺序 | 阶段 | 状态 | 内容 | 依赖 |
| --- | --- | --- | --- | --- |
| 1 | 2D-A | 已实现 | 正交相机 + SpriteBatch | RHI、现有透明管线 |
| 2 | UI-A | 已实现（独立示例待补） | 控件树 + 布局 + 2D 文本 + 输入路由 | 2D-A 的 2D 绘制、字体 |
| 3 | 2D-B | 已实现 | Sprite 动画 + 图集打包 | 2D-A |
| 4 | UI-B | 部分实现 | 主题/动画/滚动列表（滚动列表已交付） | UI-A |
| 5 | 2D-C | 未开始 | 瓦片地图 + 2D 碰撞 | 2D-A |
| 6 | UI-C | 未开始 | 富文本/本地化/手柄与触摸 | UI-A |

2D-A 与 UI-A 共用 2D 绘制层（正交矩阵、纹理批处理、裁剪），先做 2D-A 可以避免
UI 重复实现。

## 阶段 2D-A：正交相机与精灵批处理

状态：已实现（正交相机、`SpriteBatch`、2D 模板）。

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

状态：已实现（独立示例待补）。

交付内容：

- `include/ow/ui/ui.hpp` + `src/ui/ui.cpp`：`ui::Element` 控件树，内置
  `Panel / Image / Label / Button / Slider / TextField / ScrollView / ListView`；
  布局、可见/启用、层级、指针命中、键盘焦点与 Tab 导航。
- `include/ow/gfx/font.hpp`：`Font`（stb_truetype 动态字形图集）与 `drawText`
  （基于 `SpriteBatch` 的文本批处理）。
- `TextField` 单行/多行：系统 IME 预编辑与提交、UTF-8 光标与退格、回车提交、
  上下行移动；`ScrollView` 滚轮滚动、裁剪与滚动条；`ListView` 固定项高虚拟化；
  嵌套滚动容器裁剪按父级求交。
- `tests/test_ui.cpp` 覆盖布局、命中、文本渲染、按钮回调、焦点导航、
  TextField/ScrollView/ListView 行为（GPU 像素断言 + CPU 状态断言）。

待补：独立 `ui_demo` 示例，把控件树放进交互式菜单（当前能力由测试覆盖）。

## 阶段 2D-B：Sprite 动画与图集

状态：已实现（`gfx::SpriteAnimation`、`tools/sprite_atlas.py`、`test_sprite_animation`）。

计划内容：

- `gfx/sprite_animation.hpp`：sprite sheet 帧序列、时长、循环/单次、事件帧；
  采样接口与 `anim::AnimationClip` 风格一致。
- 图集打包工具 `tools/sprite_atlas`：输入 PNG 列表 → 图集 PNG + JSON（帧矩形）；
  不引入新依赖，用 stb_image + zlib。
- 测试：帧采样边界、循环/单次、图集 JSON 往返、动画像素。
- 示例扩展 `sprite_demo`：行走/待机动画切换。

## 阶段 UI-B：主题与动画

状态：滚动列表（`ScrollView` / `ListView`）已随 UI-A 交付；主题令牌与过渡动画未开始。

计划内容：

- 主题令牌：颜色（种子色经 oklch 推导，遵循 frosted-glass 规范）、字号、间距、
  圆角、九宫格。
- 过渡：按钮/面板/提示的弹簧动画（复用现有弹簧曲线）。
- 滚动列表/滚动区：裁剪、惯性、触摸/滚轮。
- 测试：主题切换、滚动边界、动画进度（像素/状态断言）。

## 阶段 2D-C：瓦片地图与 2D 碰撞

状态：未开始。

计划内容：

- `gfx/tilemap.hpp`：分块瓦片、图集、自动图块（四邻接/八邻接）、碰撞层。
- `physics` 或独立 `2d/physics2d.hpp`：AABB/圆/胶囊碰撞、静态瓦片碰撞、简单响应；
  不依赖 Jolt 3D（可后续用 Jolt 平面约束映射）。
- 测试：瓦片坐标映射、自动图块规则、碰撞推出与滑动、像素渲染。
- 示例 `tilemap_demo`。

## 阶段 UI-C：富文本与多输入

状态：未开始。

计划内容：

- 字体 fallback/多字号、富文本标记（颜色/加粗/图标）。
- 本地化：字符串表 + 运行时切换；布局按新文本重算。
- 手柄/触摸：焦点导航（方向键/摇杆）、触摸滚动与点击。
- 测试：字符串表查表、焦点导航顺序、触摸命中。

## 风险与取舍

- 字体依赖：`stb_truetype.h` 已 vendored，`gfx::Font` 直接生成字形图集。
- 2D 管线与 3D 透明管线的状态隔离：SpriteBatch 使用独立正交矩阵与深度关闭，
  避免污染 3D pass。
- 2D 物理与 Jolt 3D 不做统一抽象，保持独立轻量实现；如后续需要统一，另立阶段。
- UI 布局/样式序列化推迟到 UI-B 之后（先保证代码内声明式构建）。
