# 图形设施

[API 索引](README.md) · 上一篇：[RHI](rhi.md) · 下一篇：[场景](scene.md)

窗口、相机、纹理、网格、材质、渲染器、后处理、SDF/GI、流送全在这篇。内容多，按小节查。

## 平台、窗口、相机

头文件：`ow/gfx/platform.hpp`、`ow/gfx/window.hpp`、`ow/gfx/camera.hpp`

```cpp
ow::gfx::Platform platform;
ow::gfx::Window window("demo", 1280, 720);
ow::gfx::Camera camera;
camera.setPerspective(60.0f, 0.1f, 1000.0f);
camera.bindToWindow(window);
camera.setPosition({0, 2, 5});
camera.setTarget({0, 1, 0});
```

`Platform` 管理 SDL 视频子系统，并提供创建 Vulkan 实例所需扩展（`vulkanInstanceExtensions()`）。

`Window`：

| 接口 | 说明 |
| --- | --- |
| `pollEvent(WindowEvent&)` | 逐条消费；返回 false 表示队列空 |
| `closeRequested()` / `requestClose()` | 退出标志 |
| `pixelWidth/Height` | 绘制尺寸（高 DPI 与逻辑尺寸不同，最小化时为 0） |
| `logicalWidth/Height` | 鼠标坐标使用的逻辑尺寸，最小化时为 0 |
| `setRelativeMouseMode(bool)` | 隐藏光标，鼠标给相对位移；FPS 视角用 |
| `nativeHandle()` | `SDL_Window*`，交给 RHI 建 surface |
| `setEventSink(fn)` | 原始 SDL 事件回调，调试 UI 用；必须在窗口销毁前清除 |
| `setTextInputArea(x,y,w,h,cursor)` | 系统输入法候选窗定位区域（窗口坐标）；宽高 <= 0 清除 |

`WindowEvent::Type`：`QuitRequested / Resized / KeyDown / KeyUp / MouseMoved / MouseButtonDown / MouseButtonUp / MouseWheel / TextInput / TextEditing`。键盘事件用 SDL scancode，鼠标键 1=左 2=中 3=右。

`setTextInputEnabled(true)` 后接收系统输入法事件：`TextInput` 的 `text_` 是提交的 UTF-8 文本，`TextEditing` 的 `text_` 是预编辑文本（空串表示结束），`edit_start_/edit_length_` 为光标与选中范围。SDL 默认不接收文本输入；开启会激活系统输入法，部分平台可能吞掉按键，只在需要文本输入时开启。

`Camera` 默认透视 60°、近平面 0.1、远平面 1000。绑定窗口后宽高比自动跟着窗口走；未绑定时用 `setAspectRatio` 的备用值。视图矩阵右手系、深度 0..1，`GLM_FORCE_DEPTH_ZERO_TO_ONE` 由 CMake 注入。

2D 用 `setOrthographic(view_height, aspect)` 切到正交投影：世界 `(0,0)` 在屏幕中心，`+Y` 向上，宽度由宽高比推导。之后调用 `setPerspective` 可切回透视。

## 2D 精灵批处理

头文件：`ow/gfx/sprite_batch.hpp`。整批使用一张图集，按 `layer_` 稳定排序后一次实例化绘制。

```cpp
ow::gfx::SpriteBatch batch(device, OW_SHADER_DIR);  // 默认容量 4096
ow::gfx::Camera camera;
camera.setOrthographic(10.0f, 16.0f / 9.0f);
camera.bindToWindow(window);

batch.begin(commands, camera, atlas_texture);
ow::gfx::Sprite sprite;
sprite.position_ = {0.0f, 0.0f};
sprite.size_ = {2.0f, 2.0f};
sprite.anchor_ = {0.5f, 0.5f};          // 0..1，默认中心
sprite.rotation_ = 0.3f;                // 弧度，逆时针
sprite.layer_ = 1;                      // 小的先画
sprite.uv_ = {0.0f, 0.0f, 0.5f, 0.5f};  // 图集子矩形
sprite.color_ = {1.0f, 1.0f, 1.0f, 0.8f};
batch.draw(sprite);                       // 使用 begin 时的默认纹理
batch.draw(sprite, other_atlas);          // 可选：覆盖纹理
batch.setClipRect(glm::vec4{-1.0f, -1.0f, 2.0f, 2.0f});  // 可选：世界坐标裁剪
batch.end();
```

`SpriteBatch` 使用 alpha 混合、关闭深度测试与背面剔除，必须在当前渲染 pass 内录制。`begin` 提供一个默认纹理；`draw(sprite, texture)` 可以覆盖。按 `layer` 稳定排序后，相邻同纹理精灵合批，纹理切换会拆成多次实例化绘制，层序保持不变。`setClipRect(x, y, width, height)` 按世界坐标裁剪，宽或高 <= 0 关闭；每批一个裁剪矩形，嵌套裁剪拆成多次 `begin`/`end`。绘制到离屏目标时构造参数要传与附件一致的 `color_format` 和 `sample_count`（交换链默认 0，即跟随交换链）。

| 接口 | 说明 |
| --- | --- |
| `begin(commands, camera, texture)` | 开始一批，记录投影与纹理 |
| `draw(sprite)` | 加入精灵，超过容量抛异常 |
| `end()` | 排序、上传实例、提交一次绘制 |
| `spriteCount()` / `capacity()` | 当前数量与容量 |

### 2D 精灵动画

头文件 `ow/gfx/sprite_animation.hpp`，纯 CPU 帧序列采样：

```cpp
ow::gfx::SpriteAnimation animation({
    {.uv_ = {0.0f, 0.0f, 0.25f, 1.0f}, .duration_ = 0.1f},
    {.uv_ = {0.25f, 0.0f, 0.5f, 1.0f}, .duration_ = 0.1f},
}, true);  // true = 循环

ow::gfx::Sprite sprite;
sprite.uv_ = animation.uv(elapsed_seconds);
```

`frameIndex`/`frame`/`uv` 按时间采样：负时间按第一帧，循环取模，单次夹紧末帧。空帧序列或非正时长抛 `std::invalid_argument`。

## 纹理

头文件：`ow/gfx/texture.hpp`

```cpp
auto albedo = ow::gfx::Texture::load(device, "assets/tiles.png", true);
auto white  = ow::gfx::Texture::createSolid(device, {1, 1, 1, 1});
```

