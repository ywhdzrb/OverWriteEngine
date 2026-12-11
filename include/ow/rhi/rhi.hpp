// RHI（Render Hardware Interface）：后端无关的渲染抽象层。
// 职责：定义引擎渲染所需的全部能力——缓冲/纹理创建、图形管线、命令录制、帧交换——
//       由具体后端实现（当前唯一后端：Vulkan，见 rhi/vulkan.hpp）。
// 设计原则：
//   - 只抽象引擎实际用到的能力；等真实需求出现再扩展（有意的演进策略，不是遗漏）
//   - 公共接口不出现任何图形 API 的类型（上层代码不 include vulkan.h）
//   - 资源所有权：Device 工厂方法创建资源，调用方以 unique_ptr 持有；Device 最后销毁
//     （纹理/离屏目标析构会归还描述符，因此必须在 Device 存活期间销毁）
//   - 描述符布局是固定契约：set 0 = 帧级 uniform 缓冲，set 1 = 组合图像采样器。
//     管线按需声明（PipelineDesc::uniformBuffer_ / texture_），命令列表按槽位绑定。
//   - pass：交换链 pass 由 Device::beginSwapchainPass/endSwapchainPass 管理；
//     离屏 pass 由 CommandList::beginPass/endPass 管理。两者不能嵌套。
// 后端扩展：新后端 = 实现本文件接口 + 提供工厂函数（如 createVulkanDevice）
// 线程安全：无。帧操作与命令录制限主线程。

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <functional>
#include <memory>
#include <optional>
#include <vector>
#include <span>
#include <string_view>

