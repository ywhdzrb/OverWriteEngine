# 变更记录

版本遵循语义化版本。`0.1.x` 不承诺 API/ABI 稳定，升级前阅读
[docs/migration](docs/migration/README.md)。

## [未发布]

- 后处理：`PostProcess` 增加二次元向调色（Uchimura/GT tonemap + 保色相混合、前段对比/饱和、
  暗部/高光染色、色差、dither、暗角强度可调），并提供 `compositeTo(RenderTarget&)`
  离屏合成，用于截图/photo mode；旧参数默认值保持原观感。
- NPR：`toon.frag` 增加距离雾、`toon_steps_ < 0.5` 的 unlit 分支（眼睛/口内/脸部辅助）与点光；
  `toon_outline.frag` 描边颜色改为暖棕。
- UI：修正 `Font::drawText` 字形 V 朝向（精灵 UV 约定与 stb 字形行序相反，之前文字上下颠倒）。

## [0.1.0] - 2026-12-11

首个公开版本。

### 引擎

- Vulkan 1.3 RHI：动态渲染、离屏/计算、硬件光追最小接口（BLAS/TLAS + ray query）。
- 渲染：PBR/Toon、16 盏点光/聚光、CSM、IBL/探针、SSR、TAA、Bloom/ACES、
  透明逐三角排序（无固定索引上限）、实例化、GPU 蒙皮、cluster 剔除与 HZB、SDF GI。
- 场景与资产：实体层级、JSON 场景、OBJ/glTF/FBX、KTX2/BC7、自动 LOD、异步加载与
  热重载、分块流送；glTF 支持内嵌 data URI 的 buffer 与贴图；KTX2 未压缩 2D 保留
  文件 mip 链；KTX2 BC7 2D 数组支持多 mip 与 sampler2DArray 采样；匿名网格/材质、子网格、LOD 链与 create/createSolid/load 纹理（含 KTX2/BC7 原始层级）可内嵌场景 JSON 并在加载后重建；网络快照支持 MTU 分片与乱序重组。
- 模型：glTF 静态/蒙皮网格导入 morph targets，`Mesh`/`SkinnedMesh::setMorphWeights` 手动驱动（CPU 重算 + GPU 更新）；glTF weights 动画可解析为 `MorphClip` 采样；FBX blend shapes（Blender shape key）导入为形态键；骨骼弹簧求解器（`anim::BoneSpring`）用于头发/裙摆/尾巴次级动画。
- 网络：`DatagramCipher` 可插拔数据报加密接缝与 `EncryptedTransport`（容量检查、
  坏包拒绝计数）；引擎不内置密码学算法。
- UI：键盘焦点与 Tab 导航，Enter/Space 激活按钮，左右键调整焦点滑杆，
  点击可聚焦控件自动接管焦点；`ui::TextField` 单行文本输入（系统输入法
  预编辑/提交、UTF-8 光标与退格、回车提交，多行模式 Enter 换行/上下行移动）；
  `ui::ScrollView` 滚轮滚动、
  裁剪与滚动条；`ui::ListView` 固定项高虚拟化列表（只绘制可见项、点击选择）；
  嵌套滚动容器裁剪与父级求交。
- 编辑器：`editor::selectionRoots` 过滤父子同时选中时的重复批量变换；
  框选（`editor::boxSelect` 世界原点投影 + 示例拖拽矩形），隐藏实体与
  相机后方实体不参与，Shift 追加选择。
- 渲染：深度缓冲软粒子 `Renderer::setParticleDepthTexture`（上一帧深度，
  0.5m 线性淡出，set21），消除粒子与不透明几何交界硬边。
- 纹理：KTX2 Basis 超压缩（ETC1S/UASTC）经 vendored Basis Universal 转码为
  RGBA8（2D 单图，块对齐 padding 裁剪）。
- 植被：`GpuGrass` 实例化草渲染（交叉草叶、顶点风摆、高度渐变、视距/哈希
  密度剔除、单面低模 LOD、草叶贴图 alpha cutout、独立低模网格按距离切换，
  主网格与低模两次 draw 共用实例缓冲）。
- 插件：MMD 导入（`ow_plugin_mmd`）：PMX 2.0/2.1 顶点/材质/骨骼/顶点形态键与
  VMD 2.0 骨骼/形态键轨道解析，转换为 `gfx::SkeletalModel`、
  `anim::AnimationClip`、`anim::MorphClip`；左手系镜像、骨架拓扑排序、
  BDEF1/2/4/QDEF/SDEF 权重。
- 示例：`ow_mmd_viewer` 查看 PMX 模型（可选 VMD 动作）：Toon 渲染、纹理加载、
  形态键滑条、轨道相机。
- 蒙皮：关节容量从 256 提升到 1360 骨骼（矩阵按 3x4 压缩上传，64KB UBO 槽），
  蒙皮 Toon 使用独立 toon.frag 管线（修复 Toon 材质被地形 splat 分支误判发白）。
- 渲染：Toon 几何描边改为屏幕空间固定宽度（`Material::outline_width_`，
  屏幕高度比例，默认 0.004 ≈ 1080p 4px），不再随相机距离近粗远细。
- 示例：MMD 查看器相机绑定窗口宽高比（窗口拉伸不再改变模型比例），
  描边宽度按 PMX 材质的 edge size 映射。