| 工厂 | 说明 |
| --- | --- |
| `load(device, path, srgb=true, normal_map=false)` | stb 支持的格式 + EXR（tinyexr）；失败抛 `runtime_error` |
| `createSolid(device, color, srgb=true)` | 单色纹理 |
| `create(device, pixels, w, h, srgb=true, anisotropy=8, format=Rgba8Unorm)` | 从 RGBA8 或 Rgba16Float 像素创建，异步加载回调里用 |
| `createCompressed(device, pixels, w, h, srgb, perceptual)` | CPU 生成完整 mip 链并逐级 BC7 压缩，上传多 mip |

`rhiTexture()` 拿底层纹理，`size()` 拿尺寸。颜色贴图 `srgb=true`，法线/AO/ORM 用 `false`。纹理随 `shared_ptr` 共享，必须在 Device 之前析构。

EXR：`load` 按文件魔数识别 OpenEXR，解码为线性 `Rgba16Float`（半浮点，不参与 BC7 和 2K 降采样）。法线 EXR 需传 `normal_map=true`，解码时把 `[-1,1]` 映射到 `[0,1]`，与 PNG 法线的 shader 编码一致；模型加载路径会自动对 `normalTexture` 这么做。

显存控制：`Texture::setMaxDimension(2048)` 设置 2D 纹理上限（默认 2048），超出的贴图在 CPU 做 box 降采样，4K 贴图的显存/带宽降为 1/4；`0` 表示不限制。模型贴图默认 8x 各向异性过滤，采样器状态可在 `rhi::TextureDesc` 的 `address_u_/v_/w_` 与 `anisotropy_` 里覆盖。

BC7：`Texture::setCompressionEnabled(true)` 后，`Texture::create/load` 对 >=1024 的 2D 纹理自动走 `createCompressed`；也可以显式调用。BC7 块是 16 字节/4x4，完整 mip 链由 CPU 生成后通过 `TextureDesc::mips_` 上传。sRGB 颜色用 `Bc7Srgb`，法线/ORM 用 `Bc7Unorm`；BC7 编码 CPU 成本较高，建议在异步/流送阶段开启。

KTX2：`load` 按扩展名识别 `.ktx2`，底层编解码在 `ow/gfx/ktx2.hpp`（`decodeKtx2`/`encodeKtx2`，纯 CPU，可独立用于离线工具）。支持 BC7（UNORM/SRGB，多 mip 直传）、RGBA8（UNORM/SRGB）、RGBA16F 的 2D 单层文件，以及 2D 数组（layerCount>0，含 BC7）、cube（faceCount=6，六面连续）与 3D（pixelDepth>0，depth 逐级减半）；BC7 的数组/cube/3D 也支持 mip 链；读取支持 Zstd 超压缩（scheme=2，构建时找到 libzstd 时启用，每级独立帧，单级解压上限 512MB），编码始终写无压缩。文件里的 vkFormat 决定线性/sRGB，此时 `load` 的 `srgb`/`normal_map` 参数被忽略。2D 单层与 2D 数组保留文件 mip 链（未压缩与 BC7）；KTX2 不受 `setMaxDimension` 降采样。Basis 超压缩（ETC1S/UASTC）由 vendored Basis Universal `ktx2_transcoder` 转码为 RGBA8（只支持 2D 单图，块对齐 padding 会按原始尺寸裁剪，显存按 RGBA8 计）；转码失败抛 `runtime_error`。

## 网格

头文件：`ow/gfx/mesh.hpp`

顶点格式固定 44 字节：位置、法线、UV、顶点色。

```cpp
auto cube = ow::gfx::Mesh::createCube(device);
auto model = ow::gfx::Mesh::load(device, "assets/model.fbx");
```

| 工厂 | 说明 |
| --- | --- |
| `createTriangle/createCube` | 内置调试几何 |
| `createCheckerboard(device, size, cells)` | y=0 棋盘地面 |
| `createPlane(device, size)` | y=0 单色平面，配合材质贴图 |
| `createSphere(device, radius, segments, rings)` | UV 球 |
| `loadObj(device, path)` | OBJ |
| `load(device, path)` | 按扩展名分发 OBJ/glTF/GLB/FBX |
| `createDynamic(device, vertices, indices)` | 顶点每帧可改，顶点数固定 |
| `createDynamicGeometry(device, max_vertices, max_indices)` | 等值面提取用，数量每帧可变 |
| `createStreamed(device, max_vertices, max_indices)` | 分帧上传，`finalizeStreamed` 前不绘制 |
| `createStreamed(device, pool, max_vertices, max_indices)` | 从 `StreamedMeshPool` 借缓冲 |

实例方法：`updateVertices`、`updateGeometry`、`uploadVertexRange`、`uploadIndexRange`、`finalizeStreamed`、`vertexBuffer/indexBuffer/indexCount`、`boundsCenter/boundsRadius`、`cpuVertices/cpuIndices`、`revision()`。

`revision()` 在内容变化时递增，SDF clipmap 用它判断同一指针下数据是否变了。

### 形态键

glTF primitive 的 morph targets 与 FBX blend shapes（Blender shape key 导出）导入为 `MorphTarget`（逐顶点位置/法线增量）。静态网格的 FBX 增量会乘节点世界矩阵；骨骼网格的增量保持绑定空间，由 GPU 蒙皮随关节变换。带形态键的 Mesh 构造时自动使用动态顶点缓冲：

```cpp
std::vector<ow::gfx::MorphTarget> targets = /* 与顶点数等长 */;
auto mesh = std::make_shared<ow::gfx::Mesh>(device, vertices, indices, targets);
mesh->setMorphWeights({0.5f, 1.0f});
```

`setMorphWeights` 按 `base + Σ weight × delta` 在 CPU 重算位置/法线并上传 GPU；权重可为任意有限值，缺省目标按 0。静态 `Mesh` 与 `SkinnedMesh` 都支持（蒙皮网格保留每顶点关节/权重）。

FBX morpher 的多 keyframe 通道用 `MorphTarget::channel_`（同值归组）与 `target_weight_`（权重轴位置）表达；`setMorphChannelWeights` 按通道权重在相邻形状之间线性插值，超出权重轴两端时夹到端点形状。`setMorphWeights` 仍是逐 target 直接叠加，两个接口不要混用同一组目标。

glTF weights 动画用 `loadGltfMorphClips` 解析为 `MorphClipBinding`（节点名/索引、目标数、`anim::MorphClip`），每帧采样后传给 `setMorphWeights`。

FBX 一个 blend channel 对应一个形状；多 keyframe 通道（通道内带多个目标形状）取目标权重最高的形状，通道内插值不在支持范围。

