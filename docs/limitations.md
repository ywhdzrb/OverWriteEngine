# 已知边界

当前实现的限制，不是 bug 清单。

- 模型加载：glTF/GLB/FBX 支持材质（base color/法线/ORM/自发光/AO）、贴图与骨骼动画；
  骨骼模型材质贴图与静态模型一致（glTF 外部 URI、GLB 内嵌 buffer_view，或 base64
  data URI 贴图）；glTF 支持多 skin（`SkeletalModel::skins_`，组件 `skin_index_`
  选择骨架/动画；单 skin 兼容主字段）；`.gltf` 的外部 `.bin` 需相对文件目录可访问
  （`.glb` 推荐）。FBX 用 `ufbx`，动画按栈烘焙；Blender 不导出 metallic，彩色粗糙度
  按打包 ORM 处理。glTF 静态网格支持 morph targets（逐顶点位置/法线增量），
  `Mesh`/`SkinnedMesh::setMorphWeights` 手动驱动并在 CPU 重算；glTF weights 动画
  可用 `loadGltfMorphClips` + `anim::MorphClip` + `anim::MorphPlayer` 采样，
  再把权重传给网格；
  FBX blend shapes 的多 keyframe 通道按 target_weight 分段插值
  （`setMorphChannelWeights`），超出权重轴两端夹到端点形状。
  MMD 的 PMX/VMD 经 `ow_plugin_mmd` 解析：SDEF 按 BDEF2 处理（球体参数不参与），
  IK、物理刚体/关节、显示帧不导入，非顶点形态键跳过；VMD 固定 30fps、忽略
  贝塞尔插值曲线，无关键帧的骨骼生成 rest 常量通道
- 渲染：三种着色模型共用同一套光照与透明管线；天空按方向采样 equirect HDRI，IBL 反射
  全局环境和 cube 探针都用 6 级 GGX 预过滤；CSM 默认覆盖 80m，
  远处不投影，阴影 pass 有 alpha test 与 LOD；点光/聚光最多 16 盏，可选 SDF 软阴影
  （近似，alpha 卡片不参与）；Toon 用
  inverted hull 几何描边，宽度是屏幕高度比例（`Material::outline_width_`，与
  相机距离无关，1080p 下 0.004 约 4px）；蒙皮单对象骨骼上限 1360（关节矩阵
  3x4 压缩上传，48 字节/骨骼，单个 64KB UBO 槽），Toon 蒙皮走独立 toon.frag
  管线；透明按包围盒中心从远到近排序，普通单物体、透明实例化
  区段与透明蒙皮统一参与排序（实例化组作为整体，组内近似降序）；普通透明网格
  按三角形中心逐三角排序，消除网格内部层内伪影（无固定索引上限，成本随三角形数
  增长，超大网格建议拆分）；透明实例化组/蒙皮仍按整体顺序，粒子在透明之后单独
  绘制（自身按距离排序）。
  虚拟几何阶段 1：
  CPU/GPU 逐簇视锥剔除 + HZB 遮挡 + 间接绘制；两条路径都支持按距离切换到
  meshoptimizer 生成的簇级简化索引（`setClusterLodDistance`，默认关闭；
  GPU 路径用 mesh 索引 + LOD 索引的组合索引缓冲）；远处整体简化的替代方案
  仍是 LOD 链；遮挡剔除的读写同步依赖单队列。反射来自全局 IBL 环境、手动捕获的 cube 探针，
  或 PBR 光滑/金属表面的 SDF 反射（屏幕外也能命中，命中点用梯度法线接收阳光；
  支持材质 albedo 纹理数组三平面采样（`albedo_layer_` + `setSdfReflectionTextures`）；
  `SceneSdfClipmap::setDevice` 后体积与层索引纹理自动上传，手动构建的体积
  仍用 `createSdfLayerTexture`；每实例 UV 缩放（`uv_scale_`，0..2.55）与法线
  贴图数组（`setSdfReflectionTextures` 的 normal_array，三平面斜率扰动）已支持，
  切线基逐三角形从顶点 UV 推导（编码进层纹理 B/A），UV 退化的三角形回退
  `SdfMeshInstance::tangent_` 参考切线；顶点格式没有显式切线属性，无法表达
  与 UV 不一致的自定义切线空间；体素层索引为 uint8
  （最多 255 层，实际数组层数由创建方/GPU 决定，16 层已验证）；屏幕内细节
  仍由 SSR 提供；
  粗糙度越高越依赖 IBL）；另有屏幕空间 SSR
  （上一帧、只有不透明物体进入深度，屏幕内命中；相机移动有轻微错位；
  miss 回退 IBL/SDF，显式 cube 探针优先），动态场景的探针需要重新捕获。
  粒子是 CPU 模拟 + 实例化 billboard，
  alpha 混合、按距离整体排序（单实例批次内），支持无限平面/球体碰撞（法向反弹与
  切向摩擦）与基于场景 SDF 的软粒子淡出（近似，非深度缓冲；alpha 卡片不参与）。
  粒子内部两个三角形共面，逐三角形排序不影响混合结果；粒子间按距离排序。
  深度缓冲软粒子用 `setParticleDepthTexture`（上一帧深度，0.5m 淡出半径），
  应用需提供双缓冲深度。TAA 支持可选的屏幕空间速度缓冲
  （`Renderer::renderVelocity` 覆盖不透明普通网格与蒙皮；蒙皮用当前骨架近似，
  速度使用关节槽 64..127，与场景/阴影 pass 的 0..63 完全隔离；主 pass 与速度
  各自上限 64，超出时主 pass 跳过部分蒙皮、速度只覆盖前 64 个；
  透明回退相机重投影），
  实例化对象逐实体绘制，大场景额外 pass 开销较高；速度深度测试需提供上一帧深度
  （`renderVelocity(..., previous_depth)`），不提供时重叠物体可能使用被遮挡物的
  速度；相机瞬移需要调用 reset()。地形是
  CPU 高度图分块 + 裙边 LOD，支持 EXR（半浮点）/8-bit 图像导入、单点与圆形笔刷
  编辑、revision 变更计数与脏区追踪（`dirtyChunks`/`buildDirtyChunks` 可只重建受影响
  分块）；静态 HeightField 碰撞由 `physics::createTerrainBody` 提供，修改高度后按
  脏区重建分块网格，物理刚体仍整张重建（Jolt HeightField 不支持部分更新）；
  `TerrainEditLayer` 提供叠加编辑（增量高度、应用/撤销/提交、快照恢复）；
  植被撒点是纯 CPU 抖动网格，支持高度/坡度密度曲线（ecotone）；`GpuGrass`
  单次实例化绘制交叉草叶（风摆/颜色渐变），顶点着色器支持视距与哈希密度剔除
  （`setCulling`）与单面低模 LOD（`setLeafLod`，远处去掉第二片 quad）；
  支持草叶贴图 alpha cutout（`setTexture`）与独立低模网格（`setLowMesh` +
  `setLowDistance`，远处整体换成低模顶点/索引，顶点着色器按实例距离分流，
  低模下不再叠加单面 LOD）；没有 GPU 生成/程序化草叶网格