namespace ow::rhi {

// 二维尺寸（像素）
struct Extent2D {
    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
};

// 顶点属性：32 位浮点分量；location 对应着色器输入
// 顶点分量格式（默认浮点；整型用于骨骼索引等）
enum class VertexFormat : std::uint8_t {
    Float,
    Uint,
};

struct VertexAttribute {
    std::uint32_t location_ = 0;
    std::uint32_t offset_ = 0;          // 字节偏移
    std::uint32_t componentCount_ = 3;  // 1..4
    VertexFormat format_ = VertexFormat::Float;
    std::uint32_t binding_ = 0;  // 0 = 顶点缓冲，1 = 实例缓冲
};

// 顶点布局：binding 0 = 顶点缓冲（PER_VERTEX），binding 1 = 实例缓冲（PER_INSTANCE，可选）
struct VertexLayout {
    std::uint32_t stride_ = 0;
    std::span<const VertexAttribute> attributes_{};
    std::uint32_t instance_stride_ = 0;  // >0 时启用实例缓冲；实例属性 binding_ 须为 1
};

// 缓冲用途：Uniform 缓冲由渲染器每帧写入（配合 Device::frameSlot 双缓冲避免写冲突）
enum class BufferUsage { Vertex, Index, Uniform, Indirect, Storage, StorageIndirect };

// 缓冲描述：数据先上传，之后副本即可释放
struct BufferDesc {
    BufferUsage usage_ = BufferUsage::Vertex;
    std::span<const std::byte> data_{};
    // data_ 为空时按该字节数分配未初始化缓冲（流式分块上传用）
    std::uint32_t size_ = 0;
    // 动态缓冲：内容每帧可变（后端使用主机可见内存 + 持久映射）；
    // 适用于每帧更新的几何（水面/粒子等）与 uniform 缓冲
    bool dynamic_ = false;
};

// 纹理像素格式（RGBA8，每个通道 1 字节）
enum class TextureFormat {
    Rgba8Unorm,   // 线性数据（法线图、遮罩等）
    Rgba8Srgb,    // 颜色贴图：采样时硬件自动解码到线性空间
    Bgra8Srgb,    // 与离屏场景颜色一致的 cube 捕获目标
    Rgba16Float,  // 线性半浮点（EXR 解码结果）
    Rgba32Float,  // HDR/环境贴图（每通道 float，线性）
    Rg32Uint,     // 可见性缓冲（32 位深度/ID + 备用通道）
    Bc7Unorm,     // BC7 压缩（线性；4x4 块，16 字节/块）
    Bc7Srgb,      // BC7 压缩（sRGB 颜色贴图）
};

// 材质纹理槽位：对应描述符 set = slot + 1（set0 是帧 UBO）
enum class TextureSlot : std::uint32_t {
    Albedo = 0,
    Normal = 1,
    MetallicRoughness = 2,
    Environment = 3,
    Irradiance = 4,
    Shadow = 5,
    Probe = 6,     // set7：探针 cube（samplerCube）
    Layer1 = 7,    // set8：地形 splat 层 1
    Layer2 = 8,    // set9：地形 splat 层 2
    SplatMap = 9,  // set10：地形 splat 权重图
    Emissive = 10, // set11：自发光贴图
    Occlusion = 11, // set12：环境光遮蔽贴图（R 通道）
    Sdf = 12,       // set13：场景 SDF（sampler3D，R 通道 = 世界空间距离）
    Gi = 14,        // set15：GI 累积纹理（屏幕空间 sampler2D；set14 留给 pass UBO）
    WorldGi = 15,   // set16：世界空间 GI 缓存（sampler3D）
    EmissiveFactor = 16,  // set17：自发光颜色因子（1x1 HDR，sampler2D）
    PrefilteredEnvironment = 17,  // set18：GGX 预过滤环境反射图集（sampler2D）
    Ssr = 18,  // set19：屏幕空间反射（RGB=反射色，A=命中掩码）
    ShadowMask = 19,  // set20：光追太阳阴影遮罩（R=可见度，1=无阴影）
    SceneDepth = 20,  // set21：上一帧场景深度（软粒子淡出）
    SdfLayer = 21,        // set22：SDF 体素材质层索引（sampler3D，R 通道）
    SdfAlbedoArray = 22,  // set23：SDF 材质 albedo 纹理数组（sampler2DArray）
    SdfNormalArray = 23,  // set24：SDF 材质法线纹理数组（sampler2DArray）
};

// 清屏色（线性空间；sRGB 交换链显示时由后端编码）
struct ClearColor {
    float red_ = 0.05f;
    float green_ = 0.05f;
    float blue_ = 0.07f;
    float alpha_ = 1.0f;
};

enum class SamplerAddressMode : std::uint8_t {
    Repeat,
    ClampToEdge,
    MirroredRepeat,
};

// 显式 mip 数据（BC7 等压缩纹理由 CPU 逐级压缩后上传）
struct TextureMipData {
    Extent2D size_{};
    std::span<const std::byte> pixels_{};
};

// 纹理描述：size_ 必须与像素数据长度一致（width * height * 4）
struct TextureDesc {
    Extent2D size_{};
    TextureFormat format_ = TextureFormat::Rgba8Srgb;
    std::span<const std::byte> pixels_{};
    // 生成完整 mip 链（棋盘地面等大纹理需要，否则远处闪烁）
    bool generateMipmaps_ = true;
    // cube 纹理：6 层（pixels 为 6 层连续数据，长度 = 6×宽×高×像素字节）。
    // 未压缩 cube 不支持 mip 链（generateMipmaps_ 被忽略）；BC7 cube 可用 mips_ 显示上传多级。
    bool cube_ = false;
    // storage image：允许计算着色器写入（布局 GENERAL，可同时被采样）
    bool storage_ = false;
    // 3D 纹理：volume_ = true 时 depth_ 为层数（pixels 为 depth 层连续数据，mip 链忽略）。
    // depth_ > 1 也自动视为 3D。
    bool volume_ = false;
    std::uint32_t depth_ = 1;
    // 2D 数组纹理：layers_ > 1 时创建 layerCount 层（pixels 为 layers 层连续数据）。
    // 与 cube_/volume_ 互斥；数组暂不支持 mip 链（generateMipmaps_ 被忽略）。
    std::uint32_t layers_ = 1;
    // 采样器状态：默认 repeat；纹理图集/预过滤环境需要 clamp 防止跨层采样
    SamplerAddressMode address_u_ = SamplerAddressMode::Repeat;
    SamplerAddressMode address_v_ = SamplerAddressMode::Repeat;
    SamplerAddressMode address_w_ = SamplerAddressMode::Repeat;
    // 各向异性过滤（1 = 关闭；设备不支持时后端自动降为 1）
    float anisotropy_ = 1.0f;
    // 显式 mip 链（仅压缩格式使用；非空时忽略 pixels_/generateMipmaps_）
    std::vector<TextureMipData> mips_;
};

// 离屏渲染目标格式
enum class RenderTargetFormat {
    Rgba8Unorm,
    Rgba8Srgb,
    Bgra8Unorm,
    Bgra8Srgb,     // 与 B8G8R8A8 交换链同格式（离屏场景颜色，管线格式才能匹配）
    Rgba16Float,   // HDR（Bloom/色调映射前的场景颜色）
    Depth32Float,  // 深度（阴影贴图/深度后处理）
};

struct RenderTargetDesc {
    Extent2D size_{};
    RenderTargetFormat format_ = RenderTargetFormat::Rgba8Srgb;
};

// 图形管线描述。着色器二进制格式由后端约定：Vulkan 后端要求 SPIR-V
struct PipelineDesc {
    std::span<const std::byte> vertexShader_{};
    std::span<const std::byte> fragmentShader_{};
    VertexLayout vertexLayout_{};
    bool depthTest_ = true;
    bool depthWrite_ = true;
    bool cullBack_ = true;
    // 推送常量字节数（0 = 不使用）。顶点阶段必用，需要时同时下发到片段阶段
    std::uint32_t pushConstantSize_ = 0;
    bool pushConstantsToFragment_ = false;
    // set 0 binding 0：帧级 uniform 缓冲（顶点 + 片段可见）
    bool uniformBuffer_ = false;
    // set 1 binding 0：组合图像采样器（片段可见）
    bool texture_ = false;
    // alpha 混合（srcAlpha, 1-srcAlpha）；透明 pass 使用
    bool blend_ = false;
    // 颜色附件数量：阴影等 depth-only 管线为 false
    bool color_attachment_ = true;
    // 颜色附件个数（MRT；<= 2，格式都取 color_format_）
    std::uint32_t color_attachment_count_ = 1;
    // 采样数覆盖（0 = 跟随交换链；depth-only 阴影管线用 1）
    std::uint32_t sample_count_ = 0;
    // 输出颜色格式覆盖（默认跟随交换链）。绘制到 HDR 离屏目标时必须与附件一致
    std::optional<RenderTargetFormat> color_format_{};
};

// 硬件光追（VK_KHR_acceleration_structure + VK_KHR_ray_query）最小接口。
// 顶点为连续 xyz 三元组；索引为空时按三角形列表处理。
struct RayTracingGeometryDesc {
    std::span<const float> vertices_{};
    std::span<const std::uint32_t> indices_{};
    bool opaque_ = true;
};

struct RayTracingInstanceDesc {
    const class RayTracingGeometry* geometry_ = nullptr;
    // 3x4 行主序变换（VkTransformMatrixKHR）
    std::array<float, 12> transform_{1.0f, 0.0f, 0.0f, 0.0f,
                                     0.0f, 1.0f, 0.0f, 0.0f,
                                     0.0f, 0.0f, 1.0f, 0.0f};
    std::uint32_t instance_mask_ = 0xFF;
    std::uint32_t instance_custom_index_ = 0;
};

class RayTracingGeometry {
public:
    virtual ~RayTracingGeometry() = default;
};

class RayTracingScene {
public:
    virtual ~RayTracingScene() = default;
    // 同步重建 TLAS（内部等待 GPU 空闲）；实例可引用已创建的几何。
    virtual void update(std::span<const RayTracingInstanceDesc> instances) = 0;
};

// 计算管线描述：set 0 = storage buffer 数组（binding 0..N-1，仅计算阶段可见）
struct ComputePipelineDesc {
    std::span<const std::byte> computeShader_{};
    std::uint32_t storage_buffer_count_ = 1;
    // 预分配的描述符集数量（同帧多个 dispatch 需要不同槽位，避免录制中互相覆盖）
    std::uint32_t max_descriptor_sets_ = 1;
    // 推送常量字节数（0 = 不使用；计算阶段可见）
    std::uint32_t pushConstantSize_ = 0;
    // set 1 = 单个 combined image sampler（深度/颜色纹理采样，如 HZB 生成）
    bool sampled_texture_ = false;
    // set 0 中 storage buffer 之后追加的 storage image 数量
    // （binding = storage_buffer_count_ + i）
    std::uint32_t storage_image_count_ = 0;
    // set 0 末尾追加 TLAS（binding = storage_buffer_count_ + storage_image_count_）
    bool ray_tracing_scene_ = false;
};

// GPU 缓冲（顶点/索引/uniform 共用；用途在创建时确定）
class Buffer {
public:
    Buffer() = default;
    virtual ~Buffer() = default;
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;
    Buffer(Buffer&&) = delete;
    Buffer& operator=(Buffer&&) = delete;