## 材质

头文件：`ow/gfx/material.hpp`

```cpp
auto mat = std::make_shared<ow::gfx::Material>();
mat->albedo_ = albedo;
mat->base_color_ = {1.0f, 0.8f, 0.6f};
mat->metallic_ = 0.0f;
mat->roughness_ = 0.6f;
mat->shading_ = ow::gfx::ShadingModel::Pbr;
```

`Material` 是纯数据，创建后只读；要改参数就换一个新材质（渲染器不缓存状态）。

| 字段 | 默认 | 说明 |
| --- | --- | --- |
| `albedo_ / normal_ / metallic_roughness_ / occlusion_` | 空 | 贴图 |
| `base_color_` | 白 | 乘在贴图和顶点色上 |
| `alpha_` | 1 | `< 1` 走透明 pass |
| `specular_` / `shininess_` | 0.35 / 48 | Lambert 高光 |
| `uv_scale_` | 1 | 平铺倍数 |
| `double_sided_` | true | 透明体是否双面 |
| `alpha_cutoff_` | 0 | `> 0` 时启用 alpha test（glTF MASK） |
| `reflectivity_` | 1 | 环境反射强度 |
| `shading_` | Lambert | `Lambert / Pbr / Toon` |
| `metallic_ / roughness_ / ao_` | 0 / 0.5 / 1 | PBR 参数 |
| `wind_strength_` | 0 | 顶点风摆强度（Lambert/PBR/Toon 顶点阶段生效） |
| `terrain_splat_` | false | 开启三层地形混合 |
| `layer1_ / layer2_ / splat_map_` | 空 | splat 纹理；R/G 是两层权重 |
| `emissive_` | 空 | 自发光贴图，直接加到光照结果 |
| `emissive_factor_` | (1,1,1) | 乘在 `emissive_` 上的线性 HDR 因子（glTF emissiveFactor × strength） |
| `emission_` | (0,0,0) | 无贴图时的自发光颜色，同时作为 SDF/GI 的代表色 |
| `rim_ / toon_steps_` | 0.6 / 3 | Toon 边缘光与色阶数 |
| `outline_width_` | 0.004 | Toon 几何描边宽度（屏幕高度比例，与相机距离无关；1080p 下约 4px） |

`transparent()` 返回 `alpha_ < 0.999`。

Toon 材质的几何描边是 inverted hull：先画沿法线外扩的深色外壳，本体随后覆盖内部。
外扩在裁剪空间按屏幕方向偏移（`outline_width_ × clip.w`），描边像素宽度不随相机距离
变化；MMD 的 edge size 可映射到该值。

## 网格组件

```cpp
auto& comp = entity->add<ow::gfx::MeshComponent>(mesh, material, "hero", "hero_mat");
```

| 字段 | 说明 |
| --- | --- |
| `mesh_` / `material_` | 共享网格与材质；材质可空（用默认材质） |
| `submeshes_` | 按 primitive 拆分，非空时优先于 `mesh_`，渲染和 SDF 按子网格展开 |
| `lod_meshes_` / `lod_max_distances_` / `lod_asset_names_` | LOD 链，距离严格递增 |
| `clusters_` | 虚拟几何 cluster，与 LOD 互斥，优先级更高 |
| `cluster_lod_indices_` | cluster 简化索引（全局顶点索引，各簇拼接；配合 `setClusterLodDistance` 使用） |
| `impostor_texture_` / `impostor_asset_name_` | 远景 billboard 贴图与序列化名 |
| `impostor_size_` / `impostor_distance_` | billboard 本地宽/高与切换距离 |
| `asset_name_` / `material_name_` | 序列化用的资产名 |

`resolveSceneAssets(scene, assets)` 与 `resolveEntityAssets(entity, assets)` 按资产名填指针，缺失时保留空指针并记警告。匿名基础网格/材质、子网格、LOD 链与 `Texture::create/createSolid` 纹理在存档中内嵌数据，使用带 Device 的重载 `resolveSceneAssets(scene, assets, device)` 重建；`Texture::load` 的 PNG/JPG/EXR 保留 CPU 像素；KTX2/BC7 保留原始层级，均可内嵌。

## 模型导入

头文件：`ow/gfx/mesh_loader.hpp`

解析层输出纯 CPU 数据，不碰 GPU：

```cpp
ow::gfx::MeshData mesh = ow::gfx::loadMeshData("model.obj");
std::vector<ow::gfx::SubMeshData> parts = ow::gfx::loadModelParts("model.glb");
```

| 类型 | 内容 |
| --- | --- |
| `MeshData` | `vertices_` + `indices_` |
| `ModelImage` | RGBA8 像素，`v=0` 对应图片顶部 |
| `ModelMaterial` | 基色、metallic/roughness、alpha 模式、双面、albedo/normal/ORM/emissive/occlusion 贴图 |
| `SubMeshData` | 一个 primitive 的几何 + 材质 |

入口：`loadMeshData(path)` 按扩展名分发，`loadModelParts(path)` 按材质拆分，`loadObjData/loadGltfData/loadFbxData` 是显式入口，`readFbxMaterial` 供 FBX 处理复用。

坐标约定：FBX 转成右手系 Y-up、单位米；glTF/OBJ 保持原始坐标。缺失法线按面法线累加补齐。

## 网格批处理

```cpp
ow::gfx::MeshBatcher batcher;
batcher.add(rock_mesh_data, rock_transform);
ow::gfx::MeshData merged = batcher.take();
auto mesh = std::make_shared<ow::gfx::Mesh>(device, merged.vertices_, merged.indices_);
```

把多个静态 `(MeshData, transform)` 合并成一个大网格，N 个 draw call 变 1 个。变换在合并时烘焙进顶点，法线用逆转置变换。只适合静态物体，动态/蒙皮网格不要合并。

## 粒子

头文件：`ow/gfx/particles.hpp`

CPU 模拟 + 实例化 billboard 渲染：

```cpp
ow::gfx::ParticleEmitter emitter;
emitter.position_ = {0.0f, 1.4f, 0.0f};
emitter.direction_ = {0.0f, 1.0f, 0.0f};
emitter.emission_rate_ = 80.0f;
emitter.lifetime_ = 1.2f;
emitter.color_start_ = {1.0f, 0.75f, 0.25f, 1.0f};
emitter.color_end_ = {1.0f, 0.08f, 0.0f, 0.0f};

ow::gfx::ParticleSystem particles;
particles.update(dt, emitter);              // 每帧推进
renderer.setParticles(particles, texture);  // render 前设置；texture 可空 = 白色
```

