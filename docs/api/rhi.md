# RHI

[API 索引](README.md) · 上一篇：[基础模块](base.md) · 下一篇：[图形设施](gfx.md)

头文件：`ow/rhi/rhi.hpp`、`ow/rhi/vulkan.hpp`

RHI 只抽象引擎实际用到的能力。公共头不出现 Vulkan 类型，业务代码不要 include `vulkan.h`。

## 创建后端

```cpp
ow::rhi::VulkanDeviceDesc desc{};
desc.native_window_ = window.nativeHandle();
desc.enable_validation_ = true;
desc.sample_count_ = 4;             // 0 = 默认 4x，1 = 关闭
auto device = ow::rhi::createVulkanDevice(desc);
```

`Device` 构造失败抛 `std::runtime_error`。验证层错误数用 `validationErrorCount()` 读取，示例用它判断退出码。

## 资源描述

```cpp
struct BufferDesc {
    BufferUsage usage_ = BufferUsage::Vertex;  // Vertex/Index/Uniform/Indirect/Storage/StorageIndirect
    std::span<const std::byte> data_{};
    std::uint32_t size_ = 0;                   // data 为空时按此大小分配
    bool dynamic_ = false;                     // 主机可见、可每帧更新
};

struct TextureDesc {
    Extent2D size_{};
    TextureFormat format_ = TextureFormat::Rgba8Srgb; // Rgba8Unorm/Srgb/Bgra8Srgb/Rgba32Float/Rg32Uint
    std::span<const std::byte> pixels_{};
    bool generateMipmaps_ = true;
    bool cube_ = false;        // 6 层连续数据
    bool storage_ = false;     // 计算着色器可写
    bool volume_ = false;      // 3D 纹理，depth_ 为层数
    std::uint32_t depth_ = 1;
};

struct RenderTargetDesc {
    Extent2D size_{};
    RenderTargetFormat format_ = RenderTargetFormat::Rgba8Srgb;
};

struct RenderPassDesc {
    std::span<RenderTarget* const> color_targets_{};
    RenderTarget* depth_target_ = nullptr;
    bool clear_color_enabled_ = true;
    bool clear_depth_ = true;
    ClearColor clear_color_{};
};
```

`PipelineDesc` 的关键字段：

| 字段 | 默认 | 说明 |
| --- | --- | --- |
| `vertexShader_` / `fragmentShader_` | 空 | SPIR-V 字节码 |
| `vertexLayout_` | 空 | binding 0 顶点，binding 1 可选实例 |
| `depthTest_` / `depthWrite_` | true | 关闭用于全屏后处理 |
| `cullBack_` | true | 双面材质设为 false |
| `pushConstantSize_` | 0 | 后端保底 128 字节 |
| `pushConstantsToFragment_` | false | 需要时同时下发到片元 |
| `uniformBuffer_` | false | set 0 binding 0 帧 UBO |
| `texture_` | false | set 1 组合图像采样器 |
| `blend_` | false | 透明 pass |
| `color_attachment_count_` | 1 | MRT 最多 2 个附件 |
| `color_format_` | 空 | 覆盖输出格式；画 HDR 目标时必须与附件一致 |

`ComputePipelineDesc`：set 0 为 storage buffer 数组（binding 0..N-1），可追加 storage image；`sampled_texture_ = true` 时 set 1 提供一张采样纹理；`ray_tracing_scene_ = true` 时在 set 0 末尾追加一个 TLAS；`max_descriptor_sets_` 用于同帧多次 dispatch 时避免描述符互相覆盖。

## 资源对象

| 类 | 方法 |
| --- | --- |
| `Buffer` | `update(data)`、`updateRange(data, offset)`、`readRange(out, offset)`、`size()` |
| `Texture` | `size()` |
| `RenderTarget` | 继承 `Texture`，`isDepth()` 区分深度目标；既能当附件也能采样 |
| `Pipeline` | 图形/计算管线句柄 |
| `PassUniformSet` | set14 描述符集，内容不可变 |

`Buffer::update*` 只对 `dynamic_ = true` 的缓冲有效，超出容量抛异常。`readRange` 也只支持动态缓冲，测试里读回结果用。

## 纹理槽位

`TextureSlot` 直接对应描述符集：`slot + 1` 就是 set 号（set0 是帧 UBO）。