    // 更新内容：仅动态缓冲（BufferDesc::dynamic_ = true）支持；超出创建容量抛异常
    virtual void update(std::span<const std::byte> data) = 0;
    // 更新部分内容：从 offset 写入，offset + data.size() 不得超出容量；仅动态缓冲
    virtual void updateRange(std::span<const std::byte> data, std::uint32_t offset) = 0;
    // 读取内容（仅动态缓冲支持，测试/回读用）
    virtual void readRange(std::span<std::byte> out, std::uint32_t offset) const = 0;
    // 创建时的字节容量
    [[nodiscard]] virtual std::uint32_t size() const noexcept = 0;
};

// GPU 纹理（不可变内容；创建后直接进入着色器可读布局）
class Texture {
public:
    Texture() = default;
    virtual ~Texture() = default;
    Texture(const Texture&) = delete;
    Texture& operator=(const Texture&) = delete;
    Texture(Texture&&) = delete;
    Texture& operator=(Texture&&) = delete;

    [[nodiscard]] virtual Extent2D size() const noexcept = 0;
};

// 离屏渲染目标：可作为 pass 附件写入，也可作为纹理采样（继承 Texture）
class RenderTarget : public Texture {
public:
    RenderTarget() = default;
    ~RenderTarget() override = default;
    RenderTarget(const RenderTarget&) = delete;
    RenderTarget& operator=(const RenderTarget&) = delete;
    RenderTarget(RenderTarget&&) = delete;
    RenderTarget& operator=(RenderTarget&&) = delete;