- 网络：快照/输入编解码、快照增量（字段掩码 + 删除列表，出生/销毁用差分隐式表达）、
  插值缓冲、基础客户端预测/回滚重放（pending 默认上限 256）、服务器端延迟补偿回溯
  （`LagCompensation`，按 RTT+插值延迟回溯并插值快照变换，只回溯变换，命中盒/命中判定
  由应用提供）、可靠消息通道（累计 ack + 32 位窗口/重传/按序）和 UDP socket；
  实体所有权为服务器权威的纯数据表（`OwnershipTable`），复制相关性按距离 + 所有权过滤
  （`filterSnapshotForPeer`），带宽预算按优先级截断（`selectReplicationSnapshot`），
  `ReplicationRouter` 可为多客户端生成各自快照；出生/销毁事件由 `makeEntityEvents`
  生成（单包上限 100 条）；发送调度用 `ReplicationScheduler` 令牌桶（每 peer 预算/
  最小间隔），ack 跟踪与基线管理仍由应用/`ReliableChannel` 负责；
  可靠通道有 AIMD 拥塞控制（初始/最大窗口、超时减半）与 RTT 估计，payload ≤1024B；
  `DatagramCipher` + `EncryptedTransport` 提供加密接缝，引擎不内置密码学算法，
  密钥协商/重放防护由应用实现；缺口重试耗尽的失败语义需要重建通道/重新同步；
  sequence 与 tick 均为 32 位不回绕，
  快照实体上限 1488（一包不超过 IPv4 UDP 65507 字节）；提供
  `net::fragmentMessage` / `FragmentReassembler` 做 MTU 分片与乱序重组
  （重复/冲突/缺片处理，不做自动重传，可靠性由传输层负责），Linux/POSIX 实现。
