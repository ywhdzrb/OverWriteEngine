// Vulkan 后端：设备实现（帧管理、缓冲/纹理/管线工厂、命令录制）。
// 资源上传、管线创建逻辑适配自早期 gfx 模块的 Mesh/Renderer。
//
// 描述符布局（与 rhi.hpp 的契约一致）：
//   set 0 binding 0 = 帧级 uniform 缓冲（顶点 + 片段）
//   set 1 binding 0 = 组合图像采样器（片段）
// 纹理在创建时分配自己的 set 1，析构时归还到设备描述符池。

#include "vulkan_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <functional>
#include <stdexcept>
#include <vector>

#include "ow/rhi/vulkan.hpp"

namespace ow::rhi::vulkan_backend {
namespace {

void requireSuccess(VkResult result, const char* operation) {
    if (result != VK_SUCCESS) {
        throw std::runtime_error(std::format("{}失败：{}", operation, vkResultName(result)));
    }
}

// GPU 蒙皮：每角色关节矩阵槽位（64 字节矩阵 × 256 骨骼），与 skinned.vert 的数组容量一致
constexpr std::uint32_t kMaxJoints = 1360;
constexpr std::uint32_t kJointSlotBytes = kMaxJoints * 48;

struct RawBuffer {
    VkBuffer buffer_ = VK_NULL_HANDLE;
    VkDeviceMemory memory_ = VK_NULL_HANDLE;
};

void destroyRawBuffer(Context& context, RawBuffer& raw) noexcept {
    if (raw.memory_ != VK_NULL_HANDLE) {
        context.trackMemoryFree(raw.memory_);
        vkFreeMemory(context.device(), raw.memory_, nullptr);
    }
    if (raw.buffer_ != VK_NULL_HANDLE) {
        vkDestroyBuffer(context.device(), raw.buffer_, nullptr);
    }
    raw = {};
}

RawBuffer createRawBuffer(Context& context, VkDeviceSize size, VkBufferUsageFlags usage,
                          VkMemoryPropertyFlags memory_properties) {
    RawBuffer raw;
    VkBufferCreateInfo buffer_info{};
    buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer_info.size = size;
    buffer_info.usage = usage;
    buffer_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    requireSuccess(vkCreateBuffer(context.device(), &buffer_info, nullptr, &raw.buffer_),
                   "缓冲创建");

    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(context.device(), raw.buffer_, &requirements);
    VkMemoryAllocateInfo allocate_info{};
    allocate_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocate_info.allocationSize = requirements.size;
    allocate_info.memoryTypeIndex =
        context.findMemoryType(requirements.memoryTypeBits, memory_properties);
    // 带设备地址用途的缓冲必须声明 DEVICE_ADDRESS 分配标志（VUID-vkBindBufferMemory-bufferDeviceAddress-03339）
    VkMemoryAllocateFlagsInfo allocate_flags{};
    allocate_flags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
    allocate_flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    if ((usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) != 0) {
        allocate_info.pNext = &allocate_flags;
    }

    try {
        requireSuccess(vkAllocateMemory(context.device(), &allocate_info, nullptr, &raw.memory_),
                       "缓冲内存分配");
        context.trackMemoryAllocate(raw.memory_, allocate_info.allocationSize);
        requireSuccess(vkBindBufferMemory(context.device(), raw.buffer_, raw.memory_, 0),
                       "缓冲内存绑定");
    } catch (...) {
        destroyRawBuffer(context, raw);
        throw;
    }
    return raw;
}

// 一次性命令录制：创建临时命令池/缓冲，录制回调内容后提交并等待完成。
// 用于资源上传（缓冲拷贝、纹理上传与布局转换），不进入帧循环。
void submitOnce(Context& context, const std::function<void(VkCommandBuffer)>& record) {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    try {
        VkCommandPoolCreateInfo pool_info{};
        pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pool_info.queueFamilyIndex = context.graphicsFamily();
        requireSuccess(vkCreateCommandPool(context.device(), &pool_info, nullptr, &pool),
                       "上传命令池创建");

        VkCommandBufferAllocateInfo allocate_info{};
        allocate_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocate_info.commandPool = pool;
        allocate_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocate_info.commandBufferCount = 1;
        requireSuccess(vkAllocateCommandBuffers(context.device(), &allocate_info, &commands),
                       "上传命令缓冲分配");

        VkCommandBufferBeginInfo begin_info{};
        begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        requireSuccess(vkBeginCommandBuffer(commands, &begin_info), "开始上传录制");

        record(commands);

        requireSuccess(vkEndCommandBuffer(commands), "结束上传录制");

        VkFenceCreateInfo fence_info{};
        fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        requireSuccess(vkCreateFence(context.device(), &fence_info, nullptr, &fence),
                       "上传围栏创建");

        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &commands;
        requireSuccess(vkQueueSubmit(context.graphicsQueue(), 1, &submit, fence), "上传提交");
        requireSuccess(vkWaitForFences(context.device(), 1, &fence, VK_TRUE, UINT64_MAX),
                       "等待上传完成");
    } catch (...) {
        if (fence != VK_NULL_HANDLE) {
            vkDestroyFence(context.device(), fence, nullptr);
        }
        if (pool != VK_NULL_HANDLE) {
            vkDestroyCommandPool(context.device(), pool, nullptr);
        }
        throw;
    }
    vkDestroyFence(context.device(), fence, nullptr);
    vkDestroyCommandPool(context.device(), pool, nullptr);
}

constexpr VkDeviceSize kUploadSlotBytes = 1U << 20;

// 一次性命令：把暂存缓冲拷贝到设备缓冲并等待完成
void copyBufferOnce(Context& context, VkBuffer source, VkBuffer destination, VkDeviceSize size) {
    submitOnce(context, [&](VkCommandBuffer commands) {
        VkBufferCopy copy{};
        copy.size = size;
        vkCmdCopyBuffer(commands, source, destination, 1, &copy);
    });
}

VkFormat vertexFormat(std::uint32_t component_count, VertexFormat format) noexcept {
    if (format == VertexFormat::Uint) {
        switch (component_count) {
            case 1:
                return VK_FORMAT_R32_UINT;
            case 2:
                return VK_FORMAT_R32G32_UINT;
            case 4:
                return VK_FORMAT_R32G32B32A32_UINT;
            default:
                return VK_FORMAT_R32G32B32_UINT;
        }
    }
    switch (component_count) {
        case 1:
            return VK_FORMAT_R32_SFLOAT;
        case 2:
            return VK_FORMAT_R32G32_SFLOAT;
        case 4:
            return VK_FORMAT_R32G32B32A32_SFLOAT;
        default:
            return VK_FORMAT_R32G32B32_SFLOAT;
    }
}

VkFormat textureFormat(TextureFormat format) noexcept {
    switch (format) {
        case TextureFormat::Rgba8Unorm:
            return VK_FORMAT_R8G8B8A8_UNORM;
        case TextureFormat::Bgra8Srgb:
            return VK_FORMAT_B8G8R8A8_SRGB;
        case TextureFormat::Rgba16Float:
            return VK_FORMAT_R16G16B16A16_SFLOAT;
        case TextureFormat::Rgba32Float:
            return VK_FORMAT_R32G32B32A32_SFLOAT;
        case TextureFormat::Rg32Uint:
            return VK_FORMAT_R32G32_UINT;
        case TextureFormat::Bc7Unorm:
            return VK_FORMAT_BC7_UNORM_BLOCK;
        case TextureFormat::Bc7Srgb:
            return VK_FORMAT_BC7_SRGB_BLOCK;
        case TextureFormat::Rgba8Srgb:
        default:
            return VK_FORMAT_R8G8B8A8_SRGB;
    }
}

std::size_t vkFormatPixelBytes(VkFormat format) noexcept {
    switch (format) {
        case VK_FORMAT_R32G32B32A32_SFLOAT:
            return 16U;
        case VK_FORMAT_R16G16B16A16_SFLOAT:
            return 8U;
        case VK_FORMAT_R32G32_UINT:
            return 8U;
        default:
            return 4U;
    }
}

std::uint32_t texturePixelBytes(TextureFormat format) noexcept {
    switch (format) {
        case TextureFormat::Rgba16Float:
            return 8U;
        case TextureFormat::Rgba32Float:
            return 16U;
        case TextureFormat::Rg32Uint:
            return 8U;
        case TextureFormat::Bc7Unorm:
        case TextureFormat::Bc7Srgb:
            return 16U;  // 每 4x4 块 16 字节；实际计算走 blockBytes
        default:
            return 4U;
    }
}

bool isBc7Format(TextureFormat format) noexcept {
    return format == TextureFormat::Bc7Unorm || format == TextureFormat::Bc7Srgb;
}

std::size_t compressedLayerBytes(Extent2D size) noexcept {
    const std::size_t blocks_x = (static_cast<std::size_t>(size.width_) + 3U) / 4U;
    const std::size_t blocks_y = (static_cast<std::size_t>(size.height_) + 3U) / 4U;
    return blocks_x * blocks_y * 16U;
}

// 图像布局转换屏障（单级；mip 级别逐个处理，便于追踪每一级的实际布局）
void transitionImageLayout(VkCommandBuffer commands, VkImage image, VkImageAspectFlags aspect,
                           std::uint32_t mip_level, VkImageLayout old_layout,
                           VkImageLayout new_layout, VkAccessFlags src_access,
                           VkAccessFlags dst_access, VkPipelineStageFlags src_stage,
                           VkPipelineStageFlags dst_stage, std::uint32_t layer_count = 1U) {
    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = old_layout;
    barrier.newLayout = new_layout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange.aspectMask = aspect;
    barrier.subresourceRange.baseMipLevel = mip_level;
    barrier.subresourceRange.levelCount = 1;
    barrier.subresourceRange.baseArrayLayer = 0;
    barrier.subresourceRange.layerCount = layer_count;
    barrier.srcAccessMask = src_access;
    barrier.dstAccessMask = dst_access;
    vkCmdPipelineBarrier(commands, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
}

} // namespace

// ===== 缓冲 =====

class VulkanBuffer final : public Buffer {
public:
    VulkanBuffer(Context& context, const BufferDesc& desc) : context_(context) {
        const VkDeviceSize requested_size =
            desc.data_.empty() ? static_cast<VkDeviceSize>(desc.size_) : desc.data_.size();
        if (requested_size == 0) {
            throw std::runtime_error("缓冲数据不能为空");
        }
        VkBufferUsageFlags usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
        switch (desc.usage_) {
            case BufferUsage::Vertex:
                usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
                break;
            case BufferUsage::Index:
                usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
                break;
            case BufferUsage::Uniform:
                usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
                break;
            case BufferUsage::Indirect:
                usage = VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
                break;
            case BufferUsage::Storage:
                usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
                break;
            case BufferUsage::StorageIndirect:
                usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
                break;
        }
        size_ = requested_size;

        if (desc.dynamic_) {
            // 动态缓冲：主机可见 + 持久映射，update() 直接写入
            try {
                buffer_ = createRawBuffer(context_, size_, usage,
                                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                              VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
                requireSuccess(
                    vkMapMemory(context_.device(), buffer_.memory_, 0, size_, 0, &mapped_),
                    "动态缓冲映射");
                if (!desc.data_.empty()) {
                    std::memcpy(mapped_, desc.data_.data(), static_cast<std::size_t>(size_));
                }
            } catch (...) {
                destroy();
                throw;
            }
            return;
        }

        // 静态缓冲：暂存上传 → 设备本地（数据为空时仅分配，供流式分块上传）
        RawBuffer staging{};
        try {
            const VkBufferUsageFlags target_usage =
                usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            buffer_ = createRawBuffer(context_, size_, target_usage,
                                      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            if (!desc.data_.empty()) {
                staging = createRawBuffer(context_, size_, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                              VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
                void* mapped = nullptr;
                requireSuccess(
                    vkMapMemory(context_.device(), staging.memory_, 0, size_, 0, &mapped),
                    "暂存缓冲映射");
                std::memcpy(mapped, desc.data_.data(), static_cast<std::size_t>(size_));
                vkUnmapMemory(context_.device(), staging.memory_);
                copyBufferOnce(context_, staging.buffer_, buffer_.buffer_, size_);
            }
        } catch (...) {
            destroy();
            destroyRawBuffer(context_, staging);
            throw;
        }
        destroyRawBuffer(context_, staging);
    }

    ~VulkanBuffer() override {
        destroy();
    }

    void update(std::span<const std::byte> data) override {
        if (mapped_ == nullptr) {
            throw std::runtime_error("非动态缓冲不支持内容更新");
        }
        if (data.size() > size_) {
            throw std::runtime_error("动态缓冲更新超出创建容量");
        }
        std::memcpy(mapped_, data.data(), data.size());
    }

    void updateRange(std::span<const std::byte> data, std::uint32_t offset) override {
        if (mapped_ == nullptr) {
            throw std::runtime_error("非动态缓冲不支持内容更新");
        }
        if (static_cast<std::uint64_t>(offset) + data.size() > size_) {
            throw std::runtime_error("动态缓冲区间更新超出创建容量");
        }
        std::memcpy(static_cast<std::byte*>(mapped_) + offset, data.data(), data.size());
    }

    void readRange(std::span<std::byte> out, std::uint32_t offset) const override {
        if (mapped_ == nullptr) {
            throw std::runtime_error("非动态缓冲不支持读取");
        }
        if (static_cast<std::uint64_t>(offset) + out.size() > size_) {
            throw std::runtime_error("读取区间超出创建容量");
        }
        std::memcpy(out.data(), static_cast<const std::byte*>(mapped_) + offset, out.size());
    }

    [[nodiscard]] std::uint32_t size() const noexcept override {
        return static_cast<std::uint32_t>(size_);
    }

    [[nodiscard]] bool isDynamic() const noexcept { return mapped_ != nullptr; }

    [[nodiscard]] VkBuffer handle() const noexcept {
        return buffer_.buffer_;
    }

private:
    void destroy() noexcept {
        if (mapped_ != nullptr && buffer_.memory_ != VK_NULL_HANDLE) {
            vkUnmapMemory(context_.device(), buffer_.memory_);
            mapped_ = nullptr;
        }
        destroyRawBuffer(context_, buffer_);
    }

    Context& context_;
    RawBuffer buffer_{};
    void* mapped_ = nullptr;
    VkDeviceSize size_ = 0;
};

// ===== 纹理 =====

class VulkanTexture final : public Texture {
public:
    VulkanTexture(Context& context, VkDescriptorPool descriptor_pool,
                  VkDescriptorSetLayout descriptor_layout, const TextureDesc& desc)
        : context_(context), descriptor_pool_(descriptor_pool), size_(desc.size_) {
        if (desc.size_.width_ == 0 || desc.size_.height_ == 0) {
            throw std::runtime_error("纹理尺寸不能为零");
        }
        const bool compressed = isBc7Format(desc.format_);
        pixel_bytes_ = texturePixelBytes(desc.format_);
        cube_ = desc.cube_;
        volume_ = desc.volume_ || desc.depth_ > 1;
        storage_ = desc.storage_;
        depth_ = volume_ ? (desc.depth_ > 0 ? desc.depth_ : 1U) : 1U;
        layers_ = cube_ ? 6U : std::max(desc.layers_, 1U);
        const bool array = !cube_ && !volume_ && desc.layers_ > 1U;
        if (volume_ && desc.layers_ > 1U) {
            throw std::runtime_error("纹理不能同时是 3D 与数组");
        }
        if (compressed) {
            if (desc.mips_.empty()) {
                throw std::runtime_error("BC7 纹理要求提供显式 mip 链");
            }
            for (std::size_t level = 0; level < desc.mips_.size(); ++level) {
                const TextureMipData& mip = desc.mips_[level];
                const Extent2D expected{
                    std::max(1U, desc.size_.width_ >> level),
                    std::max(1U, desc.size_.height_ >> level)};
                const std::size_t mip_depth =
                    volume_ ? static_cast<std::size_t>(
                                  std::max(1U, depth_ >> level))
                            : 1U;
                const std::size_t mip_layers = volume_ ? mip_depth : layers_;
                if (mip.size_.width_ != expected.width_ ||
                    mip.size_.height_ != expected.height_ ||
                    mip.pixels_.size() <
                        compressedLayerBytes(mip.size_) * mip_layers) {
                    throw std::runtime_error("BC7 mip 尺寸或数据长度非法");
                }
            }
        } else {
            const std::size_t layer_bytes =
                static_cast<std::size_t>(desc.size_.width_) *
                static_cast<std::size_t>(desc.size_.height_) * pixel_bytes_;
            const std::size_t expected = layer_bytes * layers_ * depth_;
            if (!desc.pixels_.empty() && desc.pixels_.size() < expected) {
                throw std::runtime_error("纹理像素数据长度不足");
            }
            if (desc.pixels_.empty() && desc.mips_.empty() && !cube_) {
                throw std::runtime_error("2D 纹理必须提供像素数据（cube 可留空由渲染填充）");
            }
        }

        format_ = textureFormat(desc.format_);
        VkFormatProperties properties{};
        vkGetPhysicalDeviceFormatProperties(context_.physicalDevice(), format_, &properties);
        if ((properties.optimalTilingFeatures &
             VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) == 0) {
            throw std::runtime_error("设备不支持请求的纹理格式");
        }

        mip_levels_ = desc.mips_.empty()
                          ? 1U
                          : static_cast<std::uint32_t>(desc.mips_.size());
        if (desc.mips_.empty() && desc.generateMipmaps_ && !volume_ && !array) {
            const std::uint32_t max_dimension = std::max(desc.size_.width_, desc.size_.height_);
            mip_levels_ = static_cast<std::uint32_t>(std::floor(std::log2(max_dimension))) + 1;
            // 浮点格式不一定支持 blit（mipmap 生成），不支持时退回单级
            VkFormatProperties props{};
            vkGetPhysicalDeviceFormatProperties(context_.physicalDevice(), format_, &props);
            const VkFormatFeatureFlags blit_features =
                VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
            if ((props.optimalTilingFeatures & blit_features) != blit_features) {
                mip_levels_ = 1;
            }
        }

        try {
            createImage(desc.size_, mip_levels_);
            if (!desc.mips_.empty()) {
                uploadMips(desc.mips_);
            } else if (!desc.pixels_.empty()) {
                uploadPixels(desc.pixels_, desc.size_);
            }
            createSampler(mip_levels_, desc);
            createDescriptor(descriptor_layout);
        } catch (...) {
            destroy();
            throw;
        }
    }

    ~VulkanTexture() override {
        if (descriptor_set_ != VK_NULL_HANDLE && descriptor_pool_ != VK_NULL_HANDLE) {
            vkFreeDescriptorSets(context_.device(), descriptor_pool_, 1, &descriptor_set_);
            descriptor_set_ = VK_NULL_HANDLE;
        }
        destroy();
    }

    [[nodiscard]] Extent2D size() const noexcept override {
        return size_;
    }

    [[nodiscard]] VkDescriptorSet descriptorSet() const noexcept {
        return descriptor_set_;
    }

    [[nodiscard]] VkImage image() const noexcept {
        return image_;
    }

    [[nodiscard]] VkImageView view() const noexcept {
        return view_;
    }

    [[nodiscard]] VkFormat format() const noexcept {
        return format_;
    }

    [[nodiscard]] bool isCube() const noexcept {
        return cube_;
    }

    [[nodiscard]] bool isVolume() const noexcept {
        return volume_;
    }

    [[nodiscard]] std::uint32_t depth() const noexcept {
        return depth_;
    }

    [[nodiscard]] std::size_t pixelBytes() const noexcept {
        return pixel_bytes_;
    }

    // 覆盖整张纹理的数据（单级、非 cube；调用方保证无在途使用）
    void updatePixels(std::span<const std::byte> pixels) {
        if (cube_ || mip_levels_ > 1) {
            throw std::runtime_error("纹理增量上传仅支持单级非 cube 纹理");
        }
        const VkDeviceSize byte_size =
            static_cast<VkDeviceSize>(size_.width_) * size_.height_ * depth_ * pixel_bytes_;
        if (pixels.size() < byte_size) {
            throw std::runtime_error("纹理增量上传数据长度不足");
        }
        RawBuffer staging = createRawBuffer(context_, byte_size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        try {
            void* mapped = nullptr;
            requireSuccess(vkMapMemory(context_.device(), staging.memory_, 0, byte_size, 0, &mapped),
                           "纹理上传缓冲映射");
            std::memcpy(mapped, pixels.data(), static_cast<std::size_t>(byte_size));
            vkUnmapMemory(context_.device(), staging.memory_);
            submitOnce(context_, [&](VkCommandBuffer commands) {
                transitionImageLayout(commands, image_, VK_IMAGE_ASPECT_COLOR_BIT, 0,
                                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                      VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                      VK_PIPELINE_STAGE_TRANSFER_BIT);
                VkBufferImageCopy copy{};
                copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                copy.imageExtent = {size_.width_, size_.height_, depth_};
                vkCmdCopyBufferToImage(commands, staging.buffer_, image_,
                                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
                transitionImageLayout(commands, image_, VK_IMAGE_ASPECT_COLOR_BIT, 0,
                                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                      VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                                      VK_PIPELINE_STAGE_TRANSFER_BIT,
                                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            });
        } catch (...) {
            destroyRawBuffer(context_, staging);
            throw;
        }
        destroyRawBuffer(context_, staging);
    }

    // 生成完整 mip 链（2D 单层 / cube 六层逐层 blit）；用于捕获后的环境 cube。
    // 调用方保证 image 当前为 SHADER_READ 布局（渲染/上传完成之后）。
    void generateMipmaps() {
        if (mip_levels_ <= 1) {
            return;
        }
        const std::uint32_t layer_count = cube_ ? 6U : 1U;
        const VkImageLayout final_layout =
            storage_ ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        const VkAccessFlags final_access =
            storage_ ? (VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT)
                     : VK_ACCESS_SHADER_READ_BIT;
        submitOnce(context_, [&](VkCommandBuffer commands) {
            // 单级 mip 的布局转换（transitionLayer 固定操作第 0 级）
            const auto transition_mip = [&](std::uint32_t layer, std::uint32_t level,
                                            VkImageLayout old_layout, VkImageLayout new_layout,
                                            VkAccessFlags src_access, VkAccessFlags dst_access,
                                            VkPipelineStageFlags src_stage,
                                            VkPipelineStageFlags dst_stage) {
                VkImageMemoryBarrier barrier{};
                barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                barrier.oldLayout = old_layout;
                barrier.newLayout = new_layout;
                barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                barrier.image = image_;
                barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, level, 1, layer, 1};
                barrier.srcAccessMask = src_access;
                barrier.dstAccessMask = dst_access;
                vkCmdPipelineBarrier(commands, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr,
                                     1, &barrier);
            };
            for (std::uint32_t layer = 0; layer < layer_count; ++layer) {
                // 基级：SHADER_READ → TRANSFER_SRC（作为 blit 源）
                transitionLayer(commands, layer, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                                VK_PIPELINE_STAGE_TRANSFER_BIT);
                std::int32_t source_width = static_cast<std::int32_t>(size_.width_);
                std::int32_t source_height = static_cast<std::int32_t>(size_.height_);
                for (std::uint32_t level = 1; level < mip_levels_; ++level) {
                    // 目标级：未定义 → TRANSFER_DST
                    transition_mip(layer, level, VK_IMAGE_LAYOUT_UNDEFINED,
                                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                                   VK_ACCESS_TRANSFER_WRITE_BIT,
                                   VK_PIPELINE_STAGE_TRANSFER_BIT,
                                   VK_PIPELINE_STAGE_TRANSFER_BIT);
                    const std::int32_t target_width = std::max(source_width / 2, 1);
                    const std::int32_t target_height = std::max(source_height / 2, 1);
                    VkImageBlit blit{};
                    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level - 1, layer, 1};
                    blit.srcOffsets[1] = {source_width, source_height, 1};
                    blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, layer, 1};
                    blit.dstOffsets[1] = {target_width, target_height, 1};
                    vkCmdBlitImage(commands, image_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   image_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                                   VK_FILTER_LINEAR);
                    // 生成级回到 TRANSFER_SRC：下一级 blit 直接以它为源。
                    // 关键：若这里转 SHADER_READ，下一轮 blit 声明的源布局与实际不符。
                    transition_mip(layer, level, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                                   VK_PIPELINE_STAGE_TRANSFER_BIT,
                                   VK_PIPELINE_STAGE_TRANSFER_BIT);
                    source_width = target_width;
                    source_height = target_height;
                }
                // 所有生成级：TRANSFER_SRC → 最终采样布局
                for (std::uint32_t level = 1; level < mip_levels_; ++level) {
                    transition_mip(layer, level, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   final_layout, VK_ACCESS_TRANSFER_READ_BIT, final_access,
                                   VK_PIPELINE_STAGE_TRANSFER_BIT,
                                   VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
                }
                // 基级回到最终布局（storage image 则转 GENERAL，供计算写入）
                transitionLayer(commands, layer, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                final_layout, VK_ACCESS_TRANSFER_READ_BIT, final_access,
                                VK_PIPELINE_STAGE_TRANSFER_BIT,
                                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
            }
            if (storage_ && mip_levels_ == 1) {
                // 单级 storage 纹理：基级直接从 TRANSFER_DST 转 GENERAL
                transitionLayer(commands, 0, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                VK_IMAGE_LAYOUT_GENERAL,
                                VK_ACCESS_TRANSFER_WRITE_BIT,
                                VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
                                VK_PIPELINE_STAGE_TRANSFER_BIT,
                                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            }
        });
    }


private:
    void createImage(Extent2D size, std::uint32_t mip_levels) {
        VkImageCreateInfo image_info{};
        image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        image_info.imageType = volume_ ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
        image_info.extent = {size.width_, size.height_, depth_};
        image_info.mipLevels = mip_levels;
        image_info.arrayLayers = layers_;
        image_info.flags = cube_ ? static_cast<VkImageCreateFlags>(
                                      VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT)
                                 : static_cast<VkImageCreateFlags>(0);
        image_info.format = format_;
        image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
        image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        image_info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                           VK_IMAGE_USAGE_SAMPLED_BIT |
                           (storage_ ? static_cast<VkImageUsageFlags>(
                                           VK_IMAGE_USAGE_STORAGE_BIT)
                                     : static_cast<VkImageUsageFlags>(0)) |
                           // cube 由 captureEnvironmentProbe 逐面渲染，需要颜色附件；
                           // BC7 不支持颜色附件，仅作为采样 cube 使用
                           (cube_ && format_ != VK_FORMAT_BC7_UNORM_BLOCK &&
                                    format_ != VK_FORMAT_BC7_SRGB_BLOCK
                                ? static_cast<VkImageUsageFlags>(
                                      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
                                : static_cast<VkImageUsageFlags>(0));
        image_info.samples = VK_SAMPLE_COUNT_1_BIT;
        image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        requireSuccess(vkCreateImage(context_.device(), &image_info, nullptr, &image_), "纹理创建");

        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(context_.device(), image_, &requirements);
        VkMemoryAllocateInfo allocate_info{};
        allocate_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocate_info.allocationSize = requirements.size;
        allocate_info.memoryTypeIndex = context_.findMemoryType(
            requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        requireSuccess(vkAllocateMemory(context_.device(), &allocate_info, nullptr, &memory_),
                       "纹理内存分配");
        context_.trackMemoryAllocate(memory_, allocate_info.allocationSize);
        requireSuccess(vkBindImageMemory(context_.device(), image_, memory_, 0), "纹理内存绑定");

        VkImageViewCreateInfo view_info{};
        view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view_info.image = image_;
        view_info.viewType = volume_ ? VK_IMAGE_VIEW_TYPE_3D
                             : cube_ ? VK_IMAGE_VIEW_TYPE_CUBE
                             : layers_ > 1U ? VK_IMAGE_VIEW_TYPE_2D_ARRAY
                                            : VK_IMAGE_VIEW_TYPE_2D;
        view_info.format = format_;
        view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        view_info.subresourceRange.baseMipLevel = 0;
        view_info.subresourceRange.levelCount = mip_levels;
        view_info.subresourceRange.baseArrayLayer = 0;
        view_info.subresourceRange.layerCount = layers_;
        requireSuccess(vkCreateImageView(context_.device(), &view_info, nullptr, &view_),
                       "纹理视图创建");
    }

    // cube 上传：6 层逐层 transition + 一次多层拷贝（mip 禁用）
    void uploadCubePixels(std::span<const std::byte> pixels, Extent2D size) {
        const VkDeviceSize layer_bytes = static_cast<VkDeviceSize>(size.width_) *
                                         static_cast<VkDeviceSize>(size.height_) * pixel_bytes_;
        const VkDeviceSize total_bytes = layer_bytes * 6U;
        RawBuffer staging = createRawBuffer(context_, total_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        try {
            void* mapped = nullptr;
            requireSuccess(
                vkMapMemory(context_.device(), staging.memory_, 0, total_bytes, 0, &mapped),
                "cube 暂存映射");
            std::memcpy(mapped, pixels.data(), static_cast<std::size_t>(total_bytes));
            vkUnmapMemory(context_.device(), staging.memory_);
            submitOnce(context_, [&](VkCommandBuffer commands) {
                for (std::uint32_t layer = 0; layer < 6; ++layer) {
                    transitionLayer(commands, layer, VK_IMAGE_LAYOUT_UNDEFINED,
                                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                                    VK_ACCESS_TRANSFER_WRITE_BIT,
                                    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                    VK_PIPELINE_STAGE_TRANSFER_BIT);
                }
                VkBufferImageCopy copy{};
                copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 6};
                copy.imageExtent = {size.width_, size.height_, depth_};
                vkCmdCopyBufferToImage(commands, staging.buffer_, image_,
                                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
                for (std::uint32_t layer = 0; layer < 6; ++layer) {
                    transitionLayer(commands, layer, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                                    VK_PIPELINE_STAGE_TRANSFER_BIT,
                                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
                }
            });
        } catch (...) {
            destroyRawBuffer(context_, staging);
            throw;
        }
        destroyRawBuffer(context_, staging);
    }

    void transitionLayer(VkCommandBuffer commands, std::uint32_t layer,
                         VkImageLayout old_layout, VkImageLayout new_layout,
                         VkAccessFlags src_access, VkAccessFlags dst_access,
                         VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage) {
        VkImageMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.oldLayout = old_layout;
        barrier.newLayout = new_layout;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image_;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, layer, 1};
        barrier.srcAccessMask = src_access;
        barrier.dstAccessMask = dst_access;
        vkCmdPipelineBarrier(commands, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1,
                             &barrier);
    }

    // 逐 mip 上传（BC7 块压缩）：每级一块 staging，统一提交一次
    void uploadMips(const std::vector<TextureMipData>& mips) {
        std::vector<RawBuffer> staging(mips.size());
        const bool compressed = format_ == VK_FORMAT_BC7_UNORM_BLOCK ||
                                format_ == VK_FORMAT_BC7_SRGB_BLOCK;
        const auto layerBytes = [&](Extent2D size) -> std::size_t {
            if (compressed) {
                return compressedLayerBytes(size);
            }
            return static_cast<std::size_t>(size.width_) * size.height_ * pixel_bytes_;
        };
        try {
            for (std::size_t level = 0; level < mips.size(); ++level) {
                const std::size_t mip_depth =
                    volume_ ? static_cast<std::size_t>(
                                  std::max(1U, depth_ >> level))
                            : 1U;
                const std::size_t mip_layers = volume_ ? mip_depth : layers_;
                const std::size_t bytes =
                    layerBytes(mips[level].size_) * mip_layers;
                if (mips[level].pixels_.size() < bytes) {
                    throw std::runtime_error("mip 像素数据长度不足");
                }
                staging[level] = createRawBuffer(
                    context_, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
                void* mapped = nullptr;
                requireSuccess(vkMapMemory(context_.device(), staging[level].memory_, 0,
                                           bytes, 0, &mapped),
                               "mip 暂存映射");
                std::memcpy(mapped, mips[level].pixels_.data(), bytes);
                vkUnmapMemory(context_.device(), staging[level].memory_);
            }
            submitOnce(context_, [&](VkCommandBuffer commands) {
                for (std::size_t level = 0; level < mips.size(); ++level) {
                    transitionImageLayout(
                        commands, image_, VK_IMAGE_ASPECT_COLOR_BIT,
                        static_cast<std::uint32_t>(level), VK_IMAGE_LAYOUT_UNDEFINED,
                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                        VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT, layers_);
                    VkBufferImageCopy region{};
                    region.imageSubresource = {
                        VK_IMAGE_ASPECT_COLOR_BIT, static_cast<std::uint32_t>(level), 0,
                        layers_};
                    const std::size_t region_depth =
                        volume_ ? static_cast<std::size_t>(std::max(1U, depth_ >> level))
                                : 1U;
                    region.imageExtent = {mips[level].size_.width_,
                                          mips[level].size_.height_,
                                          static_cast<std::uint32_t>(region_depth)};
                    vkCmdCopyBufferToImage(commands, staging[level].buffer_, image_,
                                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                                           &region);
                    transitionImageLayout(
                        commands, image_, VK_IMAGE_ASPECT_COLOR_BIT,
                        static_cast<std::uint32_t>(level),
                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, layers_);
                }
            });
        } catch (...) {
            for (RawBuffer& raw : staging) {
                destroyRawBuffer(context_, raw);
            }
            throw;
        }
        for (RawBuffer& raw : staging) {
            destroyRawBuffer(context_, raw);
        }
    }

    void uploadPixels(std::span<const std::byte> pixels, Extent2D size) {
        if (cube_) {
            uploadCubePixels(pixels, size);
            return;
        }
        const VkDeviceSize byte_size = static_cast<VkDeviceSize>(size.width_) *
                                       static_cast<VkDeviceSize>(size.height_) * pixel_bytes_ *
                                       depth_ * layers_;
        RawBuffer staging = createRawBuffer(context_, byte_size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        try {
            void* mapped = nullptr;
            requireSuccess(vkMapMemory(context_.device(), staging.memory_, 0, byte_size, 0, &mapped),
                           "纹理暂存映射");
            std::memcpy(mapped, pixels.data(), static_cast<std::size_t>(byte_size));
            vkUnmapMemory(context_.device(), staging.memory_);

            submitOnce(context_, [&](VkCommandBuffer commands) {
                // 1. 全部 mip 从 UNDEFINED 转为 TRANSFER_DST（接收拷贝与 blit 目标）
                for (std::uint32_t level = 0; level < mip_levels_; ++level) {
                    transitionImageLayout(commands, image_, VK_IMAGE_ASPECT_COLOR_BIT, level,
                                          VK_IMAGE_LAYOUT_UNDEFINED,
                                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                                          VK_ACCESS_TRANSFER_WRITE_BIT,
                                          VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                          VK_PIPELINE_STAGE_TRANSFER_BIT, layers_);
                }

                // 2. 基级：缓冲 → 图像
                VkBufferImageCopy copy{};
                copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                copy.imageSubresource.mipLevel = 0;
                copy.imageSubresource.baseArrayLayer = 0;
                copy.imageSubresource.layerCount = layers_;
                copy.imageExtent = {size.width_, size.height_, depth_};
                vkCmdCopyBufferToImage(commands, staging.buffer_, image_,
                                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);

                if (mip_levels_ > 1) {
                    // 3. 逐级 blit：上一级在作为源之前从 TRANSFER_DST 转为 TRANSFER_SRC；
                    //    目标级保持 TRANSFER_DST，直到它自己成为下一轮的源
                    std::int32_t source_width = static_cast<std::int32_t>(size.width_);
                    std::int32_t source_height = static_cast<std::int32_t>(size.height_);
                    for (std::uint32_t level = 1; level < mip_levels_; ++level) {
                        transitionImageLayout(
                            commands, image_, VK_IMAGE_ASPECT_COLOR_BIT, level - 1,
                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                            layers_);

                        const std::int32_t target_width = std::max(source_width / 2, 1);
                        const std::int32_t target_height = std::max(source_height / 2, 1);

                        VkImageBlit blit{};
                        blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                        blit.srcSubresource.mipLevel = level - 1;
                        blit.srcSubresource.layerCount = 1;
                        blit.srcOffsets[1] = {source_width, source_height, 1};
                        blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                        blit.dstSubresource.mipLevel = level;
                        blit.dstSubresource.layerCount = 1;
                        blit.dstOffsets[1] = {target_width, target_height, 1};
                        vkCmdBlitImage(commands, image_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                       image_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                                       VK_FILTER_LINEAR);

                        source_width = target_width;
                        source_height = target_height;
                    }
                }

                // 4. 全部 mip 转为着色器只读：
                //    除最后一级外均已转为 TRANSFER_SRC，最后一级仍是 TRANSFER_DST
                for (std::uint32_t level = 0; level < mip_levels_; ++level) {
                    const bool is_last = (level + 1 == mip_levels_);
                    transitionImageLayout(
                        commands, image_, VK_IMAGE_ASPECT_COLOR_BIT, level,
                        is_last ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL
                                : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        storage_ ? VK_IMAGE_LAYOUT_GENERAL
                                 : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        is_last ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_TRANSFER_READ_BIT,
                        storage_ ? (VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT)
                                 : VK_ACCESS_SHADER_READ_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT,
                        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, layers_);
                }
            });
        } catch (...) {
            destroyRawBuffer(context_, staging);
            throw;
        }
        destroyRawBuffer(context_, staging);
    }

    void createSampler(std::uint32_t mip_levels, const TextureDesc& desc) {
        const auto addressMode = [](SamplerAddressMode mode) {
            switch (mode) {
            case SamplerAddressMode::ClampToEdge:
                return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            case SamplerAddressMode::MirroredRepeat:
                return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
            case SamplerAddressMode::Repeat:
            default:
                return VK_SAMPLER_ADDRESS_MODE_REPEAT;
            }
        };
        float anisotropy = 1.0f;
        if (context_.samplerAnisotropySupported() && desc.anisotropy_ > 1.0f) {
            anisotropy = std::clamp(desc.anisotropy_, 1.0f,
                                    context_.maxSamplerAnisotropy());
        }
        VkSamplerCreateInfo sampler_info{};
        sampler_info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        sampler_info.magFilter = VK_FILTER_LINEAR;
        sampler_info.minFilter = VK_FILTER_LINEAR;
        sampler_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
        sampler_info.addressModeU = addressMode(desc.address_u_);
        sampler_info.addressModeV = addressMode(desc.address_v_);
        sampler_info.addressModeW = addressMode(desc.address_w_);
        sampler_info.anisotropyEnable = anisotropy > 1.0f ? VK_TRUE : VK_FALSE;
        sampler_info.maxAnisotropy = anisotropy;
        sampler_info.minLod = 0.0f;
        sampler_info.maxLod = static_cast<float>(mip_levels);
        requireSuccess(vkCreateSampler(context_.device(), &sampler_info, nullptr, &sampler_),
                       "采样器创建");
    }

    void createDescriptor(VkDescriptorSetLayout layout) {
        VkDescriptorSetAllocateInfo allocate_info{};
        allocate_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocate_info.descriptorPool = descriptor_pool_;
        allocate_info.descriptorSetCount = 1;
        allocate_info.pSetLayouts = &layout;
        requireSuccess(vkAllocateDescriptorSets(context_.device(), &allocate_info, &descriptor_set_),
                       "纹理描述符分配");

        VkDescriptorImageInfo image_info{};
        image_info.sampler = sampler_;
        image_info.imageView = view_;
        image_info.imageLayout =
            storage_ ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = descriptor_set_;
        write.dstBinding = 0;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.descriptorCount = 1;
        write.pImageInfo = &image_info;
        vkUpdateDescriptorSets(context_.device(), 1, &write, 0, nullptr);
    }

    void destroy() noexcept {
        if (sampler_ != VK_NULL_HANDLE) {
            vkDestroySampler(context_.device(), sampler_, nullptr);
            sampler_ = VK_NULL_HANDLE;
        }
        if (view_ != VK_NULL_HANDLE) {
            vkDestroyImageView(context_.device(), view_, nullptr);
            view_ = VK_NULL_HANDLE;
        }
        if (memory_ != VK_NULL_HANDLE) {
            context_.trackMemoryFree(memory_);
            vkFreeMemory(context_.device(), memory_, nullptr);
            memory_ = VK_NULL_HANDLE;
        }
        if (image_ != VK_NULL_HANDLE) {
            vkDestroyImage(context_.device(), image_, nullptr);
            image_ = VK_NULL_HANDLE;
        }
    }

    Context& context_;
    VkDescriptorPool descriptor_pool_ = VK_NULL_HANDLE;
    VkImage image_ = VK_NULL_HANDLE;
    VkDeviceMemory memory_ = VK_NULL_HANDLE;
    VkImageView view_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorSet descriptor_set_ = VK_NULL_HANDLE;
    VkFormat format_ = VK_FORMAT_UNDEFINED;
    Extent2D size_{};
    std::uint32_t mip_levels_ = 1;
    std::uint32_t pixel_bytes_ = 4;
    bool cube_ = false;
    bool volume_ = false;
    bool storage_ = false;

public:
    [[nodiscard]] bool storageMode() const noexcept { return storage_; }

    std::uint32_t depth_ = 1;
    std::uint32_t layers_ = 1;
};

// ===== 离屏渲染目标 =====

VkFormat renderTargetFormat(RenderTargetFormat format) noexcept {
    switch (format) {
        case RenderTargetFormat::Rgba8Unorm:
            return VK_FORMAT_R8G8B8A8_UNORM;
        case RenderTargetFormat::Bgra8Unorm:
            return VK_FORMAT_B8G8R8A8_UNORM;
        case RenderTargetFormat::Bgra8Srgb:
            return VK_FORMAT_B8G8R8A8_SRGB;
        case RenderTargetFormat::Rgba16Float:
            return VK_FORMAT_R16G16B16A16_SFLOAT;
        case RenderTargetFormat::Depth32Float:
            return VK_FORMAT_D32_SFLOAT;
        case RenderTargetFormat::Rgba8Srgb:
        default:
            return VK_FORMAT_R8G8B8A8_SRGB;
    }
}

class VulkanRenderTarget final : public RenderTarget {
public:
    VulkanRenderTarget(Context& context, VkDescriptorPool descriptor_pool,
                       VkDescriptorSetLayout texture_layout, const RenderTargetDesc& desc)
        : context_(context), descriptor_pool_(descriptor_pool), size_(desc.size_),
          depth_(desc.format_ == RenderTargetFormat::Depth32Float) {
        if (size_.width_ == 0 || size_.height_ == 0) {
            throw std::runtime_error("离屏渲染目标尺寸不能为零");
        }
        format_ = renderTargetFormat(desc.format_);
        try {
            createImage();
            createSampler();
            createDescriptor(texture_layout);
        } catch (...) {
            destroy();
            throw;
        }
    }

    // cube 面视图：引用外部 image（不拥有），只创建 2D 层视图；
    // 采样走 cube 纹理本身，面视图仅作为渲染附件
    VulkanRenderTarget(Context& context, VkImage image, VkFormat format, Extent2D size,
                       std::uint32_t face, std::uint32_t mip = 0)
        : context_(context), size_(size), face_(face), mip_(mip) {
        image_ = image;
        format_ = format;
        owning_ = false;
        try {
            VkImageViewCreateInfo view_info{};
            view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            view_info.image = image_;
            view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
            view_info.format = format_;
            view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, mip_, 1, face_, 1};
            requireSuccess(
                vkCreateImageView(context_.device(), &view_info, nullptr, &view_),
                "cube 面视图创建");
        } catch (...) {
            destroy();
            throw;
        }
    }

    ~VulkanRenderTarget() override {
        if (descriptor_set_ != VK_NULL_HANDLE && descriptor_pool_ != VK_NULL_HANDLE) {
            vkFreeDescriptorSets(context_.device(), descriptor_pool_, 1, &descriptor_set_);
            descriptor_set_ = VK_NULL_HANDLE;
        }
        destroy();
    }

    [[nodiscard]] Extent2D size() const noexcept override {
        return size_;
    }

    [[nodiscard]] bool isDepth() const noexcept override {
        return depth_;
    }

    [[nodiscard]] VkDescriptorSet descriptorSet() const noexcept {
        return descriptor_set_;
    }

    [[nodiscard]] VkImageView view() const noexcept {
        return view_;
    }

    [[nodiscard]] VkImage image() const noexcept {
        return image_;
    }


    [[nodiscard]] VkFormat format() const noexcept {
        return format_;
    }

    // pass 开始时转为附件布局；之前若被采样则从 SHADER_READ 转回
    void transitionToAttachment(VkCommandBuffer commands) {
        const VkImageLayout target_layout =
            depth_ ? VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL
                   : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        if (layout_ == target_layout) {
            return;
        }
        VkAccessFlags source_access = 0;
        VkPipelineStageFlags source_stage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        if (layout_ == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
            source_access = VK_ACCESS_SHADER_READ_BIT;
            source_stage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        }
        const VkAccessFlags destination_access =
            depth_ ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
                   : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        const VkPipelineStageFlags destination_stage =
            depth_ ? (VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                      VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT)
                   : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        transition(commands, target_layout, source_access, destination_access, source_stage,
                   destination_stage);
    }

    // pass 结束：附件转 SHADER_READ_ONLY，供 bindTexture 采样
    void transitionToSampled(VkCommandBuffer commands) {
        if (layout_ == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
            return;
        }
        const VkAccessFlags source_access =
            depth_ ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
                   : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        const VkPipelineStageFlags source_stage =
            depth_ ? VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT
                   : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        transition(commands, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, source_access,
                   VK_ACCESS_SHADER_READ_BIT, source_stage,
                   VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    }

private:
    void transition(VkCommandBuffer commands, VkImageLayout new_layout, VkAccessFlags src_access,
                    VkAccessFlags dst_access, VkPipelineStageFlags src_stage,
                    VkPipelineStageFlags dst_stage) {
        VkImageMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.oldLayout = layout_;
        barrier.newLayout = new_layout;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image_;
        barrier.subresourceRange.aspectMask =
            depth_ ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        barrier.subresourceRange.baseMipLevel = mip_;
        barrier.subresourceRange.levelCount = 1;
        barrier.subresourceRange.baseArrayLayer = face_;
        barrier.subresourceRange.layerCount = 1;
        barrier.srcAccessMask = src_access;
        barrier.dstAccessMask = dst_access;
        vkCmdPipelineBarrier(commands, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr, 1,
                             &barrier);
        layout_ = new_layout;
    }

    void createImage() {
        VkImageCreateInfo image_info{};
        image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        image_info.imageType = VK_IMAGE_TYPE_2D;
        image_info.format = format_;
        image_info.extent = {size_.width_, size_.height_, 1};
        image_info.mipLevels = 1;
        image_info.arrayLayers = 1;
        image_info.samples = VK_SAMPLE_COUNT_1_BIT;
        image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
        image_info.usage = depth_
                               ? (VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                                  VK_IMAGE_USAGE_SAMPLED_BIT |
                                  VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                  VK_IMAGE_USAGE_TRANSFER_DST_BIT)
                               : (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                  VK_IMAGE_USAGE_SAMPLED_BIT |
                                  VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                  VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        requireSuccess(vkCreateImage(context_.device(), &image_info, nullptr, &image_),
                       "离屏目标图像创建");

        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(context_.device(), image_, &requirements);
        VkMemoryAllocateInfo allocate_info{};
        allocate_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocate_info.allocationSize = requirements.size;
        allocate_info.memoryTypeIndex = context_.findMemoryType(
            requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        requireSuccess(vkAllocateMemory(context_.device(), &allocate_info, nullptr, &memory_),
                       "离屏目标内存分配");
        context_.trackMemoryAllocate(memory_, allocate_info.allocationSize);
        requireSuccess(vkBindImageMemory(context_.device(), image_, memory_, 0),
                       "离屏目标内存绑定");

        VkImageViewCreateInfo view_info{};
        view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view_info.image = image_;
        view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view_info.format = format_;
        view_info.subresourceRange = {depth_ ? VK_IMAGE_ASPECT_DEPTH_BIT
                                             : VK_IMAGE_ASPECT_COLOR_BIT,
                                      0, 1, 0, 1};
        requireSuccess(vkCreateImageView(context_.device(), &view_info, nullptr, &view_),
                       "离屏目标视图创建");
    }

    void createSampler() {
        VkSamplerCreateInfo sampler_info{};
        sampler_info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        sampler_info.magFilter = depth_ ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
        sampler_info.minFilter = depth_ ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
        sampler_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sampler_info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sampler_info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sampler_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        requireSuccess(vkCreateSampler(context_.device(), &sampler_info, nullptr, &sampler_),
                       "离屏目标采样器创建");
    }

    void createDescriptor(VkDescriptorSetLayout layout) {
        VkDescriptorSetAllocateInfo allocate_info{};
        allocate_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocate_info.descriptorPool = descriptor_pool_;
        allocate_info.descriptorSetCount = 1;
        allocate_info.pSetLayouts = &layout;
        requireSuccess(
            vkAllocateDescriptorSets(context_.device(), &allocate_info, &descriptor_set_),
            "离屏目标描述符分配");

        VkDescriptorImageInfo image_info{};
        image_info.sampler = sampler_;
        image_info.imageView = view_;
        image_info.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = descriptor_set_;
        write.dstBinding = 0;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.descriptorCount = 1;
        write.pImageInfo = &image_info;
        vkUpdateDescriptorSets(context_.device(), 1, &write, 0, nullptr);
    }

    void destroy() noexcept {
        if (sampler_ != VK_NULL_HANDLE) {
            vkDestroySampler(context_.device(), sampler_, nullptr);
            sampler_ = VK_NULL_HANDLE;
        }
        if (view_ != VK_NULL_HANDLE) {
            vkDestroyImageView(context_.device(), view_, nullptr);
            view_ = VK_NULL_HANDLE;
        }
        if (owning_) {
            if (memory_ != VK_NULL_HANDLE) {
                context_.trackMemoryFree(memory_);
                vkFreeMemory(context_.device(), memory_, nullptr);
                memory_ = VK_NULL_HANDLE;
            }
            if (image_ != VK_NULL_HANDLE) {
                vkDestroyImage(context_.device(), image_, nullptr);
                image_ = VK_NULL_HANDLE;
            }
        } else {
            image_ = VK_NULL_HANDLE;
            memory_ = VK_NULL_HANDLE;
        }
    }

    Context& context_;
    VkDescriptorPool descriptor_pool_ = VK_NULL_HANDLE;
    VkImage image_ = VK_NULL_HANDLE;
    VkDeviceMemory memory_ = VK_NULL_HANDLE;
    VkImageView view_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorSet descriptor_set_ = VK_NULL_HANDLE;
    VkFormat format_ = VK_FORMAT_UNDEFINED;
    Extent2D size_{};
    bool depth_ = false;
    VkImageLayout layout_ = VK_IMAGE_LAYOUT_UNDEFINED;
    // 面视图模式：不拥有 image/memory；face_ 用于 transition 的层索引
    bool owning_ = true;
    std::uint32_t face_ = 0;
    std::uint32_t mip_ = 0;
};

// ===== 管线 =====

class VulkanPipeline final : public Pipeline {
public:
    VulkanPipeline(Context& context, VkFormat color_format, VkSampleCountFlagBits sample_count,
                   VkDescriptorSetLayout set0_layout, VkDescriptorSetLayout set1_layout,
                   VkDescriptorSetLayout pass_layout, const PipelineDesc& desc)
        : context_(context) {
        VkShaderModule vertex_module = createShaderModule(desc.vertexShader_);
        VkShaderModule fragment_module = createShaderModule(desc.fragmentShader_);
        try {
            VkPipelineShaderStageCreateInfo stages[2]{};
            stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
            stages[0].module = vertex_module;
            stages[0].pName = "main";
            stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
            stages[1].module = fragment_module;
            stages[1].pName = "main";

            VkPushConstantRange push_range{};
            push_range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
            if (desc.pushConstantsToFragment_) {
                push_range.stageFlags |= VK_SHADER_STAGE_FRAGMENT_BIT;
            }
            push_range.size = desc.pushConstantSize_;
            push_stage_flags_ = push_range.stageFlags;

            // set0 = 帧 UBO；set1..13 = 材质/环境/阴影/探针/splat/自发光/AO/SDF 纹理槽位；
            // set14 = pass 级 UBO（GI 等独立通道）；set15/16 = GI；
            // set17 = 自发光颜色因子；set18 = GGX 预过滤环境；set19 = SSR；
            // set20 = 阴影遮罩；set21 = 场景深度；set22/23/24 = SDF 层索引、
            // albedo 数组与法线数组
            const VkDescriptorSetLayout layouts[25] = {
                set0_layout, set1_layout, set1_layout, set1_layout, set1_layout,
                set1_layout, set1_layout, set1_layout, set1_layout, set1_layout,
                set1_layout, set1_layout, set1_layout, set1_layout, pass_layout,
                set1_layout, set1_layout, set1_layout, set1_layout, set1_layout,
                set1_layout, set1_layout, set1_layout, set1_layout, set1_layout};
            VkPipelineLayoutCreateInfo layout_info{};
            layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
            layout_info.setLayoutCount = 25;
            layout_info.pSetLayouts = layouts;
            if (desc.pushConstantSize_ > 0) {
                layout_info.pushConstantRangeCount = 1;
                layout_info.pPushConstantRanges = &push_range;
            }
            requireSuccess(
                vkCreatePipelineLayout(context_.device(), &layout_info, nullptr, &layout_),
                "管线布局创建");

            const bool has_vertex_input =
                desc.vertexLayout_.stride_ > 0 && !desc.vertexLayout_.attributes_.empty();
            const bool has_instance_input = desc.vertexLayout_.instance_stride_ > 0;
            VkVertexInputBindingDescription bindings[2]{};
            std::uint32_t binding_count = 0;
            if (has_vertex_input) {
                bindings[binding_count].binding = 0;
                bindings[binding_count].stride = desc.vertexLayout_.stride_;
                bindings[binding_count].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
                ++binding_count;
            }
            if (has_instance_input) {
                bindings[binding_count].binding = 1;
                bindings[binding_count].stride = desc.vertexLayout_.instance_stride_;
                bindings[binding_count].inputRate = VK_VERTEX_INPUT_RATE_INSTANCE;
                ++binding_count;
            }

            std::vector<VkVertexInputAttributeDescription> attributes;
            attributes.reserve(desc.vertexLayout_.attributes_.size());
            for (const VertexAttribute& attribute : desc.vertexLayout_.attributes_) {
                VkVertexInputAttributeDescription description{};
                description.location = attribute.location_;
                description.binding = attribute.binding_;
                description.format = vertexFormat(attribute.componentCount_, attribute.format_);
                description.offset = attribute.offset_;
                attributes.push_back(description);
            }

            VkPipelineVertexInputStateCreateInfo vertex_input{};
            vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
            vertex_input.vertexBindingDescriptionCount = binding_count;
            vertex_input.pVertexBindingDescriptions = binding_count > 0 ? bindings : nullptr;
            vertex_input.vertexAttributeDescriptionCount =
                attributes.empty() ? 0 : static_cast<std::uint32_t>(attributes.size());
            vertex_input.pVertexAttributeDescriptions =
                attributes.empty() ? nullptr : attributes.data();

            VkPipelineInputAssemblyStateCreateInfo input_assembly{};
            input_assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
            input_assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

            VkPipelineViewportStateCreateInfo viewport_state{};
            viewport_state.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
            viewport_state.viewportCount = 1;
            viewport_state.scissorCount = 1;

            VkPipelineRasterizationStateCreateInfo rasterization{};
            rasterization.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
            rasterization.polygonMode = VK_POLYGON_MODE_FILL;
            rasterization.cullMode = desc.cullBack_ ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE;
            rasterization.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
            rasterization.lineWidth = 1.0f;

            const VkSampleCountFlagBits pipeline_samples =
                desc.sample_count_ > 0
                    ? static_cast<VkSampleCountFlagBits>(desc.sample_count_)
                    : sample_count;
            VkPipelineMultisampleStateCreateInfo multisample{};
            multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
            multisample.rasterizationSamples = pipeline_samples;

            VkPipelineDepthStencilStateCreateInfo depth_stencil{};
            depth_stencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
            depth_stencil.depthTestEnable = desc.depthTest_ ? VK_TRUE : VK_FALSE;
            depth_stencil.depthWriteEnable = desc.depthWrite_ ? VK_TRUE : VK_FALSE;
            depth_stencil.depthCompareOp = VK_COMPARE_OP_LESS;
            depth_stencil.stencilTestEnable = VK_FALSE;

            VkPipelineColorBlendAttachmentState blend_attachment{};
            blend_attachment.blendEnable = desc.blend_ ? VK_TRUE : VK_FALSE;
            blend_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            blend_attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            blend_attachment.colorBlendOp = VK_BLEND_OP_ADD;
            blend_attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            blend_attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            blend_attachment.alphaBlendOp = VK_BLEND_OP_ADD;
            blend_attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                              VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

            const std::uint32_t color_count =
                desc.color_attachment_ ? std::clamp(desc.color_attachment_count_, 1U, 2U) : 0U;
            std::array<VkPipelineColorBlendAttachmentState, 2> blend_attachments{};
            for (std::uint32_t i = 0; i < color_count; ++i) {
                blend_attachments[i] = blend_attachment;
            }
            VkPipelineColorBlendStateCreateInfo color_blend{};
            color_blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
            color_blend.attachmentCount = color_count;
            color_blend.pAttachments = blend_attachments.data();

            const VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT,
                                                     VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo dynamic{};
            dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
            dynamic.dynamicStateCount = 2;
            dynamic.pDynamicStates = dynamic_states;

            std::array<VkFormat, 2> color_formats{color_format, color_format};
            VkPipelineRenderingCreateInfo rendering{};
            rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
            rendering.colorAttachmentCount = color_count;
            rendering.pColorAttachmentFormats =
                color_count > 0 ? color_formats.data() : nullptr;
            rendering.depthAttachmentFormat = Swapchain::DEPTH_FORMAT;

            VkGraphicsPipelineCreateInfo pipeline_info{};
            pipeline_info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
            pipeline_info.pNext = &rendering;
            pipeline_info.stageCount = 2;
            pipeline_info.pStages = stages;
            pipeline_info.pVertexInputState = &vertex_input;
            pipeline_info.pInputAssemblyState = &input_assembly;
            pipeline_info.pViewportState = &viewport_state;
            pipeline_info.pRasterizationState = &rasterization;
            pipeline_info.pMultisampleState = &multisample;
            pipeline_info.pDepthStencilState = &depth_stencil;
            pipeline_info.pColorBlendState = &color_blend;
            pipeline_info.pDynamicState = &dynamic;
            pipeline_info.layout = layout_;

            requireSuccess(vkCreateGraphicsPipelines(context_.device(), VK_NULL_HANDLE, 1,
                                                     &pipeline_info, nullptr, &pipeline_),
                           "图形管线创建");
        } catch (...) {
            vkDestroyShaderModule(context_.device(), fragment_module, nullptr);
            vkDestroyShaderModule(context_.device(), vertex_module, nullptr);
            throw;
        }
        vkDestroyShaderModule(context_.device(), fragment_module, nullptr);
        vkDestroyShaderModule(context_.device(), vertex_module, nullptr);
    }

    ~VulkanPipeline() override {
        if (pipeline_ != VK_NULL_HANDLE) {
            vkDestroyPipeline(context_.device(), pipeline_, nullptr);
        }
        if (layout_ != VK_NULL_HANDLE) {
            vkDestroyPipelineLayout(context_.device(), layout_, nullptr);
        }
    }

    [[nodiscard]] VkPipeline handle() const noexcept {
        return pipeline_;
    }

    [[nodiscard]] VkPipelineLayout layout() const noexcept {
        return layout_;
    }

    [[nodiscard]] VkShaderStageFlags pushStageFlags() const noexcept {
        return push_stage_flags_;
    }

private:
    VkShaderModule createShaderModule(std::span<const std::byte> code) const {
        VkShaderModuleCreateInfo create_info{};
        create_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        create_info.codeSize = code.size();
        create_info.pCode = reinterpret_cast<const std::uint32_t*>(code.data());
        VkShaderModule module = VK_NULL_HANDLE;
        requireSuccess(vkCreateShaderModule(context_.device(), &create_info, nullptr, &module),
                       "着色器模块创建");
        return module;
    }

    Context& context_;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    VkShaderStageFlags push_stage_flags_ = VK_SHADER_STAGE_VERTEX_BIT;
};

// ===== 硬件光追 =====

// 查询缓冲的 GPU 设备地址（TLAS 实例数据与 BLAS 构建输入必需）
VkDeviceAddress bufferDeviceAddress(Context& context, VkBuffer buffer) {
    VkBufferDeviceAddressInfo info{};
    info.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
    info.buffer = buffer;
    return context.rayTracing().get_buffer_address(context.device(), &info);
}

// 主机可见且带设备地址的缓冲：一次性构建数据直接写入，省去暂存拷贝
RawBuffer createAddressBuffer(Context& context, std::span<const std::byte> bytes,
                              VkBufferUsageFlags usage) {
    RawBuffer raw = createRawBuffer(
        context, static_cast<VkDeviceSize>(bytes.size()),
        usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    try {
        void* mapped = nullptr;
        requireSuccess(vkMapMemory(context.device(), raw.memory_, 0, VK_WHOLE_SIZE, 0, &mapped),
                       "光追输入缓冲映射");
        std::memcpy(mapped, bytes.data(), bytes.size());
        vkUnmapMemory(context.device(), raw.memory_);
    } catch (...) {
        destroyRawBuffer(context, raw);
        throw;
    }
    return raw;
}

// 构建加速结构后插入全局内存屏障，保证后续 TLAS 构建与光追查询可见
void accelerationStructureBarrier(VkCommandBuffer commands) {
    VkMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR |
                            VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                         VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &barrier, 0, nullptr, 0, nullptr);
}

// 底层加速结构：顶点/索引常驻，创建时同步构建 BLAS
class VulkanRayTracingGeometry final : public RayTracingGeometry {
public:
    VulkanRayTracingGeometry(Context& context, const RayTracingGeometryDesc& desc)
        : context_(context) {
        if (desc.vertices_.size() < 9 || desc.vertices_.size() % 3 != 0) {
            throw std::runtime_error("光追几何顶点必须是 xyz 三元组且至少 1 个三角形");
        }
        vertex_count_ = static_cast<std::uint32_t>(desc.vertices_.size() / 3);
        if (desc.indices_.empty()) {
            if (vertex_count_ % 3 != 0) {
                throw std::runtime_error("光追几何无索引时顶点数必须是 3 的倍数");
            }
            primitive_count_ = vertex_count_ / 3;
        } else {
            if (desc.indices_.size() % 3 != 0) {
                throw std::runtime_error("光追几何索引数必须是 3 的倍数");
            }
            primitive_count_ = static_cast<std::uint32_t>(desc.indices_.size() / 3);
        }
        if (primitive_count_ == 0) {
            throw std::runtime_error("光追几何至少需要 1 个三角形");
        }
        opaque_ = desc.opaque_;
        try {
            vertex_buffer_ = createAddressBuffer(
                context_, std::as_bytes(desc.vertices_),
                VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR);
            if (!desc.indices_.empty()) {
                index_buffer_ = createAddressBuffer(
                    context_, std::as_bytes(desc.indices_),
                    VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR);
            }
            build();
        } catch (...) {
            destroy();
            throw;
        }
    }

    ~VulkanRayTracingGeometry() override { destroy(); }

    VulkanRayTracingGeometry(const VulkanRayTracingGeometry&) = delete;
    VulkanRayTracingGeometry& operator=(const VulkanRayTracingGeometry&) = delete;

    [[nodiscard]] VkAccelerationStructureKHR handle() const noexcept {
        return acceleration_structure_;
    }
    [[nodiscard]] VkDeviceAddress deviceAddress() const noexcept { return device_address_; }

private:
    void build() {
        const RayTracingApi& api = context_.rayTracing();
        VkAccelerationStructureGeometryTrianglesDataKHR triangles{};
        triangles.sType =
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
        triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
        triangles.vertexData.deviceAddress = bufferDeviceAddress(context_, vertex_buffer_.buffer_);
        triangles.vertexStride = 3 * sizeof(float);
        triangles.maxVertex = vertex_count_ - 1;
        triangles.indexType =
            index_buffer_.buffer_ != VK_NULL_HANDLE ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_NONE_KHR;
        if (index_buffer_.buffer_ != VK_NULL_HANDLE) {
            triangles.indexData.deviceAddress = bufferDeviceAddress(context_, index_buffer_.buffer_);
        }

        VkAccelerationStructureGeometryKHR geometry{};
        geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
        geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
        geometry.flags = opaque_ ? VK_GEOMETRY_OPAQUE_BIT_KHR : 0;
        geometry.geometry.triangles = triangles;

        VkAccelerationStructureBuildGeometryInfoKHR build_info{};
        build_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
        build_info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        build_info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        build_info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        build_info.geometryCount = 1;
        build_info.pGeometries = &geometry;

        VkAccelerationStructureBuildSizesInfoKHR sizes{};
        sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
        api.get_build_sizes(context_.device(), VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                            &build_info, &primitive_count_, &sizes);

        as_buffer_ = createRawBuffer(context_, sizes.accelerationStructureSize,
                                     VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
                                         VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VkAccelerationStructureCreateInfoKHR create_info{};
        create_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
        create_info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        create_info.size = sizes.accelerationStructureSize;
        create_info.buffer = as_buffer_.buffer_;
        requireSuccess(api.create_acceleration_structure(context_.device(), &create_info, nullptr,
                                                         &acceleration_structure_),
                       "BLAS 创建");

        VkAccelerationStructureDeviceAddressInfoKHR address_info{};
        address_info.sType =
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
        address_info.accelerationStructure = acceleration_structure_;
        device_address_ = api.get_device_address(context_.device(), &address_info);

        RawBuffer scratch = createRawBuffer(
            context_, sizes.buildScratchSize,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        build_info.dstAccelerationStructure = acceleration_structure_;
        build_info.scratchData.deviceAddress = bufferDeviceAddress(context_, scratch.buffer_);

        VkAccelerationStructureBuildRangeInfoKHR range{};
        range.primitiveCount = primitive_count_;
        const VkAccelerationStructureBuildRangeInfoKHR* ranges[] = {&range};
        try {
            submitOnce(context_, [&](VkCommandBuffer commands) {
                api.cmd_build(commands, 1, &build_info, ranges);
                accelerationStructureBarrier(commands);
            });
        } catch (...) {
            destroyRawBuffer(context_, scratch);
            throw;
        }
        destroyRawBuffer(context_, scratch);
    }

    void destroy() noexcept {
        if (context_.device() != VK_NULL_HANDLE) {
            vkDeviceWaitIdle(context_.device());
        }
        if (acceleration_structure_ != VK_NULL_HANDLE) {
            context_.rayTracing().destroy_acceleration_structure(context_.device(),
                                                                 acceleration_structure_,
                                                                 nullptr);
            acceleration_structure_ = VK_NULL_HANDLE;
        }
        destroyRawBuffer(context_, as_buffer_);
        destroyRawBuffer(context_, index_buffer_);
        destroyRawBuffer(context_, vertex_buffer_);
        device_address_ = 0;
    }

    Context& context_;
    RawBuffer vertex_buffer_{};
    RawBuffer index_buffer_{};
    RawBuffer as_buffer_{};
    VkAccelerationStructureKHR acceleration_structure_ = VK_NULL_HANDLE;
    VkDeviceAddress device_address_ = 0;
    std::uint32_t vertex_count_ = 0;
    std::uint32_t primitive_count_ = 0;
    bool opaque_ = true;
};

// 顶层加速结构：update 时同步重建实例缓冲与 TLAS
class VulkanRayTracingScene final : public RayTracingScene {
public:
    explicit VulkanRayTracingScene(Context& context) : context_(context) {}
    ~VulkanRayTracingScene() override { destroy(); }

    VulkanRayTracingScene(const VulkanRayTracingScene&) = delete;
    VulkanRayTracingScene& operator=(const VulkanRayTracingScene&) = delete;

    void update(std::span<const RayTracingInstanceDesc> instances) override {
        // 重建会替换 TLAS，先等待在途命令结束
        vkDeviceWaitIdle(context_.device());
        destroy();
        if (instances.empty()) {
            return;
        }
        static_assert(sizeof(VkAccelerationStructureInstanceKHR) == 64,
                      "TLAS 实例描述必须是 64 字节");
        std::vector<VkAccelerationStructureInstanceKHR> raw(instances.size());
        for (std::size_t i = 0; i < instances.size(); ++i) {
            const RayTracingInstanceDesc& source = instances[i];
            if (source.geometry_ == nullptr) {
                throw std::runtime_error("光追实例缺少几何");
            }
            const auto* geometry = dynamic_cast<const VulkanRayTracingGeometry*>(
                static_cast<const RayTracingGeometry*>(source.geometry_));
            if (geometry == nullptr) {
                throw std::runtime_error("光追实例使用了非 Vulkan 后端的几何");
            }
            VkAccelerationStructureInstanceKHR& instance = raw[i];
            std::memcpy(&instance.transform, source.transform_.data(),
                        sizeof(VkTransformMatrixKHR));
            instance.instanceCustomIndex = source.instance_custom_index_ & 0xFFFFFF;
            instance.mask = static_cast<std::uint8_t>(source.instance_mask_ & 0xFF);
            instance.instanceShaderBindingTableRecordOffset = 0;
            instance.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
            instance.accelerationStructureReference = geometry->deviceAddress();
        }
        instance_count_ = static_cast<std::uint32_t>(instances.size());
        instance_buffer_ = createAddressBuffer(
            context_, std::as_bytes(std::span(raw)),
            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR);
        build();
    }

    [[nodiscard]] VkAccelerationStructureKHR handle() const noexcept {
        return acceleration_structure_;
    }
    [[nodiscard]] std::uint32_t instanceCount() const noexcept { return instance_count_; }

private:
    void build() {
        const RayTracingApi& api = context_.rayTracing();
        VkAccelerationStructureGeometryInstancesDataKHR instances_data{};
        instances_data.sType =
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
        instances_data.arrayOfPointers = VK_FALSE;
        instances_data.data.deviceAddress = bufferDeviceAddress(context_, instance_buffer_.buffer_);

        VkAccelerationStructureGeometryKHR geometry{};
        geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
        geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
        geometry.geometry.instances = instances_data;

        VkAccelerationStructureBuildGeometryInfoKHR build_info{};
        build_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
        build_info.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
        build_info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        build_info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        build_info.geometryCount = 1;
        build_info.pGeometries = &geometry;

        VkAccelerationStructureBuildSizesInfoKHR sizes{};
        sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
        api.get_build_sizes(context_.device(), VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                            &build_info, &instance_count_, &sizes);

        as_buffer_ = createRawBuffer(context_, sizes.accelerationStructureSize,
                                     VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
                                         VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VkAccelerationStructureCreateInfoKHR create_info{};
        create_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
        create_info.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
        create_info.size = sizes.accelerationStructureSize;
        create_info.buffer = as_buffer_.buffer_;
        requireSuccess(api.create_acceleration_structure(context_.device(), &create_info, nullptr,
                                                         &acceleration_structure_),
                       "TLAS 创建");

        RawBuffer scratch = createRawBuffer(
            context_, sizes.buildScratchSize,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        build_info.dstAccelerationStructure = acceleration_structure_;
        build_info.scratchData.deviceAddress = bufferDeviceAddress(context_, scratch.buffer_);

        VkAccelerationStructureBuildRangeInfoKHR range{};
        range.primitiveCount = instance_count_;
        const VkAccelerationStructureBuildRangeInfoKHR* ranges[] = {&range};
        try {
            submitOnce(context_, [&](VkCommandBuffer commands) {
                api.cmd_build(commands, 1, &build_info, ranges);
                accelerationStructureBarrier(commands);
            });
        } catch (...) {
            destroyRawBuffer(context_, scratch);
            throw;
        }
        destroyRawBuffer(context_, scratch);
    }

    void destroy() noexcept {
        if (context_.device() != VK_NULL_HANDLE) {
            vkDeviceWaitIdle(context_.device());
        }
        if (acceleration_structure_ != VK_NULL_HANDLE) {
            context_.rayTracing().destroy_acceleration_structure(context_.device(),
                                                                 acceleration_structure_,
                                                                 nullptr);
            acceleration_structure_ = VK_NULL_HANDLE;
        }
        destroyRawBuffer(context_, as_buffer_);
        destroyRawBuffer(context_, instance_buffer_);
        instance_count_ = 0;
    }

    Context& context_;
    RawBuffer instance_buffer_{};
    RawBuffer as_buffer_{};
    VkAccelerationStructureKHR acceleration_structure_ = VK_NULL_HANDLE;
    std::uint32_t instance_count_ = 0;
};

// ===== 计算管线 =====

// 计算管线：set 0 = storage buffer 数组（binding 0..N-1），推送常量可选。
// 描述符集在管线内分配（每管线一个），bindComputeStorageBuffer 更新后绑定。
class VulkanComputePipeline final : public Pipeline {
public:
    VulkanComputePipeline(Context& context, VkDescriptorSetLayout texture_layout,
                          const ComputePipelineDesc& desc, std::uint32_t frame_slot_count)
        : context_(context) {
        if (desc.storage_buffer_count_ == 0 && desc.storage_image_count_ == 0 &&
            !desc.ray_tracing_scene_) {
            throw std::runtime_error("计算管线至少需要 1 个 storage buffer、storage image 或 TLAS");
        }
        storage_count_ = desc.storage_buffer_count_;
        image_count_ = desc.storage_image_count_;
        ray_tracing_ = desc.ray_tracing_scene_;
        // 描述符集按帧槽分区：跨帧录制时不会更新到仍处于 pending 状态的集合
        sets_per_frame_ = std::max(desc.max_descriptor_sets_, 1U);
        frame_slot_count_ = std::max(frame_slot_count, 1U);
        set_count_ = sets_per_frame_ * frame_slot_count_;
        VkShaderModule module = createShaderModule(desc.computeShader_);
        try {
            const std::uint32_t binding_count =
                storage_count_ + image_count_ + (ray_tracing_ ? 1U : 0U);
            std::vector<VkDescriptorSetLayoutBinding> bindings(binding_count);
            for (std::uint32_t i = 0; i < storage_count_; ++i) {
                bindings[i].binding = i;
                bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                bindings[i].descriptorCount = 1;
                bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
            }
            for (std::uint32_t i = 0; i < image_count_; ++i) {
                VkDescriptorSetLayoutBinding& binding = bindings[storage_count_ + i];
                binding.binding = storage_count_ + i;
                binding.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
                binding.descriptorCount = 1;
                binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
            }
            if (ray_tracing_) {
                VkDescriptorSetLayoutBinding& binding =
                    bindings[storage_count_ + image_count_];
                binding.binding = storage_count_ + image_count_;
                binding.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
                binding.descriptorCount = 1;
                binding.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
            }
            VkDescriptorSetLayoutCreateInfo set_layout_info{};
            set_layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
            set_layout_info.bindingCount = binding_count;
            set_layout_info.pBindings = bindings.data();
            requireSuccess(vkCreateDescriptorSetLayout(context_.device(), &set_layout_info, nullptr,
                                                       &set_layout_),
                           "计算描述符布局创建");

            VkDescriptorPoolSize pool_sizes[3]{};
            std::uint32_t pool_size_count = 0;
            if (storage_count_ > 0) {
                pool_sizes[pool_size_count].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
                pool_sizes[pool_size_count].descriptorCount = storage_count_ * set_count_;
                ++pool_size_count;
            }
            if (image_count_ > 0) {
                pool_sizes[pool_size_count].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
                pool_sizes[pool_size_count].descriptorCount = image_count_ * set_count_;
                ++pool_size_count;
            }
            if (ray_tracing_) {
                pool_sizes[pool_size_count].type =
                    VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
                pool_sizes[pool_size_count].descriptorCount = set_count_;
                ++pool_size_count;
            }
            VkDescriptorPoolCreateInfo pool_info{};
            pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
            pool_info.maxSets = set_count_;
            pool_info.poolSizeCount = pool_size_count;
            pool_info.pPoolSizes = pool_sizes;
            requireSuccess(vkCreateDescriptorPool(context_.device(), &pool_info, nullptr, &pool_),
                           "计算描述符池创建");

            std::vector<VkDescriptorSetLayout> layouts(set_count_, set_layout_);
            VkDescriptorSetAllocateInfo alloc_info{};
            alloc_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            alloc_info.descriptorPool = pool_;
            alloc_info.descriptorSetCount = set_count_;
            alloc_info.pSetLayouts = layouts.data();
            sets_.resize(set_count_, VK_NULL_HANDLE);
            requireSuccess(vkAllocateDescriptorSets(context_.device(), &alloc_info, sets_.data()),
                           "计算描述符集分配");

            VkPushConstantRange range{};
            range.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
            range.size = desc.pushConstantSize_;
            const std::array<VkDescriptorSetLayout, 2> set_layouts{set_layout_,
                                                                   texture_layout};
            VkPipelineLayoutCreateInfo layout_info{};
            layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
            layout_info.setLayoutCount = desc.sampled_texture_ ? 2U : 1U;
            layout_info.pSetLayouts = set_layouts.data();
            if (desc.pushConstantSize_ > 0) {
                layout_info.pushConstantRangeCount = 1;
                layout_info.pPushConstantRanges = &range;
            }
            requireSuccess(vkCreatePipelineLayout(context_.device(), &layout_info, nullptr,
                                                  &layout_),
                           "计算管线布局创建");

            VkPipelineShaderStageCreateInfo stage{};
            stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            stage.module = module;
            stage.pName = "main";
            VkComputePipelineCreateInfo pipeline_info{};
            pipeline_info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
            pipeline_info.stage = stage;
            pipeline_info.layout = layout_;
            requireSuccess(vkCreateComputePipelines(context_.device(), VK_NULL_HANDLE, 1,
                                                    &pipeline_info, nullptr, &pipeline_),
                           "计算管线创建");
            vkDestroyShaderModule(context_.device(), module, nullptr);
        } catch (...) {
            vkDestroyShaderModule(context_.device(), module, nullptr);
            destroy();
            throw;
        }
    }

    ~VulkanComputePipeline() override { destroy(); }

    VulkanComputePipeline(const VulkanComputePipeline&) = delete;
    VulkanComputePipeline& operator=(const VulkanComputePipeline&) = delete;

    // 更新指定 binding 的 storage buffer 并保持描述符集有效
    void bindBuffer(VkBuffer buffer, std::uint32_t binding, std::uint32_t set_slot) {
        if (binding >= storage_count_) {
            throw std::runtime_error("计算 storage buffer binding 越界");
        }
        if (set_slot >= sets_.size()) {
            throw std::runtime_error("计算描述符集槽位越界");
        }
        VkDescriptorBufferInfo info{};
        info.buffer = buffer;
        info.offset = 0;
        info.range = VK_WHOLE_SIZE;
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = sets_[set_slot];
        write.dstBinding = binding;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &info;
        vkUpdateDescriptorSets(context_.device(), 1, &write, 0, nullptr);
    }

    void bindImage(VkImageView view, std::uint32_t binding, std::uint32_t set_slot) {
        if (binding < storage_count_ || binding >= storage_count_ + image_count_) {
            throw std::runtime_error("计算 storage image binding 越界");
        }
        if (set_slot >= sets_.size()) {
            throw std::runtime_error("计算描述符集槽位越界");
        }
        VkDescriptorImageInfo info{};
        info.sampler = VK_NULL_HANDLE;
        info.imageView = view;
        info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = sets_[set_slot];
        write.dstBinding = binding;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        write.pImageInfo = &info;
        vkUpdateDescriptorSets(context_.device(), 1, &write, 0, nullptr);
    }

    void bindAccelerationStructure(VkAccelerationStructureKHR acceleration_structure,
                                   std::uint32_t binding, std::uint32_t set_slot) {
        if (!ray_tracing_ || binding != storage_count_ + image_count_) {
            throw std::runtime_error("计算 TLAS binding 越界");
        }
        if (acceleration_structure == VK_NULL_HANDLE) {
            throw std::runtime_error("计算 TLAS 句柄为空");
        }
        if (set_slot >= sets_.size()) {
            throw std::runtime_error("计算描述符集槽位越界");
        }
        VkWriteDescriptorSetAccelerationStructureKHR as_write{};
        as_write.sType =
            VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
        as_write.accelerationStructureCount = 1;
        as_write.pAccelerationStructures = &acceleration_structure;
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = sets_[set_slot];
        write.dstBinding = binding;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
        write.pNext = &as_write;
        vkUpdateDescriptorSets(context_.device(), 1, &write, 0, nullptr);
    }

    [[nodiscard]] VkPipeline handle() const noexcept { return pipeline_; }
    [[nodiscard]] VkPipelineLayout layout() const noexcept { return layout_; }
    [[nodiscard]] std::uint32_t setsPerFrame() const noexcept { return sets_per_frame_; }
    [[nodiscard]] std::uint32_t frameSlotCount() const noexcept { return frame_slot_count_; }
    [[nodiscard]] VkDescriptorSet descriptorSet(std::uint32_t set_slot) const noexcept {
        return sets_[set_slot];
    }

private:
    VkShaderModule createShaderModule(std::span<const std::byte> code) const {
        VkShaderModuleCreateInfo create_info{};
        create_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        create_info.codeSize = code.size();
        create_info.pCode = reinterpret_cast<const std::uint32_t*>(code.data());
        VkShaderModule module = VK_NULL_HANDLE;
        requireSuccess(vkCreateShaderModule(context_.device(), &create_info, nullptr, &module),
                       "计算着色器模块创建");
        return module;
    }

    void destroy() noexcept {
        if (pipeline_ != VK_NULL_HANDLE) {
            vkDestroyPipeline(context_.device(), pipeline_, nullptr);
            pipeline_ = VK_NULL_HANDLE;
        }
        if (layout_ != VK_NULL_HANDLE) {
            vkDestroyPipelineLayout(context_.device(), layout_, nullptr);
            layout_ = VK_NULL_HANDLE;
        }
        if (pool_ != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(context_.device(), pool_, nullptr);
            pool_ = VK_NULL_HANDLE;
            sets_.clear();
        }
        if (set_layout_ != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(context_.device(), set_layout_, nullptr);
            set_layout_ = VK_NULL_HANDLE;
        }
    }

    Context& context_;
    std::uint32_t storage_count_ = 0;
    std::uint32_t image_count_ = 0;
    bool ray_tracing_ = false;
    std::uint32_t set_count_ = 0;
    std::uint32_t sets_per_frame_ = 1;
    std::uint32_t frame_slot_count_ = 1;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> sets_;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
};

// ===== 命令录制 =====

// pass 级 uniform 描述符集：内容创建后不可变，析构时归还池
class VulkanPassUniformSet final : public PassUniformSet {
public:
    VulkanPassUniformSet(VkDevice device, VkDescriptorPool pool, VkDescriptorSet set) noexcept
        : device_(device), pool_(pool), set_(set) {}
    ~VulkanPassUniformSet() override {
        if (set_ != VK_NULL_HANDLE && pool_ != VK_NULL_HANDLE) {
            vkFreeDescriptorSets(device_, pool_, 1, &set_);
        }
    }
    VulkanPassUniformSet(const VulkanPassUniformSet&) = delete;
    VulkanPassUniformSet& operator=(const VulkanPassUniformSet&) = delete;

    [[nodiscard]] VkDescriptorSet handle() const noexcept { return set_; }

private:
    VkDevice device_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet set_ = VK_NULL_HANDLE;
};

class VulkanCommandList final : public CommandList {
public:
    void setCommandBuffer(VkCommandBuffer command_buffer, VkDevice device,
                          std::uint32_t frame_slot) noexcept {
        command_buffer_ = command_buffer;
        device_ = device;
        frame_slot_ = frame_slot;
    }

    // 帧槽对应的 uniform 描述符集（每槽一个，避免覆盖在途帧）
    void setUniformDescriptorSet(VkDescriptorSet set) noexcept {
        uniform_set_ = set;
        last_uniform_buffer_ = VK_NULL_HANDLE;
        last_joint_offset_ = 0;
    }

    void bindPipeline(Pipeline& pipeline) override {
        auto& vulkan_pipeline = static_cast<VulkanPipeline&>(pipeline);
        vkCmdBindPipeline(command_buffer_, VK_PIPELINE_BIND_POINT_GRAPHICS, vulkan_pipeline.handle());
        current_layout_ = vulkan_pipeline.layout();
        current_push_stage_ = vulkan_pipeline.pushStageFlags();
    }

    void bindVertexBuffer(Buffer& buffer) override {
        const VkBuffer handle = static_cast<VulkanBuffer&>(buffer).handle();
        const VkDeviceSize offset = 0;
        vkCmdBindVertexBuffers(command_buffer_, 0, 1, &handle, &offset);
    }

    void bindInstanceBuffer(Buffer& buffer, std::uint32_t offset) override {
        const VkBuffer handle = static_cast<VulkanBuffer&>(buffer).handle();
        const VkDeviceSize byte_offset = offset;
        vkCmdBindVertexBuffers(command_buffer_, 1, 1, &handle, &byte_offset);
    }

    void bindIndexBuffer(Buffer& buffer) override {
        vkCmdBindIndexBuffer(command_buffer_, static_cast<VulkanBuffer&>(buffer).handle(), 0,
                             VK_INDEX_TYPE_UINT32);
    }

    void bindUniformBuffer(Buffer& buffer) override {
        if (uniform_set_ == VK_NULL_HANDLE || current_layout_ == VK_NULL_HANDLE) {
            throw std::runtime_error("绑定 uniform 缓冲前必须先绑定管线");
        }
        auto& vulkan_buffer = static_cast<VulkanBuffer&>(buffer);
        const VkBuffer handle = vulkan_buffer.handle();

        // 同一帧内多个物体共享同一 uniform 缓冲：描述符只在目标变化时更新
        if (handle != last_uniform_buffer_) {
            VkDescriptorBufferInfo buffer_info{};
            buffer_info.buffer = handle;
            buffer_info.offset = 0;
            buffer_info.range = vulkan_buffer.size();

            VkWriteDescriptorSet write{};
            write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            write.dstSet = uniform_set_;
            write.dstBinding = 0;
            write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            write.descriptorCount = 1;
            write.pBufferInfo = &buffer_info;
            vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
            last_uniform_buffer_ = handle;
        }
        vkCmdBindDescriptorSets(command_buffer_, VK_PIPELINE_BIND_POINT_GRAPHICS, current_layout_, 0,
                                1, &uniform_set_, 1, &last_joint_offset_);
    }

    void bindPassUniformSet(PassUniformSet& set) override {
        if (current_layout_ == VK_NULL_HANDLE) {
            throw std::runtime_error("绑定 pass uniform 集前必须先绑定管线");
        }
        auto& vulkan_set = static_cast<VulkanPassUniformSet&>(set);
        const VkDescriptorSet handle = vulkan_set.handle();
        vkCmdBindDescriptorSets(command_buffer_, VK_PIPELINE_BIND_POINT_GRAPHICS, current_layout_, 14,
                                1, &handle, 0, nullptr);
    }

    void bindJointBuffer(Buffer& buffer, std::uint32_t offset) override {
        if (uniform_set_ == VK_NULL_HANDLE || current_layout_ == VK_NULL_HANDLE) {
            throw std::runtime_error("绑定关节缓冲前必须先绑定管线");
        }
        // 描述符由 Device::setJointBuffer 在帧开始时预绑定；这里只切换动态偏移
        (void)buffer;
        last_joint_offset_ = offset;
        vkCmdBindDescriptorSets(command_buffer_, VK_PIPELINE_BIND_POINT_GRAPHICS, current_layout_, 0,
                                1, &uniform_set_, 1, &last_joint_offset_);
    }

    void bindTexture(Texture& texture, TextureSlot slot) override {
        if (current_layout_ == VK_NULL_HANDLE) {
            throw std::runtime_error("绑定纹理前必须先绑定管线");
        }
        VkDescriptorSet set = VK_NULL_HANDLE;
        if (auto* vulkan_texture = dynamic_cast<VulkanTexture*>(&texture)) {
            set = vulkan_texture->descriptorSet();
        } else if (auto* render_target = dynamic_cast<VulkanRenderTarget*>(&texture)) {
            set = render_target->descriptorSet();
        } else {
            throw std::runtime_error("未知纹理类型（非 Vulkan 后端资源）");
        }
        const std::uint32_t set_index = static_cast<std::uint32_t>(slot) + 1U;
        vkCmdBindDescriptorSets(command_buffer_, VK_PIPELINE_BIND_POINT_GRAPHICS, current_layout_,
                                set_index, 1, &set, 0, nullptr);
    }

    void pushConstants(const void* data, std::uint32_t size) override {
        vkCmdPushConstants(command_buffer_, current_layout_, current_push_stage_, 0, size, data);
    }

    void drawIndexed(std::uint32_t index_count) override {
        vkCmdDrawIndexed(command_buffer_, index_count, 1, 0, 0, 0);
    }

    void drawIndexedRange(std::uint32_t index_count, std::uint32_t first_index,
                          std::int32_t vertex_offset) override {
        vkCmdDrawIndexed(command_buffer_, index_count, 1, first_index, vertex_offset, 0);
    }

    void drawIndexedInstanced(std::uint32_t index_count,
                              std::uint32_t instance_count) override {
        vkCmdDrawIndexed(command_buffer_, index_count, instance_count, 0, 0, 0);
    }

    void draw(std::uint32_t vertex_count) override {
        vkCmdDraw(command_buffer_, vertex_count, 1, 0, 0);
    }

    void drawIndexedIndirect(Buffer& buffer, std::uint32_t offset,
                             std::uint32_t draw_count, std::uint32_t stride) override {
        vkCmdDrawIndexedIndirect(command_buffer_, static_cast<VulkanBuffer&>(buffer).handle(),
                                 offset, draw_count, stride);
    }

    void drawIndexedIndirectCount(Buffer& indirect, std::uint32_t offset, Buffer& count,
                                  std::uint32_t count_offset, std::uint32_t max_draw_count,
                                  std::uint32_t stride) override {
        vkCmdDrawIndexedIndirectCount(command_buffer_,
                                      static_cast<VulkanBuffer&>(indirect).handle(), offset,
                                      static_cast<VulkanBuffer&>(count).handle(), count_offset,
                                      max_draw_count, stride);
    }

    void bindComputePipeline(Pipeline& pipeline) override {
        auto& compute = static_cast<VulkanComputePipeline&>(pipeline);
        vkCmdBindPipeline(command_buffer_, VK_PIPELINE_BIND_POINT_COMPUTE, compute.handle());
        compute_pipeline_ = &compute;
        // pushConstants 复用图形路径的录制状态：切到计算布局与阶段
        current_layout_ = compute.layout();
        current_push_stage_ = VK_SHADER_STAGE_COMPUTE_BIT;
    }

    void bindComputeStorageBuffer(Buffer& buffer, std::uint32_t binding,
                                  std::uint32_t set_slot) override {
        if (compute_pipeline_ == nullptr) {
            throw std::runtime_error("绑定计算 storage buffer 前必须先绑定计算管线");
        }
        const std::uint32_t absolute_slot =
            (frame_slot_ % compute_pipeline_->frameSlotCount()) *
                compute_pipeline_->setsPerFrame() +
            set_slot;
        compute_pipeline_->bindBuffer(static_cast<VulkanBuffer&>(buffer).handle(), binding,
                                      absolute_slot);
        const VkDescriptorSet set = compute_pipeline_->descriptorSet(absolute_slot);
        vkCmdBindDescriptorSets(command_buffer_, VK_PIPELINE_BIND_POINT_COMPUTE,
                                compute_pipeline_->layout(), 0, 1, &set, 0, nullptr);
    }

    void bindComputeTexture(Texture& texture, std::uint32_t set_index) override {
        if (compute_pipeline_ == nullptr) {
            throw std::runtime_error("绑定计算纹理前必须先绑定计算管线");
        }
        VkDescriptorSet set = VK_NULL_HANDLE;
        if (auto* vulkan_texture = dynamic_cast<VulkanTexture*>(&texture)) {
            set = vulkan_texture->descriptorSet();
        } else if (auto* render_target = dynamic_cast<VulkanRenderTarget*>(&texture)) {
            set = render_target->descriptorSet();
        } else {
            throw std::runtime_error("未知纹理类型（非 Vulkan 后端资源）");
        }
        vkCmdBindDescriptorSets(command_buffer_, VK_PIPELINE_BIND_POINT_COMPUTE,
                                compute_pipeline_->layout(), set_index, 1, &set, 0, nullptr);
    }

    void bindComputeStorageImage(Texture& texture, std::uint32_t binding,
                                 std::uint32_t set_slot) override {
        if (compute_pipeline_ == nullptr) {
            throw std::runtime_error("绑定计算 storage image 前必须先绑定计算管线");
        }
        VkImageView view = VK_NULL_HANDLE;
        if (auto* vulkan_texture = dynamic_cast<VulkanTexture*>(&texture)) {
            view = vulkan_texture->view();
        } else {
            throw std::runtime_error("storage image 必须是纹理（非渲染目标）");
        }
        const std::uint32_t absolute_slot =
            (frame_slot_ % compute_pipeline_->frameSlotCount()) *
                compute_pipeline_->setsPerFrame() +
            set_slot;
        compute_pipeline_->bindImage(view, binding, absolute_slot);
        const VkDescriptorSet set = compute_pipeline_->descriptorSet(absolute_slot);
        vkCmdBindDescriptorSets(command_buffer_, VK_PIPELINE_BIND_POINT_COMPUTE,
                                compute_pipeline_->layout(), 0, 1, &set, 0, nullptr);
    }

    void bindComputeRayTracingScene(RayTracingScene& scene, std::uint32_t binding,
                                    std::uint32_t set_slot) override {
        if (compute_pipeline_ == nullptr) {
            throw std::runtime_error("绑定计算 TLAS 前必须先绑定计算管线");
        }
        auto* vulkan_scene = dynamic_cast<VulkanRayTracingScene*>(&scene);
        if (vulkan_scene == nullptr) {
            throw std::runtime_error("未知光追场景类型（非 Vulkan 后端资源）");
        }
        const std::uint32_t absolute_slot =
            (frame_slot_ % compute_pipeline_->frameSlotCount()) *
                compute_pipeline_->setsPerFrame() +
            set_slot;
        compute_pipeline_->bindAccelerationStructure(vulkan_scene->handle(), binding,
                                                     absolute_slot);
        const VkDescriptorSet set = compute_pipeline_->descriptorSet(absolute_slot);
        vkCmdBindDescriptorSets(command_buffer_, VK_PIPELINE_BIND_POINT_COMPUTE,
                                compute_pipeline_->layout(), 0, 1, &set, 0, nullptr);
    }

    void dispatch(std::uint32_t group_x, std::uint32_t group_y,
                  std::uint32_t group_z) override {
        vkCmdDispatch(command_buffer_, group_x, group_y, group_z);
    }

    void computeBarrier() override {
        VkMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        // 本帧早先的图形阶段可能采样过同一张 storage 纹理（例如世界 GI），
        // 只声明 COMPUTE 会漏掉片段读取→计算写入的依赖
        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
        barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        vkCmdPipelineBarrier(command_buffer_,
                             VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &barrier, 0, nullptr,
                             0, nullptr);
    }

    void beginPass(const RenderPassDesc& pass) override {
        if (in_pass_) {
            throw std::runtime_error("渲染 pass 不能嵌套");
        }
        if (pass.color_targets_.empty() && pass.depth_target_ == nullptr) {
            throw std::runtime_error("离屏 pass 至少要有一个附件");
        }
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        const auto validate_size = [&](RenderTarget* target) {
            const Extent2D size = target->size();
            if (width == 0) {
                width = size.width_;
                height = size.height_;
            } else if (size.width_ != width || size.height_ != height) {
                throw std::runtime_error("离屏 pass 的附件尺寸必须一致");
            }
        };

        std::vector<VkRenderingAttachmentInfo> color_attachments;
        color_attachments.reserve(pass.color_targets_.size());
        for (RenderTarget* target : pass.color_targets_) {
            validate_size(target);
            auto& render_target = static_cast<VulkanRenderTarget&>(*target);
            render_target.transitionToAttachment(command_buffer_);
            VkClearValue clear{};
            clear.color = {{pass.clear_color_.red_, pass.clear_color_.green_,
                            pass.clear_color_.blue_, pass.clear_color_.alpha_}};
            VkRenderingAttachmentInfo info{};
            info.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
            info.imageView = render_target.view();
            info.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            info.loadOp = pass.clear_color_enabled_ ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                            : VK_ATTACHMENT_LOAD_OP_LOAD;
            info.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            info.clearValue = clear;
            color_attachments.push_back(info);
        }

        VkRenderingAttachmentInfo depth_attachment{};
        if (pass.depth_target_ != nullptr) {
            validate_size(pass.depth_target_);
            auto& render_target = static_cast<VulkanRenderTarget&>(*pass.depth_target_);
            render_target.transitionToAttachment(command_buffer_);
            VkClearValue clear{};
            clear.depthStencil = {1.0f, 0};
            depth_attachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
            depth_attachment.imageView = render_target.view();
            depth_attachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
            depth_attachment.loadOp = pass.clear_depth_ ? VK_ATTACHMENT_LOAD_OP_CLEAR
                                                        : VK_ATTACHMENT_LOAD_OP_LOAD;
            depth_attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            depth_attachment.clearValue = clear;
        }

        VkRenderingInfo rendering{};
        rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
        rendering.renderArea = {{0, 0}, {width, height}};
        rendering.layerCount = 1;
        rendering.colorAttachmentCount = static_cast<std::uint32_t>(color_attachments.size());
        rendering.pColorAttachments = color_attachments.data();
        rendering.pDepthAttachment = pass.depth_target_ != nullptr ? &depth_attachment : nullptr;
        vkCmdBeginRendering(command_buffer_, &rendering);

        VkViewport viewport{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height),
                            0.0f, 1.0f};
        vkCmdSetViewport(command_buffer_, 0, 1, &viewport);
        VkRect2D scissor{{0, 0}, {width, height}};
        vkCmdSetScissor(command_buffer_, 0, 1, &scissor);

        pass_targets_.clear();
        for (RenderTarget* target : pass.color_targets_) {
            pass_targets_.push_back(static_cast<VulkanRenderTarget*>(target));
        }
        if (pass.depth_target_ != nullptr) {
            pass_targets_.push_back(static_cast<VulkanRenderTarget*>(pass.depth_target_));
        }
        in_pass_ = true;
    }

    void endPass() override {
        if (!in_pass_) {
            return;
        }
        vkCmdEndRendering(command_buffer_);
        for (VulkanRenderTarget* target : pass_targets_) {
            target->transitionToSampled(command_buffer_);
        }
        pass_targets_.clear();
        in_pass_ = false;
    }

    [[nodiscard]] bool passActive() const noexcept {
        return in_pass_;
    }

private:
    VkCommandBuffer command_buffer_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    std::uint32_t frame_slot_ = 0;
    VulkanComputePipeline* compute_pipeline_ = nullptr;
    VkPipelineLayout current_layout_ = VK_NULL_HANDLE;
    VkShaderStageFlags current_push_stage_ = VK_SHADER_STAGE_VERTEX_BIT;
    VkDescriptorSet uniform_set_ = VK_NULL_HANDLE;
    VkBuffer last_uniform_buffer_ = VK_NULL_HANDLE;
    std::uint32_t last_joint_offset_ = 0;
    std::vector<VulkanRenderTarget*> pass_targets_;
    bool in_pass_ = false;
};

// ===== 设备 =====

class VulkanDevice final : public Device {
public:
    VulkanDevice(void* native_window, bool enable_validation, std::uint32_t sample_count)
        : context_(native_window, enable_validation, sample_count),
          swapchain_(context_, native_window) {
        createDefaultJointBuffer();
        createDescriptors();
    }

    ~VulkanDevice() override {
        // 纹理必须在设备之前销毁（契约）：此时描述符集已全部归还
        waitUploads();
        for (UploadSlot& slot : upload_slots_) {
            if (slot.fence_ != VK_NULL_HANDLE) {
                vkDestroyFence(context_.device(), slot.fence_, nullptr);
            }
            destroyRawBuffer(context_, slot.staging_);
        }
        if (upload_pool_ != VK_NULL_HANDLE) {
            vkDestroyCommandPool(context_.device(), upload_pool_, nullptr);
        }
        if (descriptor_pool_ != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(context_.device(), descriptor_pool_, nullptr);
        }
        if (texture_layout_ != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(context_.device(), texture_layout_, nullptr);
        }
        if (pass_layout_ != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(context_.device(), pass_layout_, nullptr);
        }
        if (uniform_layout_ != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(context_.device(), uniform_layout_, nullptr);
        }
    }

    [[nodiscard]] std::string_view backendName() const noexcept override {
        return "Vulkan";
    }

    [[nodiscard]] bool beginFrame() override {
        const bool ok = swapchain_.beginFrame(clear_color_);
        in_frame_ = ok;
        joint_buffer_bound_ = false;
        if (ok) {
            command_list_.setCommandBuffer(swapchain_.commandBuffer(), context_.device(),
                                           swapchain_.frameSlot());
            command_list_.setUniformDescriptorSet(uniform_sets_[swapchain_.frameSlot()]);
        }
        return ok;
    }

    void setJointBuffer(Buffer& buffer) override {
        if (!in_frame_) {
            throw std::runtime_error("setJointBuffer 必须在 beginFrame 之后调用");
        }
        // 每帧只允许设置一次：渲染器可能在阴影 pass 与主 pass 各调用一次，第二次幂等忽略
        if (joint_buffer_bound_) {
            return;
        }
        auto& vulkan_buffer = static_cast<VulkanBuffer&>(buffer);
        const VkDescriptorSet set = uniform_sets_[swapchain_.frameSlot()];

        // 帧开始、命令缓冲尚未绑定任何 set：此刻更新描述符合法
        VkDescriptorBufferInfo buffer_info{};
        buffer_info.buffer = vulkan_buffer.handle();
        buffer_info.offset = 0;
        buffer_info.range = kJointSlotBytes;

        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = set;
        write.dstBinding = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        write.descriptorCount = 1;
        write.pBufferInfo = &buffer_info;
        vkUpdateDescriptorSets(context_.device(), 1, &write, 0, nullptr);
        joint_buffer_bound_ = true;
    }

    void endFrame() override {
        swapchain_.endFrame();
        in_frame_ = false;
    }

    void waitIdle() override {
        swapchain_.waitIdle();
    }

    void submitCompute(const std::function<void(CommandList&)>& record) override {
        if (!record) {
            throw std::runtime_error("submitCompute 需要有效的录制回调");
        }
        submitOnce(context_, [&](VkCommandBuffer commands) {
            VulkanCommandList command_list;
            command_list.setCommandBuffer(commands, context_.device(), 0);
            record(command_list);
        });
    }

    void setClearColor(const ClearColor& color) override {
        clear_color_ = color;
    }

    void readTexture(Texture& texture, std::vector<std::byte>& out_pixels) override {
        VkImage image = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        Extent2D extent{};
        bool is_depth = false;
        bool is_cube = false;
        bool is_volume = false;
        bool is_storage = false;
        std::uint32_t texture_depth = 1;
        std::size_t pixel_bytes = 4;
        if (auto* render_target = dynamic_cast<VulkanRenderTarget*>(&texture)) {
            is_depth = render_target->isDepth();
            image = render_target->image();
            format = render_target->format();
            extent = render_target->size();
        } else if (auto* plain = dynamic_cast<VulkanTexture*>(&texture)) {
            image = plain->image();
            format = plain->format();
            extent = plain->size();
            is_cube = plain->isCube();
            is_volume = plain->isVolume();
            is_storage = plain->storageMode();
            texture_depth = plain->depth();
            pixel_bytes = plain->pixelBytes();
        } else {
            throw std::runtime_error("未知纹理类型（非 Vulkan 后端资源）");
        }
        if (is_depth && format != VK_FORMAT_D32_SFLOAT) {
            throw std::runtime_error("readTexture 深度读回仅支持 D32_SFLOAT");
        }
        pixel_bytes = vkFormatPixelBytes(format);
        const bool bgra = !is_depth &&
                          (format == VK_FORMAT_B8G8R8A8_SRGB ||
                           format == VK_FORMAT_B8G8R8A8_UNORM);
        const bool float_volume = is_volume && format == VK_FORMAT_R32G32B32A32_SFLOAT;
        const bool half_float = format == VK_FORMAT_R16G16B16A16_SFLOAT;
        if (!is_depth && !bgra && !float_volume && !half_float &&
            format != VK_FORMAT_R8G8B8A8_SRGB && format != VK_FORMAT_R8G8B8A8_UNORM) {
            throw std::runtime_error(
                "readTexture 支持 8 位颜色、Rgba16Float 与 Rgba32Float volume");
        }

        const VkImageAspectFlags aspect =
            is_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        const std::uint32_t layer_count = is_cube ? 6U : 1U;
        const VkDeviceSize layer_bytes =
            static_cast<VkDeviceSize>(extent.width_) * extent.height_ * pixel_bytes;
        const VkDeviceSize bytes = layer_bytes * layer_count * texture_depth;
        RawBuffer staging = createRawBuffer(context_, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        try {
            const auto transition_one = [&](VkCommandBuffer commands, std::uint32_t layer,
                                            VkImageLayout old_layout, VkImageLayout new_layout,
                                            VkAccessFlags src_access, VkAccessFlags dst_access,
                                            VkPipelineStageFlags src_stage,
                                            VkPipelineStageFlags dst_stage) {
                VkImageMemoryBarrier barrier{};
                barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                barrier.oldLayout = old_layout;
                barrier.newLayout = new_layout;
                barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                barrier.image = image;
                barrier.subresourceRange = {aspect, 0, 1, layer, 1};
                barrier.srcAccessMask = src_access;
                barrier.dstAccessMask = dst_access;
                vkCmdPipelineBarrier(commands, src_stage, dst_stage, 0, 0, nullptr, 0, nullptr,
                                     1, &barrier);
            };
            // storage 纹理常驻 GENERAL（compute 可写），读回前后保持该布局
            const VkImageLayout read_layout = is_storage
                                                  ? VK_IMAGE_LAYOUT_GENERAL
                                                  : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            const VkAccessFlags read_access =
                is_storage ? (VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT)
                           : VK_ACCESS_SHADER_READ_BIT;
            const VkPipelineStageFlags read_stage =
                is_storage ? (VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT)
                           : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
            submitOnce(context_, [&](VkCommandBuffer commands) {
                for (std::uint32_t layer = 0; layer < layer_count; ++layer) {
                    transition_one(commands, layer, read_layout,
                                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, read_access,
                                   VK_ACCESS_TRANSFER_READ_BIT, read_stage,
                                   VK_PIPELINE_STAGE_TRANSFER_BIT);
                }
                VkBufferImageCopy region{};
                region.imageSubresource = {aspect, 0, 0, layer_count};
                region.imageExtent = {extent.width_, extent.height_, texture_depth};
                vkCmdCopyImageToBuffer(commands, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                       staging.buffer_, 1, &region);
                for (std::uint32_t layer = 0; layer < layer_count; ++layer) {
                    transition_one(commands, layer, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                   read_layout, VK_ACCESS_TRANSFER_READ_BIT, read_access,
                                   VK_PIPELINE_STAGE_TRANSFER_BIT, read_stage);
                }
            });
            void* mapped = nullptr;
            requireSuccess(vkMapMemory(context_.device(), staging.memory_, 0, bytes, 0, &mapped),
                           "读回缓冲映射");
            out_pixels.resize(static_cast<std::size_t>(bytes));
            std::memcpy(out_pixels.data(), mapped, static_cast<std::size_t>(bytes));
            vkUnmapMemory(context_.device(), staging.memory_);
            if (bgra) {
                for (std::size_t i = 0; i + 3 < out_pixels.size(); i += 4) {
                    std::swap(out_pixels[i], out_pixels[i + 2]);
                }
            }
        } catch (...) {
            destroyRawBuffer(context_, staging);
            throw;
        }
        destroyRawBuffer(context_, staging);
    }

    [[nodiscard]] Extent2D extent() const noexcept override {
        const VkExtent2D extent = swapchain_.extent();
        return {extent.width, extent.height};
    }

    [[nodiscard]] std::uint32_t frameSlot() const noexcept override {
        return swapchain_.frameSlot();
    }

    [[nodiscard]] std::uint32_t frameSlotCount() const noexcept override {
        return static_cast<std::uint32_t>(uniform_sets_.size());
    }

    [[nodiscard]] std::uint64_t allocatedMemoryBytes() const noexcept override {
        return context_.allocatedMemoryBytes();
    }

    void generateMipmaps(Texture& texture) override {
        auto* vulkan_texture = dynamic_cast<VulkanTexture*>(&texture);
        if (vulkan_texture == nullptr) {
            throw std::runtime_error("mip 生成需要 Vulkan 纹理");
        }
        vulkan_texture->generateMipmaps();
    }

    [[nodiscard]] std::uint32_t sampleCount() const noexcept override {
        return static_cast<std::uint32_t>(swapchain_.sampleCount());
    }

    [[nodiscard]] RenderTargetFormat swapchainFormat() const noexcept override {
        switch (swapchain_.format()) {
            case VK_FORMAT_B8G8R8A8_SRGB:
                return RenderTargetFormat::Bgra8Srgb;
            case VK_FORMAT_B8G8R8A8_UNORM:
                return RenderTargetFormat::Bgra8Unorm;
            case VK_FORMAT_R8G8B8A8_SRGB:
                return RenderTargetFormat::Rgba8Srgb;
            default:
                return RenderTargetFormat::Rgba8Unorm;
        }
    }

    [[nodiscard]] std::unique_ptr<Buffer> createBuffer(const BufferDesc& desc) override {
        return std::make_unique<VulkanBuffer>(context_, desc);
    }

    [[nodiscard]] std::unique_ptr<Pipeline> createPipeline(const PipelineDesc& desc) override {
        const VkFormat color_format =
            desc.color_format_.has_value() ? renderTargetFormat(*desc.color_format_)
                                           : swapchain_.format();
        return std::make_unique<VulkanPipeline>(context_, color_format, swapchain_.sampleCount(),
                                                uniform_layout_, texture_layout_, pass_layout_,
                                                desc);
    }

    [[nodiscard]] std::unique_ptr<Pipeline> createComputePipeline(
        const ComputePipelineDesc& desc) override {
        return std::make_unique<VulkanComputePipeline>(context_, texture_layout_, desc,
                                                       std::max(frameSlotCount(), 1U));
    }

    [[nodiscard]] bool rayTracingSupported() const noexcept override {
        return context_.rayTracingSupported();
    }

    [[nodiscard]] std::unique_ptr<RayTracingGeometry> createRayTracingGeometry(
        const RayTracingGeometryDesc& desc) override {
        if (!context_.rayTracingSupported()) {
            throw std::runtime_error("设备不支持硬件光追");
        }
        return std::make_unique<VulkanRayTracingGeometry>(context_, desc);
    }

    [[nodiscard]] std::unique_ptr<RayTracingScene> createRayTracingScene() override {
        if (!context_.rayTracingSupported()) {
            throw std::runtime_error("设备不支持硬件光追");
        }
        return std::make_unique<VulkanRayTracingScene>(context_);
    }

    [[nodiscard]] std::unique_ptr<Texture> createTexture(const TextureDesc& desc) override {
        return std::make_unique<VulkanTexture>(context_, descriptor_pool_, texture_layout_, desc);
    }

    void uploadBufferRange(Buffer& buffer, std::span<const std::byte> data,
                           std::uint32_t offset) override {
        auto& target = static_cast<VulkanBuffer&>(buffer);
        if (data.empty()) {
            return;
        }
        if (static_cast<std::uint64_t>(offset) + data.size() > target.size()) {
            throw std::runtime_error("缓冲区间上传越界");
        }
        if (target.isDynamic()) {
            target.updateRange(data, offset);
            return;
        }
        // 设备本地缓冲：暂存 → 队列拷贝（一次性提交并等待，分块受上层预算约束）
        RawBuffer staging = createRawBuffer(context_, data.size(),
                                            VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        try {
            void* mapped = nullptr;
            requireSuccess(
                vkMapMemory(context_.device(), staging.memory_, 0, data.size(), 0, &mapped),
                "上传暂存映射");
            std::memcpy(mapped, data.data(), data.size());
            vkUnmapMemory(context_.device(), staging.memory_);
            submitOnce(context_, [&](VkCommandBuffer commands) {
                VkBufferCopy copy{};
                copy.srcOffset = 0;
                copy.dstOffset = offset;
                copy.size = data.size();
                vkCmdCopyBuffer(commands, staging.buffer_, target.handle(), 1, &copy);
            });
        } catch (...) {
            destroyRawBuffer(context_, staging);
            throw;
        }
        destroyRawBuffer(context_, staging);
    }

    void ensureUploadRing() {
        if (!upload_slots_.empty()) {
            return;
        }
        VkCommandPoolCreateInfo pool_info{};
        pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pool_info.queueFamilyIndex = context_.graphicsFamily();
        requireSuccess(vkCreateCommandPool(context_.device(), &pool_info, nullptr, &upload_pool_),
                       "上传环命令池创建");
        constexpr std::size_t kSlots = 3;
        upload_slots_.resize(kSlots);
        std::vector<VkCommandBuffer> buffers(kSlots);
        VkCommandBufferAllocateInfo allocate_info{};
        allocate_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocate_info.commandPool = upload_pool_;
        allocate_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocate_info.commandBufferCount = static_cast<std::uint32_t>(kSlots);
        requireSuccess(
            vkAllocateCommandBuffers(context_.device(), &allocate_info, buffers.data()),
            "上传环命令缓冲分配");
        VkFenceCreateInfo fence_info{};
        fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        for (std::size_t i = 0; i < kSlots; ++i) {
            UploadSlot& slot = upload_slots_[i];
            slot.commands_ = buffers[i];
            slot.staging_ = createRawBuffer(context_, kUploadSlotBytes,
                                            VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            requireSuccess(vkCreateFence(context_.device(), &fence_info, nullptr, &slot.fence_),
                           "上传环围栏创建");
        }
    }

    bool uploadBufferRangeAsync(Buffer& buffer, std::span<const std::byte> data,
                                std::uint32_t offset) override {
        if (data.empty()) {
            return true;
        }
        auto& target = static_cast<VulkanBuffer&>(buffer);
        if (static_cast<std::uint64_t>(offset) + data.size() > target.size()) {
            throw std::runtime_error("缓冲区间上传越界");
        }
        if (target.isDynamic()) {
            target.updateRange(data, offset);
            return true;
        }
        if (data.size() > kUploadSlotBytes) {
            return false;  // 调用方应分块到槽位容量内
        }
        ensureUploadRing();
        pollUploads();
        for (UploadSlot& slot : upload_slots_) {
            if (slot.in_flight_) {
                continue;
            }
            void* mapped = nullptr;
            requireSuccess(vkMapMemory(context_.device(), slot.staging_.memory_, 0, data.size(),
                                       0, &mapped),
                           "上传环映射");
            std::memcpy(mapped, data.data(), data.size());
            vkUnmapMemory(context_.device(), slot.staging_.memory_);
            requireSuccess(vkResetCommandBuffer(slot.commands_, 0), "上传环命令重置");
            VkCommandBufferBeginInfo begin_info{};
            begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
            begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            requireSuccess(vkBeginCommandBuffer(slot.commands_, &begin_info), "上传环开始录制");
            VkBufferCopy copy{};
            copy.srcOffset = 0;
            copy.dstOffset = offset;
            copy.size = data.size();
            vkCmdCopyBuffer(slot.commands_, slot.staging_.buffer_, target.handle(), 1, &copy);
            VkBufferMemoryBarrier barrier{};
            barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.dstAccessMask =
                VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT;
            barrier.buffer = target.handle();
            barrier.offset = offset;
            barrier.size = data.size();
            vkCmdPipelineBarrier(slot.commands_, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, 0, nullptr, 1,
                                 &barrier, 0, nullptr);
            requireSuccess(vkEndCommandBuffer(slot.commands_), "上传环结束录制");
            requireSuccess(vkResetFences(context_.device(), 1, &slot.fence_), "上传环围栏重置");
            VkSubmitInfo submit{};
            submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &slot.commands_;
            requireSuccess(
                vkQueueSubmit(context_.graphicsQueue(), 1, &submit, slot.fence_),
                "上传环提交");
            slot.in_flight_ = true;
            return true;
        }
        return false;
    }

    void pollUploads() override {
        for (UploadSlot& slot : upload_slots_) {
            if (!slot.in_flight_) {
                continue;
            }
            if (vkGetFenceStatus(context_.device(), slot.fence_) == VK_SUCCESS) {
                vkResetFences(context_.device(), 1, &slot.fence_);
                slot.in_flight_ = false;
            }
        }
    }

    void waitUploads() override {
        for (UploadSlot& slot : upload_slots_) {
            if (!slot.in_flight_) {
                continue;
            }
            requireSuccess(vkWaitForFences(context_.device(), 1, &slot.fence_, VK_TRUE,
                                           UINT64_MAX),
                           "等待上传环完成");
            vkResetFences(context_.device(), 1, &slot.fence_);
            slot.in_flight_ = false;
        }
    }

    void updateTexture(Texture& texture, std::span<const std::byte> data) override {
        auto* vulkan_texture = dynamic_cast<VulkanTexture*>(&texture);
        if (vulkan_texture == nullptr) {
            throw std::runtime_error("updateTexture 需要纹理类型（非渲染目标）");
        }
        // 等 GPU 空闲，避免覆盖在途帧正在采样的纹理
        waitIdle();
        vulkan_texture->updatePixels(data);
    }

    [[nodiscard]] std::unique_ptr<PassUniformSet> createPassUniformSet(Buffer& buffer) override {
        auto& vulkan_buffer = static_cast<VulkanBuffer&>(buffer);
        VkDescriptorSetAllocateInfo allocate_info{};
        allocate_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocate_info.descriptorPool = descriptor_pool_;
        allocate_info.descriptorSetCount = 1;
        allocate_info.pSetLayouts = &pass_layout_;
        VkDescriptorSet set = VK_NULL_HANDLE;
        requireSuccess(vkAllocateDescriptorSets(context_.device(), &allocate_info, &set),
                       "pass 描述符集分配");

        VkDescriptorBufferInfo buffer_info{};
        buffer_info.buffer = vulkan_buffer.handle();
        buffer_info.offset = 0;
        buffer_info.range = vulkan_buffer.size();
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = set;
        write.dstBinding = 0;
        write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        write.descriptorCount = 1;
        write.pBufferInfo = &buffer_info;
        vkUpdateDescriptorSets(context_.device(), 1, &write, 0, nullptr);
        return std::make_unique<VulkanPassUniformSet>(context_.device(), descriptor_pool_, set);
    }

    [[nodiscard]] std::unique_ptr<RenderTarget> createRenderTarget(
        const RenderTargetDesc& desc) override {
        return std::make_unique<VulkanRenderTarget>(context_, descriptor_pool_, texture_layout_,
                                                    desc);
    }

    [[nodiscard]] std::unique_ptr<RenderTarget> createCubeRenderTargetFace(
        Texture& cube, std::uint32_t face) override {
        auto* texture = dynamic_cast<VulkanTexture*>(&cube);
        if (texture == nullptr || !texture->isCube()) {
            throw std::runtime_error("cube 渲染目标需要 cube 纹理");
        }
        if (face > 5) {
            throw std::runtime_error("cube 面索引必须在 0..5");
        }
        return std::make_unique<VulkanRenderTarget>(context_, texture->image(),
                                                    texture->format(), texture->size(), face);
    }

    [[nodiscard]] std::unique_ptr<RenderTarget> createCubeRenderTargetFaceMip(
        Texture& cube, std::uint32_t face, std::uint32_t mip, Extent2D extent) override {
        auto* texture = dynamic_cast<VulkanTexture*>(&cube);
        if (texture == nullptr || !texture->isCube()) {
            throw std::runtime_error("cube mip 渲染目标需要 cube 纹理");
        }
        if (face > 5) {
            throw std::runtime_error("cube 面索引必须在 0..5");
        }
        if (extent.width_ == 0 || extent.height_ == 0) {
            throw std::runtime_error("cube mip 渲染目标尺寸不能为零");
        }
        return std::make_unique<VulkanRenderTarget>(context_, texture->image(),
                                                    texture->format(), extent, face, mip);
    }

    [[nodiscard]] CommandList& commandList() override {
        return command_list_;
    }

    void beginSwapchainPass() override {
        if (command_list_.passActive()) {
            throw std::runtime_error("离屏 pass 尚未结束，不能开始交换链 pass");
        }
        swapchain_.beginPass();
    }

    void endSwapchainPass() override {
        swapchain_.endPass();
    }

    [[nodiscard]] std::uint32_t validationErrorCount() const noexcept override {
        return context_.validationErrorCount();
    }

    [[nodiscard]] NativeVulkanHandles nativeVulkanHandles() const noexcept override {
        NativeVulkanHandles handles{};
        handles.instance_ = context_.instance();
        handles.physical_device_ = context_.physicalDevice();
        handles.device_ = context_.device();
        handles.queue_ = context_.graphicsQueue();
        handles.queue_family_ = context_.graphicsFamily();
        handles.api_version_ = VK_API_VERSION_1_3;
        handles.command_buffer_ = in_frame_ ? swapchain_.commandBuffer() : nullptr;
        handles.min_image_count_ = 2;
        handles.image_count_ = swapchain_.imageCount();
        handles.color_format_ = static_cast<std::uint32_t>(swapchain_.format());
        handles.sample_count_ = static_cast<std::uint32_t>(swapchain_.sampleCount());
        return handles;
    }

private:
    void createDefaultJointBuffer() {
        // 全单位矩阵占位：非蒙皮管线不读 set0 binding1，占位保证描述符始终有效
        std::vector<std::byte> identity(kJointSlotBytes);
        // 3x4 压缩布局：每骨骼 3 个 vec4 行，单位矩阵只有行内对角元
        for (std::uint32_t joint = 0; joint < kMaxJoints; ++joint) {
            auto* rows = reinterpret_cast<float*>(identity.data() + joint * 48);
            rows[0] = 1.0f;
            rows[5] = 1.0f;
            rows[10] = 1.0f;
        }
        BufferDesc desc{};
        desc.usage_ = BufferUsage::Uniform;
        desc.data_ = identity;
        desc.dynamic_ = false;
        default_joint_buffer_ = std::make_unique<VulkanBuffer>(context_, desc);
    }

    void createDescriptors() {
        VkDescriptorSetLayoutBinding uniform_bindings[2]{};
        uniform_bindings[0].binding = 0;
        uniform_bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        uniform_bindings[0].descriptorCount = 1;
        uniform_bindings[0].stageFlags =
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        uniform_bindings[1].binding = 1;
        uniform_bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        uniform_bindings[1].descriptorCount = 1;
        uniform_bindings[1].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;

        VkDescriptorSetLayoutCreateInfo uniform_info{};
        uniform_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        uniform_info.bindingCount = 2;
        uniform_info.pBindings = uniform_bindings;
        requireSuccess(vkCreateDescriptorSetLayout(context_.device(), &uniform_info, nullptr,
                                                   &uniform_layout_),
                       "uniform 描述符布局创建");

        VkDescriptorSetLayoutBinding texture_binding{};
        texture_binding.binding = 0;
        texture_binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        texture_binding.descriptorCount = 1;
        texture_binding.stageFlags =
            VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;

        VkDescriptorSetLayoutCreateInfo texture_info{};
        texture_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        texture_info.bindingCount = 1;
        texture_info.pBindings = &texture_binding;
        requireSuccess(vkCreateDescriptorSetLayout(context_.device(), &texture_info, nullptr,
                                                   &texture_layout_),
                       "纹理描述符布局创建");

        // set14：pass 级 uniform（GI 等独立通道）。与帧 UBO 分开，
        // 录制中改写它不会使已绑定 set0 的命令缓冲失效。
        VkDescriptorSetLayoutBinding pass_binding{};
        pass_binding.binding = 0;
        pass_binding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        pass_binding.descriptorCount = 1;
        pass_binding.stageFlags =
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT |
            VK_SHADER_STAGE_COMPUTE_BIT;

        VkDescriptorSetLayoutCreateInfo pass_info{};
        pass_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        pass_info.bindingCount = 1;
        pass_info.pBindings = &pass_binding;
        requireSuccess(vkCreateDescriptorSetLayout(context_.device(), &pass_info, nullptr,
                                                   &pass_layout_),
                       "pass 描述符布局创建");

        const VkDescriptorPoolSize pool_sizes[] = {
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 64},
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 64},
            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 512},
        };
        VkDescriptorPoolCreateInfo pool_info{};
        pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        pool_info.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        pool_info.maxSets = 1024;
        pool_info.poolSizeCount = 3;
        pool_info.pPoolSizes = pool_sizes;
        requireSuccess(vkCreateDescriptorPool(context_.device(), &pool_info, nullptr,
                                              &descriptor_pool_),
                       "描述符池创建");

        // 帧槽数量 = 交换链图像数（每个帧槽需要独立的描述符集）
        uniform_sets_.resize(swapchain_.imageCount());
        VkDescriptorSetAllocateInfo allocate_info{};
        allocate_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocate_info.descriptorPool = descriptor_pool_;
        allocate_info.descriptorSetCount = static_cast<std::uint32_t>(uniform_sets_.size());
        const std::vector<VkDescriptorSetLayout> uniform_layouts(uniform_sets_.size(),
                                                                 uniform_layout_);
        allocate_info.pSetLayouts = uniform_layouts.data();
        requireSuccess(
            vkAllocateDescriptorSets(context_.device(), &allocate_info, uniform_sets_.data()),
            "uniform 描述符分配");

        // 预绑定默认关节缓冲（单位矩阵），保证 binding1 始终有效
        for (const VkDescriptorSet set : uniform_sets_) {
            VkDescriptorBufferInfo buffer_info{};
            buffer_info.buffer = default_joint_buffer_->handle();
            buffer_info.offset = 0;
            buffer_info.range = kJointSlotBytes;

            VkWriteDescriptorSet write{};
            write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            write.dstSet = set;
            write.dstBinding = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
            write.descriptorCount = 1;
            write.pBufferInfo = &buffer_info;
            vkUpdateDescriptorSets(context_.device(), 1, &write, 0, nullptr);
        }
    }

    Context context_;
    Swapchain swapchain_;
    VulkanCommandList command_list_;
    ClearColor clear_color_{};

    VkDescriptorSetLayout uniform_layout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout texture_layout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout pass_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool descriptor_pool_ = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> uniform_sets_;
    struct UploadSlot {
        RawBuffer staging_{};
        VkCommandBuffer commands_ = VK_NULL_HANDLE;
        VkFence fence_ = VK_NULL_HANDLE;
        bool in_flight_ = false;
    };
    std::vector<UploadSlot> upload_slots_;
    VkCommandPool upload_pool_ = VK_NULL_HANDLE;
    std::unique_ptr<VulkanBuffer> default_joint_buffer_;
    bool joint_buffer_bound_ = false;
    bool in_frame_ = false;
};

} // namespace ow::rhi::vulkan_backend

namespace ow::rhi {

std::unique_ptr<Device> createVulkanDevice(const VulkanDeviceDesc& desc) {
    if (desc.native_window_ == nullptr) {
        throw std::runtime_error("Vulkan 后端需要非空的原生窗口句柄");
    }
    return std::make_unique<vulkan_backend::VulkanDevice>(desc.native_window_,
                                                          desc.enable_validation_,
                                                          desc.sample_count_);
}

} // namespace ow::rhi