    [[nodiscard]] virtual bool isDepth() const noexcept = 0;
};

// 一次离屏 pass：颜色附件（0..N）+ 可选深度附件；目标由调用方创建并持有
struct RenderPassDesc {
    std::span<RenderTarget* const> color_targets_{};
    RenderTarget* depth_target_ = nullptr;
    bool clear_color_enabled_ = true;
    bool clear_depth_ = true;
    ClearColor clear_color_{};
};

// pass 级 uniform 描述符集（set14）：内容在创建时绑定，之后不可变。
// 用途：独立通道（GI 等）拥有自己的 uniform，不与帧 UBO 共享描述符集。
class PassUniformSet {
public:
    PassUniformSet() = default;
    virtual ~PassUniformSet() = default;
    PassUniformSet(const PassUniformSet&) = delete;
    PassUniformSet& operator=(const PassUniformSet&) = delete;
    PassUniformSet(PassUniformSet&&) = delete;
    PassUniformSet& operator=(PassUniformSet&&) = delete;
};

// 图形管线（着色器 + 固定功能状态）
class Pipeline {
public:
    Pipeline() = default;
    virtual ~Pipeline() = default;
    Pipeline(const Pipeline&) = delete;
    Pipeline& operator=(const Pipeline&) = delete;
    Pipeline(Pipeline&&) = delete;
    Pipeline& operator=(Pipeline&&) = delete;
};

// 帧内命令录制（beginFrame 与 endFrame 之间有效）
class CommandList {
public:
    CommandList() = default;
    virtual ~CommandList() = default;
    CommandList(const CommandList&) = delete;
    CommandList& operator=(const CommandList&) = delete;
    CommandList(CommandList&&) = delete;
    CommandList& operator=(CommandList&&) = delete;