- GI：SDF 是场景网格的近似表示，体素存单色 albedo 与可选材质层索引；alpha cutoff/BLEND 材质（树叶、玻璃）
  不进入 SDF，避免树冠被体素化成实心球；软光追是有限步进，不是精确路径追踪；
  clipmap 跟随相机，相机瞬移会导致历史权重快速复位（视觉上短暂变亮）。世界 GI 缓存固定
  默认 128×64×128m、64³（`setWorldGiBounds` 可配范围与 16..128 分辨率），
  包围盒外没有间接光；体素按帧槽轮转有数帧延迟，只在屏幕 GI 接近 0
  时作为回退（强度减半），不能替代单帧实时光照；缓存只写入当前相机可见的表面，
  从未进入视锥的物体由 SDF 反照率 × 环境色补光（近似底色，不是真实 GI；
  进入视锥后由真实写入覆盖）
- 物理：支持多个独立 `World`（各自 PhysicsSystem/JobSystem，可分别从不同线程 step）；单个
  `World` 的公开接口限主线程，`BodyId` 带 World 标签，跨 World/失效句柄是安全无操作；
  约束锚点在创建时按世界坐标固定，之后不随实体移动；角色控制器与刚体系统独立更新
  （不参与刚体间碰撞响应）
- 水体：纯 CPU SPH/PBF（1000 粒子级），与动态刚体有浮力/阻尼/入水扰动；
  `Character` 提供 `setGravityScale`/`setVerticalVelocity`，配合 `Water::isUnderwater`
  可在应用层实现游泳/浮力；water_demo 已接入角色（WASD 移动、Space 上浮、Ctrl 下潜）；
  水面网格每 2 个固定子步重建一次；Water 组件参数参与场景序列化（粒子不保存，
  加载后由调用方 `resetParticles`/`initializeWater` 重建）
- 纹理：默认 2K 上限 + CPU box 降采样（sRGB 在线性空间平均）；BC7 已接入
  （`setCompressionEnabled`，CPU 编码 + 多 mip 上传），编码在主线程同步执行，
  2K 图逐块压缩会明显拉长加载时间；EXR 由 tinyexr 解码为线性 `Rgba16Float`
  （法线 EXR 按 `[-1,1]` 映射到 `[0,1]`），半浮点纹理不参与 BC7 和 2K 降采样；
  KTX2 容器支持 BC7/RGBA8/RGBA16F 的 2D 单层、2D 数组（含 BC7）与 cube/3D，
  Zstd 超压缩读取已支持（编码不压缩，单级解压上限 512MB）；Basis 超压缩
  （ETC1S/UASTC）经 vendored Basis Universal 转码为 RGBA8，只支持 2D 单图，
  转码后不保留压缩格式（显存按 RGBA8 计）；
  2D 单层与 2D 数组保留文件 mip 链（未压缩与 BC7）；整个文件先读入内存再解码，
  峰值约为文件大小的 2 倍；HDR 超过
  4K 会降采样。分块流送每上传一张贴图主动让出
  一次，但单张 2K 贴图的 CPU/GPU 上传仍可能超过 2ms 预算，极端 8K 贴图仍需离线降采样
- LOD：alpha 卡片模式按 island 面积整块丢弃叶片；更远距离可用 billboard impostor，
  但 impostor 贴图需要外部工具生成，billboard 不投影、不参与 SDF；QEM 对非均匀密度
  网格的比例控制是近似的
- 场景序列化保存组件数据；匿名基础网格/材质（无资产名）内嵌几何与常用材质参数，
  加载后由带 Device 的 resolveSceneAssets 重建；子网格、LOD 链与 create/createSolid 纹理可内嵌，
  PNG/JPG/EXR 保留 CPU 像素，KTX2/BC7 保留原始层级，均可内嵌
- 脚本只绑定最小设施（场景/输入/日志/资产挂接），支持文件 mtime 热重载（重载会先移除该
  脚本旧回调，失败不回滚全局状态）；沙箱禁用
  io/os/debug/package/coroutine/dofile/loadfile/require/load/print/warn/
  collectgarbage/string.dump，并拒绝 __gc 终结器；单次执行指令预算默认 100 万，
  pcall 捕获预算错误也会被宿主判失败；指令预算只限制 VM 指令，Lua 分配器另有
  单次分配上限（默认 64MiB，`setMaxAllocationSize` 可调/0 关闭）与可选堆内存预算
  （默认不限，只覆盖 Lua 堆，不含宿主 C++ 分配），
  count hook 对纯 Lua 紧循环约 2 倍开销
- 编辑器只做单场景编辑：支持父子层级（父级下拉、实体列表拖拽设置父级、世界矩阵
  叠加、序列化保存），父级变更可撤销/重做；实体列表支持树形缩进与折叠，右键可选中
  整棵子树（根为主选中）；支持空白处拖拽矩形框选（Shift 追加，隐藏/相机后方实体
  不参与）；批量变换会过滤掉“祖先也在选中集合”的实体（`selectionRoots`），
  父子同时选中时只变换根；支持运行时导入外部模型
  （OBJ/GLTF/GLB/FBX 静态网格，
  按子网格注册资产并实例化），导入的运行时资产不写入场景持久化（重启后需重新导入）；
  支持对最近导入的模型重导入（同一落点重建实体，旧资产保留在资产表）；
  gizmo 支持世界/局部轴切换（局部轴随实体旋转），
  撤销栈带重做按钮与快捷键。