| 槽位 | set | 用途 |
| --- | --- | --- |
| `Albedo` | 1 | 基础色 |
| `Normal` | 2 | 切线空间法线 |
| `MetallicRoughness` | 3 | glTF ORM |
| `Environment` | 4 | 等距柱状环境 |
| `Irradiance` | 5 | 漫反射环境 |
| `Shadow` | 6 | 级联阴影图集 |
| `Probe` | 7 | cube 探针（samplerCube） |
| `Layer1` / `Layer2` / `SplatMap` | 8/9/10 | 地形 splat |
| `Emissive` | 11 | 自发光 |
| `Occlusion` | 12 | 独立 AO |
| `Sdf` | 13 | 场景 SDF（sampler3D） |
| `Gi` | 15 | 屏幕空间 GI；set14 留给 pass UBO |
| `WorldGi` | 16 | 世界空间 GI 缓存（sampler3D） |
| `PrefilteredEnvironment` | 18 | GGX 预过滤环境 |
| `Ssr` | 19 | 屏幕空间反射 |
| `ShadowMask` | 20 | 光追太阳阴影遮罩（R=可见度） |
| `SceneDepth` | 21 | 上一帧场景深度（软粒子淡出） |

## Device

资源工厂返回 `std::unique_ptr`，所有权归调用方。Device 析构前必须有全部资源先析构。

| 接口 | 说明 |
| --- | --- |
| `backendName()` | 当前为 `"Vulkan"` |
| `beginFrame()` | 获取交换链图像并开始录制；返回 false 表示本帧跳过（最小化/重建） |
| `endFrame()` | 提交并呈现 |
| `beginSwapchainPass()` / `endSwapchainPass()` | 默认清屏 pass；不能与 `beginPass` 嵌套 |
| `commandList()` | 当前帧命令列表，`beginFrame` 返回 true 后有效 |
| `extent()` | 当前交换链尺寸 |
| `frameSlot()` / `frameSlotCount()` | 当前帧槽与槽数（等于交换链图像数） |
| `createBuffer/createTexture/createRenderTarget/createPipeline` | 资源工厂 |
| `createComputePipeline(desc)` | 计算管线 |
| `rayTracingSupported()` | 硬件光追扩展与特性是否可用 |
| `createRayTracingGeometry(desc)` | 创建并同步构建 BLAS；不支持时抛异常 |
| `createRayTracingScene()` | 创建 TLAS，实例通过 `update` 设置 |
| `createPassUniformSet(Buffer&)` | 创建 set14 描述符集，内容不可变 |
| `createCubeRenderTargetFace(Texture&, face)` | cube 单面渲染附件 |
| `uploadBufferRange(...)` | 同步区间上传 |
| `uploadBufferRangeAsync(...)` | 异步上传；无空闲暂存槽返回 false |
| `pollUploads()` / `waitUploads()` | 回收/等待异步上传 |
| `updateTexture(Texture&, data)` | 覆盖整张纹理，内部 `waitIdle` |
| `setJointBuffer(Buffer&)` | 每帧设置关节矩阵缓冲，必须在第一条绑定 set0 的命令之前 |
| `readTexture(Texture&, out)` | 离屏读回；支持 RGBA8、Rgba16Float、Rgba32Float volume |
| `generateMipmaps(Texture&)` | 生成 2D/cube mip 链 |
| `swapchainFormat()` | 离屏目标要跟它一致 |
| `sampleCount()` | MSAA 采样数 |
| `setClearColor(ClearColor)` | 交换链 pass 的清屏色 |
| `waitIdle()` | 等全部在途帧完成 |
| `submitCompute(record)` | 帧外独立提交计算命令，不获取交换链、不呈现；返回时 GPU 已完成 |
| `allocatedMemoryBytes()` | 引擎显式 GPU 分配记账，不含驱动缓存 |
| `validationErrorCount()` | 验证层错误计数 |
| `nativeVulkanHandles()` | 工具层逃口；业务代码不要用 |

## CommandList

所有绑定和绘制都通过它录制：

```cpp
cmd.bindPipeline(pipeline);
cmd.bindUniformBuffer(frame_uniforms[device.frameSlot()]);
cmd.bindTexture(albedo.rhiTexture(), ow::rhi::TextureSlot::Albedo);
cmd.pushConstants(&push, sizeof(push));
cmd.bindVertexBuffer(mesh.vertexBuffer());
cmd.bindIndexBuffer(mesh.indexBuffer());
cmd.drawIndexed(mesh.indexCount());
```