    virtual void bindPipeline(Pipeline& pipeline) = 0;
    virtual void bindVertexBuffer(Buffer& buffer) = 0;
    // binding 1：实例缓冲（PER_INSTANCE）；管线须声明 instance_stride_。
    // offset 为实例数据起始字节偏移（每批次一段连续实例数据）
    virtual void bindInstanceBuffer(Buffer& buffer, std::uint32_t offset = 0) = 0;
    virtual void bindIndexBuffer(Buffer& buffer) = 0;
    // set 0 binding 0：帧级 uniform 缓冲（须在 bindPipeline 之后调用）
    virtual void bindUniformBuffer(Buffer& buffer) = 0;
    // set14：pass 级 uniform 描述符集（GI 后处理等独立通道）。
    // 描述符集内容创建后不可变，绑定期间可安全录制多个通道。
    virtual void bindPassUniformSet(PassUniformSet& set) = 0;
    // set 0 binding 1：关节矩阵 uniform 缓冲（动态偏移，GPU 蒙皮用）。
    // offset 必须按设备 uniform 偏移对齐；每角色一个槽位。须在 bindPipeline 之后调用。
    virtual void bindJointBuffer(Buffer& buffer, std::uint32_t offset) = 0;
    // 纹理与采样器：slot 0=albedo(set1), 1=normal(set2), 2=metallicRoughness(set3),
    // 3=environment(set4), 4=irradiance(set5), 5=shadow(set6)
    virtual void bindTexture(Texture& texture, TextureSlot slot = TextureSlot::Albedo) = 0;
    // 推送常量：大小上限由后端保证（当前后端保底 128 字节）
    virtual void pushConstants(const void* data, std::uint32_t size) = 0;
    virtual void drawIndexed(std::uint32_t index_count) = 0;
    // 从索引缓冲的 first_index 开始绘制（首顶点偏移 vertex_offset，通常 0）；
    // 供每帧重排索引（透明逐三角形排序）复用同一缓冲。
    virtual void drawIndexedRange(std::uint32_t index_count, std::uint32_t first_index,
                                  std::int32_t vertex_offset = 0) = 0;
    // 实例化绘制：一次绘制 instance_count 份几何，实例属性由 binding 1 提供
    virtual void drawIndexedInstanced(std::uint32_t index_count,
                                      std::uint32_t instance_count) = 0;
    // 非索引绘制（全屏三角形等无顶点缓冲的几何）
    virtual void draw(std::uint32_t vertex_count) = 0;
    // 间接绘制：draw 参数从缓冲读取（每命令 20 字节：indexCount/instanceCount/
    // firstIndex/vertexOffset/firstInstance），一次提交 draw_count 个
    virtual void drawIndexedIndirect(Buffer& buffer, std::uint32_t offset,
                                     std::uint32_t draw_count, std::uint32_t stride) = 0;

    // 间接绘制（GPU 计数）：max_draw_count 为上限，实际数量由 count 缓冲（首 uint）决定
    virtual void drawIndexedIndirectCount(Buffer& indirect, std::uint32_t offset,
                                          Buffer& count, std::uint32_t count_offset,
                                          std::uint32_t max_draw_count,
                                          std::uint32_t stride) = 0;

    // 计算管线：绑定后绑定 storage buffer（set 0 binding）并 dispatch
    virtual void bindComputePipeline(Pipeline& pipeline) = 0;
    virtual void bindComputeStorageBuffer(Buffer& buffer, std::uint32_t binding,
                                          std::uint32_t set_slot = 0) = 0;
    // set 1（或指定 set）：采样纹理（纹理自带 descriptor set，与图形路径共用布局）
    virtual void bindComputeTexture(Texture& texture, std::uint32_t set_index = 1) = 0;
    // storage image 写入绑定（set0，binding 为 storage buffer 之后的槽位）
    virtual void bindComputeStorageImage(Texture& texture, std::uint32_t binding,
                                         std::uint32_t set_slot = 0) = 0;
    virtual void dispatch(std::uint32_t group_x, std::uint32_t group_y,
                          std::uint32_t group_z) = 0;
    // 绑定 TLAS 到计算管线 set0（binding 必须与 shader 布局一致）
    virtual void bindComputeRayTracingScene(RayTracingScene& scene, std::uint32_t binding,
                                            std::uint32_t set_slot = 0) {
        (void)scene; (void)binding; (void)set_slot;
        throw std::runtime_error("后端不支持硬件光追");
    }

    // 计算写入 → 后续顶点/绘制/间接读取的内存屏障（全局作用域）
    virtual void computeBarrier() = 0;