`Renderer` 用实例化 unit quad 绘制，alpha 混合、深度测试开/写关；粒子位置/尺寸/颜色由实例缓冲提供。粒子按到相机距离从远到近排序（单 draw call 内实例顺序即混合顺序），适合数千级；`setParticles` 的指针只在本次 `render` 内使用，render 结束自动清空。软粒子有两种淡出：场景 SDF 距离（`setSceneSdf`）与上一帧深度（`setParticleDepthTexture`，按 `(scene_view_z - particle_view_z) / 0.5m` 淡入），后者能消除与不透明几何交界的硬边。深度纹理必须是上一帧的深度附件（当前帧只读），应用需要双缓冲深度。

软粒子：`Renderer::setSceneSdf` 注册场景 SDF 后，粒子片元按世界位置采样 SDF，
距离表面小于 0.35m 时按距离淡出（`alpha *= clamp(distance / 0.35, 0, 1)`），
消除粒子与几何相交的硬边。这是 SDF 近似而非深度缓冲淡出：只有进入 SDF 包围盒的
片元受影响，alpha 卡片（树叶等）不在 SDF 中，淡出也不会改变粒子排序。

碰撞：`setColliders()` 传入 `ParticleCollider` 列表（无限平面或球体），每帧积分后把穿透的粒子推出表面，法向速度按 `restitution_` 反弹、切向速度按 `friction_` 衰减；粒子半径取当前尺寸的一半，零/非有限法线的平面、负/非有限半径的球体按退化处理，`restitution_`/`friction_` 夹到 0..1（非有限值用默认值）。碰撞体列表拷贝保存，传空列表关闭；无事件回调（粒子不销毁、不改变材质）。

```cpp
ow::gfx::ParticleCollider ground;
ground.kind_ = ow::gfx::ParticleCollider::Kind::Plane;
ground.normal_ = {0.0f, 1.0f, 0.0f};
ground.restitution_ = 0.35f;
particles.setColliders(std::vector{ground});
```

## 自动 LOD

头文件：`ow/gfx/mesh_lod.hpp`

```cpp
ow::gfx::MeshLodOptions options;
options.ratios_ = {0.5f, 0.25f, 0.125f};  // 相对源三角形
options.target_error_ = 0.02f;            // 相对包围盒
ow::gfx::MeshLodChain chain = ow::gfx::generateMeshLods(mesh_data, options);
for (const ow::gfx::MeshLodLevel& level : chain.levels_) {
    auto mesh = std::make_shared<ow::gfx::Mesh>(
        device, level.geometry_.vertices_, level.geometry_.indices_);
    // 填入 MeshComponent::lod_meshes_，距离与 lod_asset_names_ 等长
}
```

QEM 减面，法线和 UV 参与误差度量，边界默认锁定。纯 CPU、无全局状态，可以在
`TaskScheduler` 的后台线程调用。百万级资产用 `tools/lodgen.cpp` 离线生成，
流程见 [资产管线](../asset_pipeline.md)。

## TAA

头文件：`ow/gfx/taa.hpp`

场景先渲染到离屏颜色/深度（`endPass` 后可采样），再用 `TaaPass` 做时间累积：

```cpp
ow::gfx::TaaPass taa(*device, OW_SHADER_DIR, extent, device->swapchainFormat());

taa.beginFrame(camera);                 // Halton 亚像素抖动写入相机投影
renderer.renderVelocity(commands, *velocity, scene, camera);  // 可选：速度缓冲
renderer.render(commands, extent, scene, camera);
const auto& resolved = taa.resolve(commands, *scene_color, *scene_depth, camera, velocity);
post_process.draw(commands, resolved);  // 用累积结果做后处理/呈现
```

`resolve()` 带 `velocity` 时按屏幕空间运动矢量重投影（`prev_uv = uv - velocity`），
否则用当前/上一帧 VP 重投影；两者都有深度拒绝 + 4 邻域钳制。`renderVelocity`
在场景 pass 之前调用（内部独立 pass，每帧一次）；传入 `previous_depth`（上一帧深度附件）时开启深度测试，被遮挡物体不写速度，否则保持无深度测试的旧行为。绘制可见的不透明 `MeshComponent`
与 `SkinnedMeshComponent`：实例化对象逐实体绘制；普通网格只画 `mesh_` 与基础 LOD
网格，透明物体和子网格其余部分不写入。蒙皮速度用当前骨架近似（无骨骼历史，
动画形变的速度不精确），使用关节缓冲高槽位区（32..63）；仅当场景蒙皮实例不超过 32
个（槽位 0..31）时完全隔离，超过时部分蒙皮速度缺失。速度纹理的 A 通道是覆盖掩码，未覆盖像素
（透明/天空）自动回退到相机重投影。历史首帧/`reset()` 后当前颜色直接输出。相机瞬移/场景切换调用 `reset()`，
窗口尺寸变化调用 `resize()`。相机抖动会作用于场景渲染与剔除，天空/远平面不进入历史。

限制：速度缓冲覆盖普通不透明网格与蒙皮（蒙皮用当前骨架近似），透明物体回退相机重投影；逐实体绘制且
不做视锥剔除，大场景的额外 pass 开销可能接近主 pass；速度管线不做深度测试，
互相遮挡的物体可能记录被遮挡物的速度；alpha cutoff 材质被裁掉的像素仍按基础网格
写速度。运动矢量的收益仍受深度拒绝与邻域钳制限制。`reset()` 由调用方在相机 cut
时触发。offscreen_demo 已接入基础 TAA。

## SSR

头文件：`ow/gfx/ssr.hpp`

前向管线没有当前帧颜色，SSR 落后一帧：用上一帧 TAA 输出/场景深度和上一帧
相机 VP 做世界空间 ray march，输出 RGB + alpha 命中掩码；PBR 按屏幕 UV 采样。

```cpp
ow::gfx::SsrPass ssr(*device, OW_SHADER_DIR, extent);

// 每帧场景渲染前
taa.beginFrame(camera);  // 先确定本帧 jitter
auto& reflection = ssr.resolve(commands, taa.result(), *scene_depth);
renderer.setSsrTexture(&reflection);
ssr.setCurrentView(camera);  // 记录本帧 VP，供下一帧 SSR 使用

// 场景 pass + taa.resolve(...)
```