- 网格导航插件是静态烘焙的格子 A*（向下射线取地面、双层球体净空、8 邻接禁切角、
  视线平滑），支持 `setBlocked` 标记动态阻挡（不重烘焙，A*/平滑即时生效）；
  几何变化后仍需重新 `build`；网格尺寸受 `max_nodes_` 限制
- 多边形导航插件（`nav_mesh`）以三角形为单元，共享边自动邻接，支持分块
  `addChunk`/`removeChunk` 流式加载与跨块寻路；A* 后接漏斗与视线拉直。
  三角形按 Hertel-Mehlhorn 合并为凸多边形（合并后单元数少于三角形数）；
  `walkableTriangles` 提供坡度/高度过滤；动态障碍需重建分块或自行剔除三角形
- GPU 深度排序插件是单 workgroup bitonic sort（≤2048 元素，补零到 2 的幂；16KB shared memory 为 Vulkan 保底下限），
  `GpuTransparentSorter` 通过 `Renderer::setTransparentSorter` 接入透明单元排序；
  同步提交会等待 GPU，透明单元多于 2048 或非有限距离时回退 CPU；粒子排序不走该接口
- 光追插件是 CPU 路径追踪（中位数 BVH + 太阳直射阴影 + 余弦半球弹射 + 渐进累积），
  只取网格基础色，不采样贴图/法线/ORM，不处理蒙皮/粒子/透明；几何变化后需手动
  `build` 重建 BVH；默认输出 RGBA8 色调映射预览，`linear_output_` 输出 Rgba16Float
  线性辐射度，可作为屏幕空间 GI 传给 `Renderer::setGiTexture`（相机视角需与主渲染
  一致）。RHI 另提供硬件光追最小接口（BLAS/TLAS + compute ray query，只支持静态
  三角形、`update` 同步重建）；太阳阴影经 `RtShadowPass` + `setShadowMaskTexture`
  接入渲染器（3 次抖动射线、不含蒙皮/透明/虚拟几何），CPU 光追插件仍用于离线预览
- WebView 插件依赖系统 `webkit2gtk-4.1`（GTK3），未安装时插件不构建；
  WebKit 在独立共享 GTK 线程运行，Wayland 下强制禁用 DMABUF 渲染器（否则线程内
  GBM 分配失败）；页面按快照刷新（默认 10fps，可调 16ms-5s），每次上传纹理
  `updateTexture` 会等待 GPU 空闲；提供点击注入（`elementFromPoint().click()`）、
  键盘按下/抬起注入（`KeyboardEvent`，key/code 限 ASCII 标识符）、滚轮注入
  （`WheelEvent` + `window.scrollBy`）、鼠标拖拽序列（合成的 pointer/mouse 事件，
  不触发原生 HTML5 拖放）与合成 IME 预编辑事件（`compositionstart/update/end`）；
  系统输入法事件经 `Window::setTextInputEnabled` + `Input::textEditing/textInput`
  接收，应用可转发给 `imeCompose`；候选窗位置用 `Window::setTextInputArea`
  指定（应用把页面内光标位置映射成窗口矩形），WebView 本身不计算页面光标坐标；
  每个视图独立 WebKitWebContext 以便销毁时清理
- GPU 测试不能并发跑（同一块卡）；大规模实体测试默认 6 万-100 万级，耗时几十秒到几分钟
- 2D：SpriteBatch 多纹理按层排序后相邻同纹理合批，纹理切换拆成多次实例化绘制；
  裁剪为每批一个世界坐标矩形，
  嵌套裁剪用多次 `begin`/`end`；`SpriteAnimation` 提供帧序列采样（循环/单次）；
  图集打包见 `tools/sprite_atlas.py`（Pillow，输出 PNG + JSON）；
  字体用 stb_truetype 烘焙 ASCII 与构造时指定的额外字符，文本绘制复用 SpriteBatch；
  UI 提供 Panel/Image/Label/Button/Slider/TextField 保留模式控件树、绝对定位、
  指针路由与键盘焦点（Tab 循环/Enter 激活/方向键调滑杆/文本输入）、ScrollView
  滚轮容器与 ListView 虚拟化列表、TextField 多行编辑；多行文本不自动滚动，
  Label 按字符换行