- 渲染：虚拟几何簇级简化索引（`buildMeshClusters` 可选 `lod_indices`，
  meshoptimizer 逐簇生成；`Renderer::setClusterLodDistance` 在 CPU 逐簇与
  GPU compute 剔除路径都按相机距离切换，GPU 路径使用 mesh 索引 + LOD 索引
  的组合索引缓冲）。
- 渲染：SDF 反射法线贴图数组（`setSdfReflectionTextures` 第三个参数，
  三平面切线斜率扰动命中法线，set24）；切线基逐三角形从顶点 UV 推导
  （`SdfTriangle::tangent_`，编码进层纹理 B/A；UV 退化三角形回退
  `SdfMeshInstance::tangent_`，旧体积回退任意基）。

- 渲染：SDF 反射每实例 UV 缩放（`SdfMeshInstance::uv_scale_`，编码进层纹理
  G 通道，默认 0.25 = 4m 平铺）。
- 渲染：SDF 反射材质层上限从文档的 8 放宽到 uint8 实际范围（16 层数组测试）。
- 渲染：`SceneSdfClipmap::setDevice` 后自动上传体积纹理与 SDF 层索引纹理
  （`volumeTexture()`/`layerTexture()`），可直接接 `setSceneSdf`/
  `setSdfReflectionTextures`。
- 渲染：世界 GI 未初始化体素补光（`gi_world_fill`，SDF 反照率 × 环境色），
  屏外物体返回相机后不再全黑。
- 渲染：纹理化 SDF 反射：`SdfMeshInstance::albedo_layer_` + 体素层索引纹理
  （`createSdfLayerTexture`）+ `Renderer::setSdfReflectionTextures`，反射命中点
  三平面采样材质 albedo 数组（最多 8 层，set22/23）。
- 渲染：`renderVelocity` 支持传入上一帧深度开启深度测试，被遮挡物体不写速度
  （不传时保持旧行为）。
- 渲染：蒙皮速度关节槽扩到 64..127，与场景/阴影 pass（0..63）完全隔离，
  不再在场景蒙皮超过 32 个时互相覆盖。
- 渲染：`GiPass::setWorldGiBounds` 可配置世界 GI 缓存包围盒与分辨率（16..128），
  重建 3D 纹理并按新范围驱动体素写入。
- 植被：`VegetationScatterConfig::height_density_/slope_density_` 密度曲线
  （ecotone，按高度/坡度线性调制保留概率，支持乱序关键点）。
- 地形：`TerrainEditLayer` 叠加编辑层（逐采样增量高度、笔刷叠加、
  apply/revert/commit、快照恢复）。
- 导航：多边形 NavMesh 插件（`nav_mesh`，Hertel-Mehlhorn 凸多边形合并 +
  T-junction 对齐 + 共享边邻接 + A*/漏斗/视线拉直 + 分块流式 +
  `walkableTriangles` 坡度/高度过滤）。
- 网络：`ReplicationScheduler` 每 peer 令牌桶发送调度（字节预算、突发容量、
  最小发送间隔），`canSend`/`trySend`/`resetPeer`。
- 渲染：硬件光追太阳阴影 `RtShadowPass`（BLAS/TLAS + ray query，深度重建，
  屏幕空间遮罩）与 `Renderer::setShadowMaskTexture`（set20，与 CSM 相乘）。
- 光追插件：`linear_output_` 输出 Rgba16Float 线性辐射度，可接
  `Renderer::setGiTexture` 参与主渲染间接光；修复多次累积的双重平均导致亮度低估。
- 模型：FBX morpher 多 keyframe 通道按 `target_weight` 分段插值
  （`MorphTarget::channel_`、`Mesh/SkinnedMesh::setMorphChannelWeights`）；
  `anim::MorphPlayer` 提供权重剪辑的播放/循环/采样。
- 渲染：SDF 镜面反射命中点用梯度法线做定向光照（原来固定太阳系数），
  反射表面有几何明暗变化。
- 输入：`Window::setTextInputArea` 设置系统输入法候选窗区域（页面内光标映射后
  候选窗可跟随 WebView 输入控件）。
- 输入：`Window::setTextInputEnabled` 接收系统输入法事件（`TextInput`/`TextEditing`），
  `Input::textInput/textEditing/editingStart/editingLength` 暴露预编辑与提交状态。
- 2D UI：`gfx::Font`（stb_truetype 烘焙图集）、`gfx::drawText`、`ui::Element` 控件树
  （Panel/Image/Label/Button/Slider）、指针捕获与命中路由。
- 透明排序：`Renderer::setTransparentSorter` 可替换单元排序，gpu_sort 插件的
  `GpuTransparentSorter` 接入；RHI 新增 `Device::submitCompute`（帧外独立提交，
  不呈现）。
- 物理、动画（含骨骼弹簧）、音频、Lua 脚本（含单次分配上限）、网络同步、角色游泳控制（重力缩放/垂直速度）与
  水下查询、2D SpriteBatch（正交相机、图集、层级、旋转、裁剪、多纹理分段绘制）、
  精灵帧动画与图集打包工具。
- 编辑器示例：gizmo、多选、子树多选、撤销、资源浏览器、运行时模型导入与重导入、
  层级撤销、层级树展开/折叠、场景存读。

### 发行

- SDK 共享库安装与 `find_package`。
- `blank`、`first_person`、`2d` 三个模板，支持源码树外构建。
- 插件 SDK 独立打包。
- 163 项自动化测试。