限制：反射来自上一帧，相机移动时有轻微错位；只有屏幕内命中的数据，
miss 时 alpha=0 回退 IBL/SDF 反射；仅 PBR 材质采样；显式 cube 探针优先。SDF 反射支持纹理化：`SdfMeshInstance::albedo_layer_` 指定材质 albedo 数组层（体素索引为 uint8，上限 255；16 层已测试），`createSdfLayerTexture` 把体素层索引上传为 3D 纹理，`Renderer::setSdfReflectionTextures(layer, albedo_array, normal_array)` 绑定后反射命中点按梯度法线做三平面采样；法线数组与 albedo 共用层索引，命中点用三平面切线斜率扰动光照法线；切线基逐三角形从顶点 UV 推导并旋转到世界空间（编码进层纹理 B/A 的八面体 2 字节，投影到命中法线平面），UV 退化的三角形回退 `SdfMeshInstance::tangent_`（局部空间参考切线，默认 +X）；旧体积无编码时回退任意基；`SdfMeshInstance::uv_scale_` 控制世界平铺缩放（默认 0.25 = 4m，范围 0..2.55，编码进层纹理 G 通道）；层 0/默认纹理回退单色 albedo。
`resolve()` 用上一帧 VP 采样上一帧颜色/深度，之后必须用本帧相机调用
`setCurrentView()` 记录下一帧 VP。offscreen_demo 已接入。

## 地形与植被

头文件：`ow/gfx/terrain.hpp`

高度图分块地形（CPU 构建，LOD + 裙边）和确定性植被撒点：

```cpp
ow::gfx::Terrain terrain(257, 256.0f, std::move(heights));
const std::uint32_t steps[] = {1, 2, 4};
auto chunks = terrain.buildChunks(4, 32, steps, 2.0f);
for (const auto& chunk : chunks) {
    // lods_ 的局部坐标从 chunk 左下角开始（0..chunk_size）。
    // 把顶点减去半块、实体放到 chunk 中心，LOD 距离才会按中心计算：
    const glm::vec3 center = chunk.origin_ + glm::vec3(
        terrain.size() / 8.0f, 0.0f, terrain.size() / 8.0f);
    // MeshComponent::lod_meshes_ 填全部 LOD，lod_max_distances_ 等长递增，
    // 距离基准是实体位置（这里即 chunk 中心）。
}

ow::gfx::VegetationScatterConfig config;
config.count_ = 900;
config.min_normal_y_ = 0.72f;
auto placements = ow::gfx::scatterVegetation(terrain, config);
```

`heightAt`/`normalAt` 用双线性采样和中心差分；分块网格带向下裙边隐藏 LOD
接缝；植被用抖动网格均匀撒点，可按坡度/高度过滤，同种子结果确定。

撒点结果可交给 `GpuGrass` 做实例化渲染（交叉草叶、顶点风摆、高度渐变）：

```cpp
ow::gfx::GpuGrass grass(device, OW_SHADER_DIR);
grass.setPlacements(scatterVegetation(terrain, config));  // 撒点变化时更新
// 场景 pass 内：
grass.draw(commands, camera, elapsed_seconds);
```

实例缓冲在 `setPlacements` 时上传，`draw` 每帧只更新推送常量并提交一次
`drawIndexedInstanced`；不透明、双面、无深度附件要求。`setCulling(max_distance,
fade_start, min_density)` 在顶点着色器做视距与哈希密度剔除：超过 `max_distance`
的草叶退化到裁剪外，`fade_start..max_distance` 之间密度从 1 线性降到
`min_density`（0 关闭剔除）。`setLeafLod(distance)` 让超过距离的草叶只保留
第一片 quad（单面低模，减少远处顶点/填充开销），0 关闭。`setTexture(tex)`
提供草叶贴图（RGBA，alpha cutout 决定草叶形状，默认 1x1 白色 = 纯顶点色）。
`setLowMesh(vertices, indices)` 提供独立低模网格（`GrassVertex` 布局，
32 字节），`setLowDistance(distance)` 设切换距离：超过距离的草叶整体换成
低模网格，近处实例在低模 draw 中退化；两次 `drawIndexedInstanced` 共用
实例缓冲，低模下不再应用单面 LOD。空数据清除低模路径。密度曲线
（ecotone）按高度或法线 Y 调制保留概率：

```cpp
config.height_density_ = {{0.0f, 1.0f}, {6.0f, 1.0f}, {9.0f, 0.0f}};  // 林线以上渐稀
config.slope_density_ = {{0.75f, 0.0f}, {0.95f, 1.0f}};               // 陡坡稀疏
```

关键点按 value 线性插值（乱序输入会排序），两端夹到端点，density 夹到 0..1；
`count_` 是候选上限，密度调制会减少实际数量。曲线为空时结果与旧版一致。
demo 见 `examples/terrain_demo`。

高度图资产导入与运行时编辑：

```cpp
ow::gfx::HeightmapImportOptions import;
import.world_size_ = 512.0f;
import.height_scale_ = 60.0f;   // 采样值 * scale + offset
import.height_offset_ = 0.0f;
import.max_resolution_ = 1024;  // 输出分辨率上限
auto terrain = ow::gfx::loadTerrainHeightmap("assets/heightmap.exr", import);

// 世界坐标圆形笔刷：半径 8m 内 smoothstep 衰减，falloff_power 调边缘硬度
terrain.applyBrush(10.0f, -4.0f, 8.0f, 0.5f);
terrain.setHeight(ix, iz, height);
```

PNG/JPG/TGA 只有 8-bit 精度，EXR 保留半浮点；R 通道作为高度。自动分辨率取
`min(宽, 高, max_resolution_)` 并双线性重采样，非正方形图像拉伸到正方形；
`invert_` 先取 `1-r`，`flip_z_` 翻转图像行方向。每次修改递增 `revision()`，
调用方据此重建分块网格和 `physics::createTerrainBody` 刚体。导入/采样可在后台线程
并发调用；`setHeight`/`applyBrush` 修改内部状态，非线程安全。EXR 中的 NaN/Inf
像素会原样进入高度数组，导入前应清理。

叠加编辑层：`TerrainEditLayer` 记录逐采样增量高度，可多次笔刷叠加后一次性应用：

```cpp
ow::gfx::TerrainEditLayer layer(terrain.resolution());
layer.addBrush(terrain, 10.0f, -4.0f, 8.0f, 0.5f);   // 只写增量，不改地形
const std::vector<float> snapshot = layer.snapshot(); // 撤销点
layer.applyTo(terrain);        // delta 加到地形，层保持可用
layer.revertFrom(terrain);     // 减回 delta（撤销应用）
layer.commitTo(terrain);       // 应用并清空（提交）
```

