// RHI（Render Hardware Interface）：后端无关的渲染抽象层。
// 职责：定义引擎渲染所需的全部能力——缓冲创建、图形管线、命令录制、帧交换——
//       由具体后端实现（当前唯一后端：Vulkan，见 rhi/vulkan.hpp）。
// 设计原则：
//   - 只抽象引擎实际用到的能力（当前无纹理/材质/多 pass；等真实需求出现再扩展，
//     避免凭空的空接口——这是有意的演进策略，不是遗漏）
//   - 公共接口不出现任何图形 API 的类型（上层代码不 include vulkan.h）
//   - 资源所有权：Device 工厂方法创建资源，调用方以 unique_ptr 持有；Device 最后销毁
// 后端扩展：新后端 = 实现本文件接口 + 提供工厂函数（如 createVulkanDevice）
// 线程安全：无。帧操作与命令录制限主线程。

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

namespace ow::rhi {

// 二维尺寸（像素）
struct Extent2D {
    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
};

// 顶点属性：32 位浮点分量；location 对应着色器输入
struct VertexAttribute {
    std::uint32_t location_ = 0;
    std::uint32_t offset_ = 0;          // 字节偏移
    std::uint32_t componentCount_ = 3;  // 1..4
};

// 顶点布局（单缓冲绑定）
struct VertexLayout {
    std::uint32_t stride_ = 0;
    std::span<const VertexAttribute> attributes_{};
};

enum class BufferUsage { Vertex, Index };

// 缓冲描述：数据先上传，之后副本即可释放
struct BufferDesc {
    BufferUsage usage_ = BufferUsage::Vertex;
    std::span<const std::byte> data_{};
    // 动态缓冲：内容每帧可变（后端使用主机可见内存 + 持久映射）；
    // 适用于每帧更新的几何（水面/粒子等）
    bool dynamic_ = false;
};

// 图形管线描述。着色器二进制格式由后端约定：Vulkan 后端要求 SPIR-V
struct PipelineDesc {
    std::span<const std::byte> vertexShader_{};
    std::span<const std::byte> fragmentShader_{};
    VertexLayout vertexLayout_{};
    bool depthTest_ = true;
    bool depthWrite_ = true;
    bool cullBack_ = true;
    // 顶点阶段推送常量字节数（0 = 不使用）
    std::uint32_t pushConstantSize_ = 0;
};

// 清屏色（线性空间；sRGB 交换链显示时由后端编码）
struct ClearColor {
    float red_ = 0.05f;
    float green_ = 0.05f;
    float blue_ = 0.07f;
    float alpha_ = 1.0f;
};

// GPU 缓冲（顶点/索引共用；用途在创建时确定）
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
    virtual void bindIndexBuffer(Buffer& buffer) = 0;
    // 推送常量：大小上限由后端保证（当前后端保底 128 字节）
    virtual void pushConstants(const void* data, std::uint32_t size) = 0;
    virtual void drawIndexed(std::uint32_t index_count) = 0;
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

    // 帧管理：beginFrame 获取交换链图像并开启录制；false = 本帧跳过（最小化/重建中）
    [[nodiscard]] virtual bool beginFrame() = 0;
    virtual void endFrame() = 0;
    // 等待在途帧完成（退出前/外部同步）
    virtual void waitIdle() = 0;

    virtual void setClearColor(const ClearColor& color) = 0;
    [[nodiscard]] virtual Extent2D extent() const noexcept = 0;

    // 资源工厂（所有权归调用方；Device 析构时等待空闲）
    [[nodiscard]] virtual std::unique_ptr<Buffer> createBuffer(const BufferDesc& desc) = 0;
    [[nodiscard]] virtual std::unique_ptr<Pipeline> createPipeline(const PipelineDesc& desc) = 0;

    // 当前帧命令录制（beginFrame 返回 true 后有效）
    [[nodiscard]] virtual CommandList& commandList() = 0;

    // 后端诊断：验证层错误数（无验证机制的后端返回 0）
    [[nodiscard]] virtual std::uint32_t validationErrorCount() const noexcept = 0;
};

} // namespace ow::rhi
