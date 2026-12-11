# 资产管线：贴图与自动 LOD

导入外部资产时，引擎只接受 `obj / gltf / glb / fbx`。Poly Haven 的 `.blend`
需要先在 Blender 里导出为 glTF；贴图和 LOD 由下面的工具处理，不需要在
Blender 里手工减面或手工拼 ORM。

## glTF 贴图

`loadModelParts` 会读取 glTF 材质的五类贴图：

| glTF 字段 | `ModelMaterial` | 引擎 `Material` | 上传格式 |
| --- | --- | --- | --- |
| `baseColorTexture` | `albedo_image_` | `albedo_` | sRGB |
| `normalTexture` | `normal_image_` | `normal_` | 线性 |
| `metallicRoughnessTexture` | `metallic_roughness_image_` | `metallic_roughness_` | 线性 |
| `occlusionTexture` | `occlusion_image_` | `occlusion_` | 线性 |
| `emissiveTexture` | `emissive_image_` | `emissive_` | sRGB |

`KHR_materials_emissive_strength` 会乘进 `emissive_color_`。场景流送路径会自动
上传全部五类贴图；自定义加载代码按同一映射上传即可。

EXR 贴图由 tinyexr 解码：颜色/数据贴图保持线性 `Rgba16Float`，法线贴图在解码时
把 `[-1,1]` 映射到 `[0,1]`（与 PNG 法线相同的 shader 编码），不需要改材质。
半浮点贴图不参与 2K 上限降采样和 BC7 压缩。

## Poly Haven：分离贴图合成 ORM

Poly Haven 材质通常提供 `diff / nor_gl / rough / disp` 分离贴图，而 glTF 的
`metallicRoughnessTexture` 要求一张 ORM：`R=AO`、`G=roughness`、`B=metallic`。

```bash
# 自动发现目录里的 rough/ao/metal 并合成
python3 tools/polyhaven_orm.py /path/to/textures --size 2048

# 显式指定贴图；没有金属贴图时 B 通道写常量 0
python3 tools/polyhaven_orm.py /path/to/textures \
  --roughness bark_rough_4k.jpg \
  --ao bark_ao_4k.jpg \
  --metal-value 0.0 \
  --out bark_orm.png

# 自检（4x4 固定贴图，逐通道核对）
python3 tools/polyhaven_orm.py --self-test
```

输出是线性 RGB PNG，直接作为 glTF 的 `metallicRoughnessTexture` 使用。法线贴图
使用 `nor_gl`（OpenGL 约定），与引擎切线空间采样一致，不需要翻转绿通道。

## 自动 LOD：`ow_lodgen`

高模植被（冷杉 900 万顶点、蓝花楹 368 万顶点）不要直接进场景。用引擎自带的
QEM 简化器离线生成 LOD，不再依赖 Blender 手工减面：

```bash
# 默认输出 GLB（体积小、加载快，适合百万级顶点）
./build/ow_lodgen tree.glb --levels 3 --ratio 0.5 --error 0.02 --out-dir assets/tree

# 需要文本格式时用 --format obj
./build/ow_lodgen tree.glb --format obj --levels 3 --ratio 0.5
```

输出：

- `tree_lod1.glb` / `tree_lod2.glb` / `tree_lod3.glb`：每级几何，保留位置/法线/UV
- `tree_lods.json`：每级的三角形数、实际比例、误差和切换距离建议

输出只承载几何，LOD 复用源模型的材质。把清单里的文件与距离填进
`MeshComponent`：

```cpp
component.lod_asset_names_ = {
    "assets/tree/tree_lod1.glb",
    "assets/tree/tree_lod2.glb",
    "assets/tree/tree_lod3.glb",
};
component.lod_max_distances_ = {50.0f, 100.0f, 200.0f};
```

`lod_max_distances_` 必须与 `lod_asset_names_` 等长且严格递增。引擎的
`resolveSceneAssets` / `resolveEntityAssets` 只从 `AssetManager` 解析**已注册**
资产；LOD 文件在磁盘上的加载与注册要由应用自己做（`SceneStreamer` 的分块
流程会在后台加载并注册分块内资产）。几千棵树共享同一组 `Mesh` 时，显存只增加
LOD 本身。

更远距离可以用 MeshComponent 的 billboard impostor：