    // 离屏 pass：begin 后录制绘制，end 后附件自动转为可采样布局。
    // 交换链 pass 由 Device::beginSwapchainPass/endSwapchainPass 管理，二者不可嵌套。
    virtual void beginPass(const RenderPassDesc& pass) = 0;
    virtual void endPass() = 0;
};

// 原生 Vulkan 句柄：仅供调试 UI（Dear ImGui）等工具层使用，业务代码不得依赖。
// 非 Vulkan 后端返回全空。command_buffer_ 在 beginFrame 之后有效。
struct NativeVulkanHandles {
    void* instance_ = nullptr;
    void* physical_device_ = nullptr;
    void* device_ = nullptr;
    void* queue_ = nullptr;
    std::uint32_t queue_family_ = 0;
    std::uint32_t api_version_ = 0;
    void* command_buffer_ = nullptr;
    std::uint32_t min_image_count_ = 2;
    std::uint32_t image_count_ = 2;
    std::uint32_t color_format_ = 0;  // VkFormat 数值
    std::uint32_t sample_count_ = 1;  // MSAA 采样数
};

// 渲染设备：帧交换 + 资源工厂 + 命令录制入口
class Device {
public:
    Device() = default;
    virtual ~Device() = default;
    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;
    Device(Device&&) = delete;
    Device& operator=(Device&&) = delete;

    // 后端名（如 "Vulkan"）
    [[nodiscard]] virtual std::string_view backendName() const noexcept = 0;

    // 帧管理：beginFrame 获取交换链图像并开启录制；false = 本帧跳过（最小化/重建中）。
    // 注意：beginFrame 不开启渲染 pass；绘制前必须调用 beginSwapchainPass（或 beginPass 做离屏）。
    [[nodiscard]] virtual bool beginFrame() = 0;
    // 读回颜色纹理像素（行优先，左上原点）。仅调试与自动化测试用：
    // 内部提交一次性命令并等待 GPU 空闲。支持 RGBA8、Rgba16Float；
    // 3D 纹理（volume）支持 Rgba32Float：返回全部层的原始字节。
    virtual void readTexture(Texture& texture, std::vector<std::byte>& out_pixels) = 0;

    // 上传数据到缓冲的指定字节偏移。动态缓冲直接写映射内存；
    // 设备本地缓冲经暂存缓冲 + 队列拷贝（内部等待完成，用于分帧流式上传）。
    virtual void uploadBufferRange(Buffer& buffer, std::span<const std::byte> data,
                                   std::uint32_t offset) = 0;
    // 异步区间上传：使用持久暂存环 + 围栏，不等待 GPU；无空闲槽位返回 false。
    virtual bool uploadBufferRangeAsync(Buffer& buffer, std::span<const std::byte> data,
                                        std::uint32_t offset) = 0;
    // 回收已完成的暂存槽位
    virtual void pollUploads() = 0;
    // 等待全部在途上传完成（测试/关闭）
    virtual void waitUploads() = 0;

    // 覆盖纹理全部数据（当前用于场景 SDF 的 Rgba32Float volume）。
    // 内部等待 GPU 空闲；调用方保证已有帧的采样不再需要旧内容。
    virtual void updateTexture(Texture& texture, std::span<const std::byte> data) = 0;

    // 设置本帧的关节矩阵缓冲（set0 binding1，GPU 蒙皮）。
    // 必须在帧内第一条绑定 set0 的命令之前调用（通常在 beginFrame 之后立即调用）；
    // 录制开始后再更新会违反 Vulkan 描述符更新规则。
    virtual void setJointBuffer(Buffer& buffer) = 0;
    virtual void endFrame() = 0;
    // 交换链默认 pass（清屏 + 深度）；必须在 beginFrame 成功后调用
    virtual void beginSwapchainPass() = 0;
    virtual void endSwapchainPass() = 0;
    // 等待在途帧完成（退出前/外部同步）
    virtual void waitIdle() = 0;

    // 独立提交一段计算命令：不获取交换链图像、不呈现，返回时 GPU 已完成。
    // 用于帧外同步任务（GPU 排序、GPU 剔除预计算等）；record 内只能用计算绑定，
    // 不得开启 pass 或调用图形绑定。可每帧调用，内部复用临时命令池。
    virtual void submitCompute(const std::function<void(CommandList&)>& record) = 0;

    virtual void setClearColor(const ClearColor& color) = 0;
    [[nodiscard]] virtual Extent2D extent() const noexcept = 0;

