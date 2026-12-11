# UI 与 2D 文本

字体烘焙、文本绘制与保留模式控件树。坐标统一用 2D 世界坐标：左下角为原点，+Y 向上
（与 `Camera::setOrthographic` 一致）。

## 字体

头文件：`ow/gfx/font.hpp`

```cpp
ow::gfx::Font font(device, "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
                   24.0f, 512, "确定取消", 0);
```

构造时把 ASCII 32..126 与 `extra_utf8` 中的字符烘焙成一张图集。参数依次为像素高度、
图集边长、额外字符集与 TTC 字体索引；图集放不下时抛 `runtime_error`，不支持的字符
不会被烘焙（绘制时跳过）。

| 接口 | 说明 |
| --- | --- |
| `glyph(codepoint)` | 查询字形；未烘焙返回 `nullptr` |
| `measure(text, wrap_width = 0)` | 返回宽、高（行数 × 行高）；超过宽度按字符换行 |
| `ascent()/lineHeight()/pixelHeight()` | 行度量 |
| `atlas()` | 图集纹理（`Rgba8Unorm`，RGB 白色、A 为覆盖度） |

图集纹理不可设为 sRGB；构造后字符集固定，追加字符需要重建字体。

## 文本绘制

```cpp
ow::gfx::SpriteBatch batch(device, shader_dir, 4096, format, sample_count);
batch.begin(commands, camera, white_texture);
ow::gfx::drawText(batch, font, "分数: 42", {-40.0f, 20.0f},
                  {1.0f, 1.0f, 1.0f, 1.0f}, /*wrap_width=*/0.0f, /*scale=*/1.0f);
batch.end();
```

`position` 是文本左上角。`drawText` 会自动用字体图集作为精灵纹理，与同批次的其他
精灵按层序混合；文字颜色乘在图集覆盖度上。返回实际排版尺寸。

## 控件树

头文件：`ow/ui/ui.hpp`

```cpp
ow::ui::UiRoot root;
root.setRect({-320.0f, -180.0f}, {640.0f, 360.0f});

auto panel = std::make_unique<ow::ui::Panel>();
panel->setRect({20.0f, 20.0f}, {200.0f, 120.0f});
panel->setColor({0.1f, 0.12f, 0.16f, 0.9f});

auto label = std::make_unique<ow::ui::Label>();
label->setFont(&font).setText("标题").setRect({12.0f, 80.0f}, {176.0f, 24.0f});
panel->add(std::move(label));

auto button = std::make_unique<ow::ui::Button>();
button->setFont(&font).setText("开始").setRect({12.0f, 12.0f}, {176.0f, 32.0f});
button->setOnClick([&] { start_game = true; });
panel->add(std::move(button));
root.add(std::move(panel));

// 每帧：事件路由（返回 true 时应屏蔽游戏输入）
ow::ui::Pointer pointer;
pointer.position_ = mouse_world_position;
pointer.down_ = input.mouseDown(ow::input::MouseButton::Left);
pointer.pressed_ = input.mousePressed(...);
pointer.released_ = input.mouseReleased(...);
const bool ui_consumed = root.update(pointer);

// 绘制：默认纹理传 1x1 白色（Panel/Button 用纯色矩形）
batch.begin(commands, camera, *white_texture);
root.draw(batch);
batch.end();
```

| 类型 | 说明 |
| --- | --- |
| `Element` | 位置/尺寸/可见/启用、子元素、命中测试、指针回调 |
| `Panel` | 纯色矩形，可作容器 |
| `Image` | 引用外部纹理，支持 UV 与着色 |
| `Label` | 文本，左上角对齐元素左上角，支持换行 |
| `Button` | 悬停/按压变色，抬起时仍在按钮内才触发回调 |
| `Slider` | 水平拖动，`setOnChange` 报告值变化 |
| `TextField` | 单行文本输入，焦点时接收系统输入法文本，回车提交 |
| `ScrollView` | 内容超过视口时滚轮滚动，子元素按偏移绘制并裁剪 |
| `ListView` | 固定项高的虚拟化列表，只绘制/命中可见项，点击选择 |
| `UiRoot` | 事件路由、捕获与悬停状态；根节点本身不作为命中结果 |

元素位置相对父元素，`worldPosition()` 累加父链。绘制顺序即添加顺序，后添加的在上；
命中测试反向遍历。按下命中元素后由 `UiRoot` 捕获指针，直到抬起（拖出按钮不会误触）。
`update` 返回 `true` 表示指针在 UI 上或正在拖拽，应用应据此阻止相机/角色输入。滚轮放在 `Pointer::wheel_`（向上为正），由指针下方最近的 `ScrollView` 消费；滚到两端时返回未消费。

`ScrollView` 用 `setContentHeight` 声明内容高度，`setScrollOffset` 直接定位，`childScrollOffset` 让子元素随滚动偏移参与绘制与命中。子元素绘制裁剪到容器矩形；SpriteBatch 只有单个裁剪矩形，嵌套 ScrollView 的内层会覆盖外层裁剪。

`ListView` 用 `setItemCount`/`setItemHeight` 声明数据规模，`setItemBuilder` 在每帧只对 `visibleRange()` 内的项回调绘制；`setOnSelect` 报告点击索引，`selected()` 保留当前选中（显示高亮条）。列表不拥有数据，项内容由 builder 根据索引绘制。

键盘焦点：按钮与滑杆默认可聚焦，容器不可聚焦。应用把按键映射成语义动作后交给根节点：

```cpp
if (input.keyPressed(ow::input::Key::Tab)) {
    root.handleKey(ow::ui::KeyAction::Tab, input.keyDown(ow::input::Key::LeftShift));
}
if (input.keyPressed(ow::input::Key::Enter)) {
    root.handleKey(ow::ui::KeyAction::Enter);
}
if (input.keyPressed(ow::input::Key::Right)) {
    root.handleKey(ow::ui::KeyAction::Right);
}
```

`Tab` 在可见且启用的可聚焦元素间深度优先循环（Shift 反向）；焦点按钮上 `Enter/Space` 触发点击，焦点滑杆上左右键按范围 2% 调整。点击可聚焦控件会自动接管焦点；`setFocus(nullptr)` 清除。

文本输入框：`TextField` 聚焦后把系统输入法的提交/预编辑文本转发给焦点控件：

```cpp
root.inputText(input.textInput());      // 本帧提交的 UTF-8 文本
root.inputEditing(input.textEditing()); // 预编辑串（不进入 text()，显示在光标后）
root.handleKey(ow::ui::KeyAction::Backspace);
```

`TextField` 的 `cursor()` 是 UTF-8 字节偏移且始终位于码点边界；左右键按码点移动，退格删除完整码点，`Enter` 调用 `setOnSubmit`。空格键插入空格（系统输入法通常直接提交空格字符）。单行显示，超出控件宽度不裁剪。

`setMultiline(true)` 后 `Enter` 插入换行（不触发提交），上下键按行移动光标、列位置尽量保持；提交由应用调用 `submit()`。多行文本按 `\n` 分行绘制，光标随行定位；控件不自动滚动，行数超过高度时由外部容器处理。

限制：没有键盘焦点与 Tab 导航、滚动容器、文本输入框与列表虚拟化；`Label` 换行按
字符而不是单词；控件样式是内置配色，没有主题系统。