```cpp
component.impostor_asset_name_ = "tree_impostor"; // AssetManager 注册的 Texture
component.impostor_size_ = {6.0f, 12.0f};          // 本地宽/高（乘实体缩放）
component.impostor_distance_ = 80.0f;              // 超过该距离画 billboard
component.material_->alpha_cutoff_ = 0.5f;         // 透明卡片使用 alpha test
```

impostor 贴图由美术工具/离线流程生成（引擎只负责运行时 billboard 绘制）；billboard
不参与阴影 pass 和 SDF GI。

常用参数：

| 参数 | 默认 | 说明 |
| --- | --- | --- |
| `--format F` | glb | 输出格式：`glb` 或 `obj` |
| `--levels N` | 3 | 生成级数 |
| `--ratio R` | 0.5 | 第一级比例，后续逐级乘以 R |
| `--error E` | 0.01 | 相对包围盒的误差上限；越小越贴近原模型 |
| `--uv-weight W` | 1.0 | UV 权重；树皮/叶片贴图扭曲时调高 |
| `--normal-weight W` | 0.5 | 法线权重；硬边被抹平时调高 |
| `--no-lock-border` | 关闭 | 默认锁定开放边界，避免叶片被收缩出洞 |
| `--alpha-cards` | 自动 | 叶片卡片模式：按 island 面积整块丢弃小叶片，再做 QEM；材质带 alphaCutoff 时自动启用 |

## 纹理显存

默认 `Texture::setMaxDimension(2048)`：超过 2K 的 RGBA8 贴图在 CPU 做 box 降采样，
4K→2K 后显存/带宽约为原来的 1/4；需要全分辨率时设 0 或更高。模型贴图默认 8x
各向异性过滤。HDR 环境超过 4096 宽同样会降采样。

多模型场景用 `SceneStreamer` 或 `AsyncLoader`：模型解析在 worker 线程完成；
`SceneStreamer` 的资产准备每上传**一张**贴图就主动让出一次，下一帧继续，避免 4K 贴图
一次性卡住主线程。`Texture::maxDimension` 与异步加载配合是当前 8GB 显存下的默认路线。
需要进一步压缩显存时可启用 BC7：

```cpp
ow::gfx::Texture::setCompressionEnabled(true);  // >=1024 的 2D 纹理走 BC7
```

BC7 由 vendored `bc7enc` 在 CPU 端逐级压缩，完整 mip 链通过 `TextureDesc::mips_`
多 mip 上传；sRGB 颜色用 `Bc7Srgb`，法线/ORM 用 `Bc7Unorm`。编码耗时较高，建议在
异步/流送线程或离线阶段开启。KTX2 容器已接入（`ow/gfx/ktx2.hpp`）：`Texture::load`
可直接读取 BC7/RGBA8/RGBA16F 的 2D 单层文件与数组/cube/3D，BC7 与未压缩的 2D 单层、
2D 数组均保留文件 mip 链；`encodeKtx2` 可在离线工具里生成 KTX2。

## 2D 图集打包

`tools/sprite_atlas.py` 把一组 PNG 打成一张图集并输出帧 JSON：

```bash
python3 tools/sprite_atlas.py idle.png run_0.png run_1.png \
    --output ui_atlas.png --json ui_atlas.json
```

依赖 Pillow。布局使用 shelf 算法（保持输入顺序，行宽超出时换行），图集宽高默认向上
取 2 的幂；JSON 的 frames 包含像素矩形与引擎可直接使用的 `u0/v0/u1/v1`（`v=0` 在
顶部）。`--padding` 设置间距，`--width` 固定宽度，`--no-pot` 关闭 2 的幂。
`--self-test` 生成临时图并校验尺寸、帧顺序、颜色与 UV。

## 运行时调用

自动 LOD 的纯 CPU 实现是 `ow::gfx::generateMeshLods`，可在后台线程里调用：

```cpp
ow::gfx::MeshLodOptions options;
options.ratios_ = {0.5f, 0.25f, 0.125f};
options.target_error_ = 0.02f;
const ow::gfx::MeshLodChain chain =
    ow::gfx::generateMeshLods(part.geometry_, options);
```

生成结果上传为 `Mesh` 后写入 `MeshComponent::lod_meshes_`。大资产建议离线运行
`ow_lodgen`，避免每次启动都重新减面，也避免把百万级源网格常驻显存。