    // 当前帧槽（0..1）：每帧写入的资源按此索引选副本，避免覆盖在途帧
    [[nodiscard]] virtual std::uint32_t frameSlot() const noexcept = 0;
    // 帧槽数量（每槽独立 GPU 资源，等于交换链图像数）
    [[nodiscard]] virtual std::uint32_t frameSlotCount() const noexcept = 0;
    // 引擎侧 GPU 内存记账：显式分配且未释放的字节数（诊断/长时回归用；
    // 不含驱动内部缓存与交换链图像）
    [[nodiscard]] virtual std::uint64_t allocatedMemoryBytes() const noexcept { return 0; }

    // 生成纹理完整 mip 链（2D/cube）。调用方保证纹理已无在途渲染。
    virtual void generateMipmaps(Texture& texture) {
        (void)texture;
        throw std::runtime_error("后端不支持 mip 生成");
    }

    // 渲染目标的采样数（MSAA；1 = 关闭）
    [[nodiscard]] virtual std::uint32_t sampleCount() const noexcept {
        return 1;
    }

    // 交换链颜色格式：离屏场景目标应使用同格式，管线格式才能匹配
    [[nodiscard]] virtual RenderTargetFormat swapchainFormat() const noexcept {
        return RenderTargetFormat::Rgba8Srgb;
    }

    // 资源工厂（所有权归调用方；Device 析构时等待空闲）
    [[nodiscard]] virtual std::unique_ptr<Buffer> createBuffer(const BufferDesc& desc) = 0;
    [[nodiscard]] virtual std::unique_ptr<Pipeline> createPipeline(const PipelineDesc& desc) = 0;
    // 硬件光追是否可用（扩展与特性均启用）
    [[nodiscard]] virtual bool rayTracingSupported() const noexcept { return false; }
    [[nodiscard]] virtual std::unique_ptr<RayTracingGeometry> createRayTracingGeometry(
        const RayTracingGeometryDesc& desc) {
        (void)desc;
        throw std::runtime_error("后端不支持硬件光追");
    }
    [[nodiscard]] virtual std::unique_ptr<RayTracingScene> createRayTracingScene() {
        throw std::runtime_error("后端不支持硬件光追");
    }

    [[nodiscard]] virtual std::unique_ptr<Pipeline> createComputePipeline(
        const ComputePipelineDesc& desc) = 0;
    [[nodiscard]] virtual std::unique_ptr<Texture> createTexture(const TextureDesc& desc) = 0;
    [[nodiscard]] virtual std::unique_ptr<RenderTarget> createRenderTarget(
        const RenderTargetDesc& desc) = 0;
    // 创建 pass 级 uniform 描述符集（set14，绑定给定缓冲；内容创建后不可变）。
    // buffer 必须晚于描述符集销毁。
    [[nodiscard]] virtual std::unique_ptr<PassUniformSet> createPassUniformSet(
        Buffer& buffer) = 0;

    // cube 纹理的单个面作为渲染目标（cube 必须 cube_=true；face 0..5）。
    // 面视图只用于渲染附件，不作为可采样纹理绑定。
    [[nodiscard]] virtual std::unique_ptr<RenderTarget> createCubeRenderTargetFace(
        Texture& cube, std::uint32_t face) {
        (void)cube;
        (void)face;
        throw std::runtime_error("后端不支持 cube 纹理渲染目标");
    }

    // cube 指定 mip/面的渲染目标（预过滤 probe 的逐级渲染用）；extent 为该级尺寸。
    [[nodiscard]] virtual std::unique_ptr<RenderTarget> createCubeRenderTargetFaceMip(
        Texture& cube, std::uint32_t face, std::uint32_t mip, Extent2D extent) {
        (void)cube;
        (void)face;
        (void)mip;
        (void)extent;
        throw std::runtime_error("后端不支持 cube mip 渲染目标");
    }

    // 当前帧命令录制（beginFrame 返回 true 后有效）
    [[nodiscard]] virtual CommandList& commandList() = 0;

    // 后端诊断：验证层错误数（无验证机制的后端返回 0）
    [[nodiscard]] virtual std::uint32_t validationErrorCount() const noexcept = 0;

    // 调试工具逃口（默认空实现，非 Vulkan 后端不必覆写）
    [[nodiscard]] virtual NativeVulkanHandles nativeVulkanHandles() const noexcept {
        return {};
    }
};

} // namespace ow::rhi