| 接口 | 说明 |
| --- | --- |
| `bindPipeline(Pipeline&)` | 图形管线 |
| `bindVertexBuffer/bindIndexBuffer` | 顶点/索引缓冲 |
| `bindInstanceBuffer(Buffer&, offset)` | binding 1；偏移指向本批实例数据 |
| `bindUniformBuffer(Buffer&)` | set0 帧 UBO，必须在 `bindPipeline` 之后 |
| `bindPassUniformSet(PassUniformSet&)` | set14 |
| `bindJointBuffer(Buffer&, offset)` | set0 binding1，动态偏移 |
| `bindTexture(Texture&, TextureSlot)` | 纹理槽位 |
| `pushConstants(void*, size)` | 当前后端保底 128 字节 |
| `draw(vertex_count)` | 非索引绘制（全屏三角形） |
| `drawIndexed(index_count)` | 索引绘制 |
| `drawIndexedInstanced(index_count, instance_count)` | 实例化 |
| `drawIndexedIndirect(buffer, offset, draw_count, stride)` | 间接绘制 |
| `drawIndexedIndirectCount(...)` | 间接绘制，数量从计数缓冲读 |
| `bindComputePipeline/bindComputeStorageBuffer` | 计算管线与 storage buffer |
| `bindComputeTexture(Texture&, set)` | 计算阶段采样纹理 |
| `bindComputeStorageImage(Texture&, binding, set)` | storage image 写入绑定 |
| `bindComputeRayTracingScene(Scene&, binding, set)` | TLAS 绑定，binding 须与 shader 一致 |
| `dispatch(x, y, z)` | 计算 dispatch |
| `computeBarrier()` | 计算写入到后续顶点/间接读取的屏障 |
| `beginPass(RenderPassDesc)` / `endPass()` | 离屏 pass；结束后附件自动转采样布局 |

## 硬件光追

`VK_KHR_acceleration_structure` + `VK_KHR_ray_query` 的最小封装，公共头不出现 Vulkan 类型。设备不支持时 `rayTracingSupported()` 返回 false，资源工厂抛异常。

```cpp
std::vector<float> vertices = {/* 连续 xyz */};
std::vector<std::uint32_t> indices = {/* 可省略，省略时每 3 顶点一个三角形 */};
ow::rhi::RayTracingGeometryDesc geometry_desc{};
geometry_desc.vertices_ = vertices;
geometry_desc.indices_ = indices;
geometry_desc.opaque_ = true;
auto geometry = device->createRayTracingGeometry(geometry_desc);

auto scene = device->createRayTracingScene();
std::vector<ow::rhi::RayTracingInstanceDesc> instances(1);
instances[0].geometry_ = geometry.get();
instances[0].transform_ = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}; // 3x4 行主序
instances[0].instance_custom_index_ = 7;
instances[0].instance_mask_ = 0xFF;
scene->update(instances);

ow::rhi::ComputePipelineDesc desc{};
desc.computeShader_ = spirv;
desc.storage_buffer_count_ = 1;   // binding 0
desc.ray_tracing_scene_ = true;   // binding 1，storage image 之后
auto pipeline = device->createComputePipeline(desc);
```

shader 侧用 `#extension GL_EXT_ray_query : require`，声明 `layout(binding = N) uniform accelerationStructureEXT scene;`，N 等于 `storage_buffer_count_ + storage_image_count_`。GLSL 需用 `glslc --target-env=vulkan1.2` 编译。录制时先 `bindComputePipeline`，再 `bindComputeRayTracingScene(*scene, N)`，然后 dispatch。

`RayTracingInstanceDesc::geometry_` 是非所有权指针：几何必须存活到引用它的 `RayTracingScene` 销毁或下一次 `update` 之后。销毁几何前先更新 TLAS 移除该实例，否则 GPU 会访问已释放的加速结构。

`RayTracingScene::update` 会等待 GPU 空闲并同步重建 TLAS，适合测试与低频更新。几何只支持静态三角形列表；蒙皮、alpha 卡片、粒子需要调用方自行生成对应几何。实例统一禁用背面剔除，变换为 3x4 行主序。

## RHI 注意事项

- pass 不能嵌套。交换链 pass 与离屏 pass 二选一，`endPass` 之后才能开另一个。
- 离屏颜色格式必须与管线 `color_format_` 一致，否则验证层报错或画面全黑。
- 透明管线关闭深度写入；阴影 depth-only 管线 `color_attachment_ = false`、`sample_count_ = 1`。
- `readTexture` 会等待 GPU 空闲，只在测试和调试里用。
- `updateTexture` 内部等待 GPU 空闲；调用方仍要保证没有录制中的命令引用旧内容。
- 每帧写入的 GPU 资源要按 `frameSlot()` 选副本，否则会覆盖在途帧。
