# 示例与性能

示例程序、操作键位与基准数据。

## 运行示例

```bash
./build/ow_sandbox             # 最小示例：窗口 + 贴图/光照立方体
./build/ow_first_person        # 完整示例：物理 / 纹理地面 / 透明 / 音频 / 脚本 / 调试 UI / 场景存读
./build/ow_physics_playground  # 物理游乐场：刚体形状 / 约束 / 触发区 / 角色控制器
./build/ow_water_demo          # 水体 SPH：PBF 粒子流体 + Surface Nets 等值面
./build/ow_shooter             # 示例游戏：第一人称物理射击场（撞倒 6 个瓶子）
./build/ow_render_styles       # 渲染风格对比：左侧 NPR/Toon，右侧 PBR（金属/粗糙/塑料/玻璃）
./build/ow_model_viewer        # 模型格式：OBJ / GLB / FBX 同场景加载（含节点变换与骨骼蒙皮）
./build/ow_offscreen           # 离屏渲染 + 全屏后处理 + 静态网格批处理（RHI 多 pass 验证）
./build/ow_forest_demo         # 程序化森林：地形/树林/湖泊 + 逐树 LOD + IBL/阴影/Bloom
./build/ow_gi_demo             # SDF GI：裁剪图流送 + 屏幕空间全局光照 + 时间累积
./build/ow_virtual_world_demo  # 虚拟大世界：25 分块流送 + cluster 剔除 + SDF GI + 物理变体
./build/ow_terrain_demo        # 地形与植被：高度图分块地形（LOD/裙边）+ 抖动植被 + 风摆
./build/ow_tech_tour           # 第一人称技术漫游：塔/回廊/物理/材质球 + 世界 GI
./build/ow_streaming_demo      # 场景流送：49 个分块按距离加载/卸载
./build/ow_skinned_demo        # 骨骼动画：多模型、剪辑切换、实例化蒙皮
./build/ow_mmd_viewer --model <model.pmx> [--motion <motion.vmd>]
                               # MMD 模型查看：PMX+VMD、Toon 渲染、形态键面板
./build/ow_instancing_demo     # 实例化与热重载：大批实例 + 纹理/网格/着色器运行时替换
./build/ow_editor_demo         # 场景编辑器：gizmo、多选、撤销栈、资源浏览器、存读
./build/ow_bench_perf          # CPU 侧基准（场景遍历/组件查询/SPH/Surface Nets）
```

`ow_first_person` 操作：

| 操作 | 效果 |
| --- | --- |
| 左键点击窗口 | 捕获鼠标（进入第一人称视角；调试面板可见时不捕获） |
| W / A / S / D | 移动 |
| Space / 左 Ctrl | 升 / 降 |
| 左 Shift | 冲刺 |
| 滚轮 | 调整视场角 |
| F1 | 开关调试面板（打开时自动释放鼠标） |
| F5 / F9 | 保存 / 加载场景（`/tmp/ow_first_person_scene.json`） |
| F | 播放提示音（Lua 脚本同时打印日志） |
| ESC | 关闭面板 → 释放鼠标 → 退出 |

`ow_physics_playground` 操作：

| 操作 | 效果 |
| --- | --- |
| W / A / S / D | 第三人称角色移动（角色控制器，带斜坡/台阶/跳跃） |
| Space | 跳跃 |
| ESC | 退出 |

场景包含：四个球体刚体、一个胶囊刚体、摆锤（距离约束）、铰链门（角度限制）、
玻璃触发区域（进入/离开时日志），角色走入触发区可观察检测结果。

`ow_water_demo`：瓷砖地面上的石砌水池，1000 粒子水柱落入池中，相机环绕观察水面高光；
每 0.6 秒在池心制造一次涟漪。池中角色可 WASD 移动、Space 上浮、Ctrl 下潜；ESC 退出。

`ow_shooter`（示例游戏）：第一人称物理射击场。左键发射无重力重球，把平台上的 6 个瓶子
全部撞倒；每倒一个 +100，全部击倒 +500。展示角色控制器、刚体、SPH 水池（浮力会托起
落水球并激起波纹）、音频、Lua 装饰脚本、ImGui HUD 与调试面板。

| 操作 | 效果 |
| --- | --- |
| 左键点击窗口 | 捕获鼠标 |
| 左键 | 发射重球（10 发弹药） |
| W / A / S / D | 移动（Shift 冲刺） |
| Space | 跳跃 |
| R | 重置回合 |
| F1 | 调试面板（初速/音量/重置） |
| F | Lua 提示日志 |
| ESC | 关闭面板 → 释放鼠标 → 退出 |

`ow_render_styles`：同一光照下的风格对比。左侧 NPR（Toon 色阶、阈值高光、边缘光），
右侧 PBR（GGX、metallic/roughness、程序化环境反射）、玻璃球；相机自动小幅摆动。ESC 退出。