`applyTo`/`revertFrom` 由 `applied()` 跟踪，重复应用会抛 `logic_error`；应用期间
拒绝修改增量。分辨率不一致时抛 `invalid_argument`。快照/恢复用于“回到上一次
笔刷前”；层不拥有地形，提交后调用方仍需按 revision/脏区重建网格。

局部重建：`setHeight`/`applyBrush` 同时记录脏区采样矩形（`dirtyRegion()`），
`dirtyChunks(chunk_count)` 把脏区映射为受影响的 chunk 索引（按位置插值与中心差分
法线的实际影响范围向外扩展，常规为两格采样），`buildDirtyChunks(...)` 只构建这些块；
`clearDirtyRegion()` 清除脏区。`buildChunk(cx, cz, ...)` 可单独构建一块。地形网格
消费方应替换对应块，物理 HeightField 仍需整张重建（Jolt HeightField 不支持部分更新）。

地形碰撞：`#include <ow/physics/terrain_collision.hpp>` 后调用
`ow::physics::createTerrainBody(world, terrain)`，把整张高度图创建为 Jolt 静态
HeightField；刚体放在 `(-size/2, 0, -size/2)`，碰撞世界范围与 Terrain 对齐
（至少 3×3 采样）。高度图修改后需销毁并重建刚体。

## 着色器库

头文件：`ow/gfx/shader.hpp`

从 GLSL 源或预编译 SPIR-V 加载，运行时用 `glslc` 编译，并反射描述符、push constant、顶点输入和 compute local size。模块按内容哈希缓存，GLSL 编译结果另有磁盘缓存。

```cpp
ow::gfx::ShaderLibraryOptions options;
options.cache_dir_ = "build/shader-cache";     // 空 = XDG cache
ow::gfx::ShaderLibrary shaders(options);

auto vs = shaders.load("shaders/object.vert");                  // 阶段按扩展名推断
auto fs = shaders.load("shaders/pbr.frag");
auto cs = shaders.load("shaders/hzb.comp");

// 直接喂现有 RHI 管线；push constant 大小取自反射
rhi::PipelineDesc desc{};
desc.vertexShader_ = vs->spirv();
desc.fragmentShader_ = fs->spirv();
desc.pushConstantSize_ =
    ow::gfx::combinedPushConstantSize(*vs, *fs);
auto pipeline = device.createPipeline(desc);

// 反射查询
const auto* frame = fs->reflection().findDescriptor(0, 0);
if (frame != nullptr) {
    // frame->type_ == DescriptorType::UniformBuffer
}
for (const auto& input : vs->reflection().vertex_inputs_) {
    // input.location_ / component_count_ / integer_
}
```

`ShaderReflection` 包含：

| 字段 | 内容 |
| --- | --- |
| `descriptors_` | set/binding、类型、数组长度、变量名 |
| `vertex_inputs_` | location、分量数、位宽、整数标记（仅顶点阶段） |
| `push_constant_members_` | 每个成员的 offset/size/名字 |
| `push_constant_size_` | 可直接填 `PipelineDesc::pushConstantSize_` |
| `local_size_` | compute `local_size_x/y/z` |

缓存接口：`stats()` 返回内存命中、磁盘命中、实际编译次数和当前模块数；`clear()` 清内存缓存（磁盘保留）。源文件修改后哈希变化，自动重新编译；`load` 返回的 `ShaderModule` 不可变，可以被多个管线共享。

限制：

- 需要运行时有 `glslc`；只加载 `.spv` 时不需要
- 缓存键只包含源文件内容与编译参数，不追踪 `#include` 的间接依赖
- 描述符布局仍由 RHI 固定契约决定，反射用于查询和校验，不会自动创建新的 descriptor set layout

## 环境贴图

头文件：`ow/gfx/environment.hpp`

```cpp
auto env = ow::gfx::Environment::load(device, "assets/sky.hdr");
auto fallback = ow::gfx::Environment::createDefault(device);
renderer.setEnvironment(env->radiance(), env->irradiance(), env->prefiltered());
```

`load` 读等距柱状 HDR，CPU 卷积漫反射 irradiance，并生成 6 级 GGX 预过滤反射图集；`createDefault` 生成程序化天空/地面。`prefiltered()` 可空，传入后 `pbr.frag` 用真实 GGX 预过滤替代普通 box mip，粗糙金属反射不再糊。

HDR 分析接口：

| 字段 | 说明 |
| --- | --- |
| `sunDirection()` | 从最亮区域估计的指向太阳方向，可直接喂 `setSunDirection` |
| `sunColor()` / `sunIntensity()` | 归一化主光颜色与峰值亮度 |
| `averageLuminance()` | 立体角加权平均亮度 |
| `recommendedExposure()` | `log2(0.18 / averageLuminance)`，可直接给 `PostProcess::setExposure` |

## 渲染器

头文件：`ow/gfx/renderer.hpp`

```cpp
ow::gfx::Renderer renderer(device, "shaders",
                           ow::rhi::RenderTargetFormat::Rgba16Float);  // HDR 场景
renderer.setSunDirection({0.4f, -1.0f, 0.3f});   // 指向太阳
renderer.setSunColor({1.0f, 0.96f, 0.9f}, 3.0f);
renderer.setEnvironment(env->radiance(), env->irradiance(), env->prefiltered());
renderer.setShadowResolution(2048);              // 4096 可把纹素减半（显存 4x）
renderer.setShadowDistance(60.0f);
// 点光（最多 16 盏，无阴影）
const ow::gfx::Renderer::PointLight lamp{
    .position_ = {0.0f, 2.0f, 0.0f}, .radius_ = 8.0f,
    .color_ = {1.0f, 0.85f, 0.65f}, .intensity_ = 4.0f,
    .direction_ = {0.0f, -1.0f, 0.0f},  // 聚光朝向；spot_angle_degrees_ > 0 时生效
    .spot_angle_degrees_ = 35.0f};
renderer.setPointLights(std::span(&lamp, 1));
// 后处理曝光/白平衡
post.setExposure(env->recommendedExposure());
post.setWhiteBalanceTemperature(5600.0f);
renderer.renderShadow(cmd, scene, camera);
cmd.beginPass(scene_pass);
renderer.drawSky(cmd);
auto stats = renderer.render(cmd, extent, scene, camera);
cmd.endPass();
```

`Renderer` 按相机、场景和光照参数绘制全部实体。它不拥有场景，也不管交换链。