`ow_model_viewer`：同场景展示 OBJ 环面、GLB 立方体、GLB Monkey、FBX Monkey。
`--model PATH` 可加载任意模型并自动居中/缩放到 3m 高；glTF/GLB 会按材质拆子网格、
加载 base color 贴图并应用静态骨骼蒙皮（MMD 物理刚体辅助网格自动跳过）。ESC 退出。

`ow_forest_demo`：源自作者的原型项目 `vulkan-atelier` 的地形与世界生成。700m 见方的确定性高度场
（中央森林谷地、北侧雪山、东侧湖泊、西侧草原与南侧峡谷）；约 2400 棵冷杉、340 块岩石、
上万簇草由固定种子散布后用 `MeshBatcher` 合并为静态批次（每批 1 个 draw）；
每棵树是独立实体，带高低模 LOD 链；地形用三层 splat 混合，植被顶点风摆。
场景颜色走 RGBA16F，接程序化天空、定向光阴影、HDR 环境光与 Bloom/ACES 后处理。
WASD 平移 / Q E 升降 / 方向键转向（按键后退出自动巡航）/ F1 面板 / ESC 退出。

`ow_gi_demo`：64³、32m 的场景 SDF 裁剪图跟随相机流送；屏幕空间 GI 在 SDF 里软光追，
带 4 级反弹与时间累积降噪。相机自动绕场景移动，可观察流送后光照连续。

`ow_virtual_world_demo`：5×5 分块（30m 间距）按距离流送，每块带地面 patch 和双塔，
挂载后按网格构建 cluster；GPU 逐簇剔除、SDF clipmap、屏幕 GI 与世界 GI 缓存全链路。
分块内带 Jolt 全形状与关节变体（Sphere/Capsule/ConvexHull/Compound +
Distance/Hinge/Slider/SixDof/SwingTwist），动态刚体按稳定 SDF ID 局部更新体积。

`--frames N` 自测额外验证：分块卸载/重载后物理体与稳定 ID 保持、多分块动态 SDF 与
全量重建逐位一致、GPU/CPU 可见簇与像素一致、主线程帧预算、验证层零错误。

`ow_tech_tour`：第一人称步行技术漫游，固定场景约 160 实体：北侧虚拟几何高塔
（中心球 + 48 cube，全部 GPU 逐簇剔除）、东侧 GI 回廊（彩色自发光柱照亮顶棚）、
西侧物理展示（27 箱堆叠 + 两个 Hinge 摆锤 + 动态球）、南侧材质球、外围 24 根实例化远景柱。

| 操作 | 效果 |
| --- | --- |
| 左键点击窗口 | 捕获鼠标 |
| W / A / S / D | 移动（Shift 冲刺） |
| Space | 跳跃 |
| 1 / 2 / 3 | 切换 GPU 逐簇剔除 / 屏幕 GI / 世界 GI |
| R | 回到出生点 |
| F1 | 开关面板并释放鼠标 |
| ESC | 退出 |

`--frames N` 自测断言：第一人称前进超过 4m（120 帧）、物理堆叠至少 20 个刚体落地、
地面簇 GPU 计数与 CPU 一致、SDF clipmap 应用到渲染器、动态 SDF 检测到物理体移动、
GI pass 与世界 GI 纹理已创建、验证层零错误。

`ow_terrain_demo`：高度图分块地形（EXR/8-bit 导入）+ LOD 与裙边，抖动网格植被与
风摆，静态 HeightField 碰撞。支持运行时笔刷编辑与脏区重建。

`ow_mmd_viewer --model <model.pmx> [--motion <motion.vmd>]`：MMD 模型查看器。按 PMX
内相对路径加载纹理，Toon 材质 + 屏幕空间固定宽度描边；面板列出前 16 个形态键滑条，
提供 VMD 时自动播放骨骼与形态键动画（可切回手动）。左键拖动旋转、滚轮缩放、空格
暂停、Esc 退出；`--spin` 缓慢自转，`--scale` 覆盖单位缩放（默认 0.08）。

示例都支持：

- `--frames N`：渲染 N 帧后自动退出（用于冒烟验证）
- `--no-validation`：关闭 Vulkan 验证层
- 退出码 0 表示验证层无错误，可直接用于自动化检查

示例资产在 `examples/assets/`，由 `tools/gen_assets.py` 程序化生成（可重复执行；
需要 Python 3 + Pillow，资产已随仓库提供，不必重跑）。

外部资产用 [资产管线](asset_pipeline.md) 处理：`ow_lodgen` 自动减面生成 LOD，
`tools/polyhaven_orm.py` 把 Poly Haven 的分离贴图合成 glTF ORM。

## 性能基线

```bash
./build/ow_bench_perf
```

输出场景遍历、组件查询、SPH 模拟步与 Surface Nets 重建的耗时。具体数值取决于 CPU、编译器与优化级别，以实际运行输出为准。