| 接口 | 说明 |
| --- | --- |
| `render(cmd, extent, scene, camera)` | 在已开启的 pass 内绘制；返回本帧统计 |
| `setTime(seconds)` | 写入帧 UBO，供风摆等时间效果 |
| `setShadowDistance(float)` | CSM 覆盖距离，默认 80 |
| `setShadowResolution(uint32_t)` | 单级联分辨率，默认 2048；4096 显存 4x、纹素减半 |
| `cascadeSplits()` | 最近一帧的级联末端距离 |
| `setSunDirection/SunColor/Ambient` | 定向光与环境光 |
| `setPointLights(span<PointLight>)` | 最多 16 盏点光/聚光，PBR/Lambert 生效；`cast_shadow_` 开启 SDF 软阴影 |
| `setEnvironment(radiance, irradiance, prefiltered=null)` | IBL；prefiltered 为 GGX 反射图集 |
| `addEnvironmentProbe/clearEnvironmentProbes` | 半径内最近的探针覆盖全局环境 |
| `captureEnvironmentProbe(...)` | 渲染 6 个 cube 面，再用 GPU GGX prefilter 生成完整 mip 链 |
| `setSceneSdf(tex, bounds_min, bounds_max)` | 材质用场景 SDF 做 AO/间接光 |
| `clearSceneSdf()` | 恢复 1x1 远距离纹理 |
| `setGiTexture(rhi::Texture*)` | 屏幕空间 GI，设置后关闭每像素 SDF 间接光 |
| `setShadowMaskTexture(tex)` | 光追太阳阴影遮罩（R=可见度），与 CSM 相乘；空 = 无阴影 |
| `setWorldGi(tex, bounds_min, bounds_size)` | 世界空间 GI 缓存（sampler3D），屏外像素的回退光源 |
| `setInstancingEnabled(bool)` | 关闭后逐物体绘制，用于 draw call 对比 |
| `setGpuClusterCulling(bool)` | false = CPU 逐簇剔除，true = GPU compute |
| `setClusterLodDistance(float)` | 相机距簇心超过该值时 CPU 逐簇与 GPU compute 剔除都切到簇的简化索引，0 关闭 |
| `setTransparentSorter(sorter)` | 替换透明单元排序；默认 CPU 稳定排序 |
| `debugClusterVisibleCount(handle, submesh = ...)` | 读回 GPU 剔除结果，需先 `waitIdle` |
| `renderShadow(cmd, scene, camera)` | 4 级 CSM；在场景 pass 之前调用 |
| `generateClusterHzb(cmd, depth, size)` | 生成 32×32 HZB，供遮挡剔除 |
| `prepareClusterCulling(cmd, scene, camera)` | 在 pass 开启前记录 compute dispatch |
| `drawSky(cmd)` | 场景 pass 内、几何之前；按视线方向采样 equirect HDR，未设环境时是空操作 |
| `reloadShaders(shader_dir)` | 重建全部管线，失败恢复旧管线并抛异常 |
| `invalidateCollectCache()` | 静态标记或场景结构变化后强制重建收集缓存 |

`Renderer::render` 的绘制顺序是不透明全部先于透明；透明按距离降序，普通单物体、透明实例化组与透明蒙皮统一排序后交错绘制（实例化组作为整体，组内近似降序；粒子固定在最后）。透明排序可以用 `setTransparentSorter` 替换：`sorter->sort(distances, order)` 在 `render` 录制期间调用，把远到近的单元下标写入 `order` 并返回 true；返回 false 或顺序不是合法排列时回退 CPU 排序。实现可以调用 `Device::submitCompute` 独立提交 GPU 排序（不呈现），但会同步等待完成。普通透明网格额外按三角形中心逐三角排序，用每帧动态索引缓冲绘制（无固定索引上限，成本随三角形数增长）；实例化组/蒙皮不逐三角排序。蒙皮走独立管线和关节槽。开启 LOD 的实体在切换带内各画一份，用 Bayer dither 互补 discard。

`RendererStats`：`draw_calls_ / opaque_ / transparent_ / culled_ / cluster_visible_ / cluster_total_`。

### 硬件光追阴影

头文件：`ow/gfx/rt_shadow.hpp`。`RtShadowPass` 把场景静态不透明网格收集成 BLAS/TLAS，从当前帧深度重建世界坐标，向太阳发射 ray query，输出屏幕空间可见度遮罩：

```cpp
ow::gfx::RtShadowPass shadows(device, OW_SHADER_DIR, width, height);
shadows.build(scene);  // 几何变化后重建（同步）

renderer.setShadowMaskTexture(shadows.shadowTexture());  // 上一帧结果
// ... 场景 pass ...
commands.endPass();
shadows.render(commands, *depth_target, camera, sun_direction);  // 本帧深度转可采样后计算
```

遮罩为 RGBA8，R 通道是 3 次抖动射线的可见度（1=无遮挡）。第一帧为全白；每帧写背面纹理并与采样面交换，避免同帧读写竞争。Lambert 与 PBR 的太阳直射项都乘该遮罩，与 CSM 阴影叠加。设备不支持硬件光追时 `supported()` 为 false，`render` 为 no-op，纹理保持白色。只收集基础网格与子网格（不含蒙皮、LOD、虚拟几何、impostor 和透明材质）。

## 后处理与全屏通道

头文件：`ow/gfx/post_process.hpp`、`ow/gfx/fullscreen_pass.hpp`

```cpp
ow::gfx::PostProcess post(device, "shaders", extent, 0.85f, 0.45f);
post.prepare(cmd, *scene_color);        // 场景 pass 之后
device.beginSwapchainPass();
post.composite(cmd, *scene_color);      // 交换链 pass 内
```

`prepare` 做亮部提取 + 双向模糊 Bloom，`composite` 做曝光、白平衡、ACES 色调映射和暗角。`setExposure(stops)` 按档调整；`setWhiteBalance(rgb)` 或 `setWhiteBalanceTemperature(kelvin)` 统一不同 HDR 的色温。尺寸变化时调 `resize`。

`FullscreenPass` 是更基础的全屏三角形：构造时指定片元着色器名，`draw(cmd, source)` 在当前 pass 内画一张输入纹理。

## 视锥、阴影与批次数学

头文件：`ow/gfx/frustum.hpp`、`ow/gfx/shadow_cascade.hpp`、`ow/gfx/render_batch.hpp`、`ow/gfx/clusterized_mesh.hpp`

纯 CPU，无 GPU 依赖，可单测：

- `Frustum::fromMatrix(vp)` 提取 6 个平面；`intersectsSphere(center, radius)` 做剔除。平面顺序 left/right/bottom/top/near/far，深度 0..1。
- `computeCascadeSplits(near, far, count, lambda)` 返回级联分割距离；`computeFrustumCorners` 构造 8 个世界角点；`makeLightOrthoSnapped` 生成纹素对齐的光源正交矩阵。
- `buildInstanceGroups(keys, min_instances, out)` 按网格+材质地址分组；`selectLod(max_distances, distance)` 选第一个够近的级别。
- `buildMeshClusters(vertices, indices, max_triangles = 64, lod_indices = nullptr, lod_ratio = 0.5)` 把索引缓冲切成带包围球的 cluster，越界或索引数不是 3 的倍数时抛 `invalid_argument`。传入 `lod_indices` 时用 meshoptimizer 为每个簇生成 `lod_ratio` 比例的简化索引（追加到该数组，`MeshCluster::lod_first_index_/lod_index_count_` 定位）；简化失败或未变小的簇保持 `lod_index_count_ == 0`，渲染时回退原索引。

## SDF 与全局光照

头文件：`ow/gfx/sdf.hpp`、`ow/gfx/sdf_clipmap.hpp`、`ow/gfx/gi_pass.hpp`、`ow/gfx/gi_temporal.hpp`

`SdfVolume` 是 RGBA float 3D 数据：R = 世界空间无符号距离，GBA = 最近表面的反照率。

```cpp
ow::gfx::SdfMeshInstance instance{};
instance.vertices_ = mesh.cpuVertices();
instance.indices_ = mesh.cpuIndices();
instance.transform_ = entity.transform().matrix();
instance.mesh_holder_ = mesh;        // 异步构建时保证 spans 有效
instance.id_ = 42;                   // 稳定 ID，跨帧增量复用

auto volume = ow::gfx::buildSceneSdf({instance}, min, max, 64);
```

| 函数 | 说明 |
| --- | --- |
| `buildMeshSdf(...)` | 单网格 SDF |
| `buildSceneSdf(instances, min, max, resolution, max_distance)` | 多网格合并；`max_distance > 0` 时钳制 |
| `updateSceneSdf(volume, instances, index)` | 实例移动/改色后的增量更新 |
| `insertSceneSdfInstance` / `removeSceneSdfInstance` | 实例增删；列表顺序不变 |
| `buildSceneSdfWithReuse(previous, ...)` | 体积平移后复用重叠区域 |
| `buildSceneSdfWithDeltaReuse(...)` | 实例集合变化时复用，结果与全量重建逐位一致 |
| `updateSdfBricks(volume, instances, origins, brick_size)` | 并行重算体素砖块；砖块对齐、越界裁剪，多线程调用时砖块不能重叠 |
| `collectSceneSdfInstances(scene)` | 从场景常驻网格收集实例 |

`SceneSdfClipmap` 维护跟随相机的固定内存立方体：

```cpp
ow::gfx::SceneSdfClipmap::Config config;
config.resolution_ = 64;
config.extent_ = 32.0f;
ow::gfx::SceneSdfClipmap clipmap(tasks, config);
clipmap.setDevice(&device);                   // 主线程：apply 时自动上传纹理
clipmap.update(camera.position(), scene);     // 每帧，主线程
if (!clipmap.hasVolume()) {
    return;                                   // 首个体积还在后台构建
}
// 体积纹理与材质层索引纹理随每次重建自动创建/更新
renderer.setSceneSdf(clipmap.volumeTexture(), clipmap.volume().bounds_min_,
                     clipmap.volume().bounds_max_);
renderer.setSdfReflectionTextures(clipmap.layerTexture(), albedo_array);
```

`update` 只在主线程调用，后台构建完成前旧体积继续服务。`wait()` 用于测试和退出。`lastRebuildStats()` 给出复用/重算体素数。

`GiPass` 是屏幕空间 SDF GI + 时间累积：

```cpp
ow::gfx::GiPass gi(device, "shaders", extent);
gi.render(cmd, *depth, *sdf_texture, bounds_min, bounds_size, view_projection, cam_pos);
renderer.setGiTexture(&gi.result());
```

必须在场景离屏 pass 结束之后、交换链 pass 之前调用。`setBounceCount(1..4)` 控制路径追踪反弹次数；相机瞬移后调 `resetHistory()`。

`render()` 同时维护世界空间 GI 缓存：屏幕深度转成世界体素索引，再把屏幕累积 GI 写进 `Rgba32Float` 3D 纹理（默认 64³、世界包围盒 128×64×128m，每帧槽一张）。`setWorldGiBounds(min, size, resolution)` 可改范围与每轴体素数（16..128，须在帧外调用，纹理重建并清零）；渲染器需用 `worldGiBoundsMin/Size` 设置采样包围盒。只有几何覆盖的体素更新，写入时与旧值按 0.12 混合抑制闪烁；屏外体素保留旧内容。
从未被写入的体素（A<0.5）每帧由 `gi_world_fill` 用 SDF 反照率 × 环境色
（0.12/0.13/0.15）补光并标记 A=1，避免从未进入视锥的物体在返回相机后全黑；
真实屏幕 GI 写入后按 0.12 混合逐步覆盖。

```cpp
// 每帧 render 之后同步给材质；世界 GI 只补屏幕 GI 缺失的区域
renderer.setWorldGi(gi.worldGiTexture(), gi.worldGiBoundsMin(), gi.worldGiBoundsSize());
```

材质侧规则：屏幕 GI 有效时直接采样屏幕结果；屏幕 GI 接近 0（真正屏外）时改用世界缓存并乘 0.5，避免两者来回切换导致亮度跳变。世界缓存按帧槽轮转，有数帧延迟，相机快速移动时只适合做补光。

`gi_temporal.hpp` 提供三个纯数学函数（`reprojectUv`、`accumulateGi`、`clampGiHistory`），供自定义时间累积实现复用。

## 流式网格池

头文件：`ow/gfx/streamed_mesh_pool.hpp`

```cpp
ow::gfx::StreamedMeshPool::Config config;
config.vertex_class_bytes_ = {1U << 20, 8U << 20};
config.index_class_bytes_ = {64U << 10};
ow::gfx::StreamedMeshPool pool(device, config);
auto buffer = pool.acquire(ow::rhi::BufferUsage::Vertex, bytes);  // 析构归还
```

按容量类借出 device-local 缓冲，避免流送分块反复分配。容量耗尽抛异常，池必须晚于借出的网格销毁。
