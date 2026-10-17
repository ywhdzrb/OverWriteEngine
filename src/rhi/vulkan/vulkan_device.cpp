// Vulkan 后端：设备实现（帧管理、缓冲/管线工厂、命令录制）。
// 资源上传、管线创建逻辑适配自早期 gfx 模块的 Mesh/Renderer。

#include "vulkan_internal.hpp"

#include <cstring>
#include <format>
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

struct RawBuffer {
    VkBuffer buffer_ = VK_NULL_HANDLE;
    VkDeviceMemory memory_ = VK_NULL_HANDLE;
};

void destroyRawBuffer(Context& context, RawBuffer& raw) noexcept {
    if (raw.memory_ != VK_NULL_HANDLE) {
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

    try {
        requireSuccess(vkAllocateMemory(context.device(), &allocate_info, nullptr, &raw.memory_),
                       "缓冲内存分配");
        requireSuccess(vkBindBufferMemory(context.device(), raw.buffer_, raw.memory_, 0),
                       "缓冲内存绑定");
    } catch (...) {
        destroyRawBuffer(context, raw);
        throw;
    }
    return raw;
}

// 一次性命令：把暂存缓冲拷贝到设备缓冲并等待完成
void copyBufferOnce(Context& context, VkBuffer source, VkBuffer destination, VkDeviceSize size) {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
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
        VkCommandBuffer commands = VK_NULL_HANDLE;
        requireSuccess(vkAllocateCommandBuffers(context.device(), &allocate_info, &commands),
                       "上传命令缓冲分配");

        VkCommandBufferBeginInfo begin_info{};
        begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        requireSuccess(vkBeginCommandBuffer(commands, &begin_info), "开始上传录制");

        VkBufferCopy copy{};
        copy.size = size;
        vkCmdCopyBuffer(commands, source, destination, 1, &copy);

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

VkFormat vertexFormat(std::uint32_t component_count) noexcept {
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

} // namespace

// ===== 缓冲 =====

class VulkanBuffer final : public Buffer {
public:
    VulkanBuffer(Context& context, const BufferDesc& desc) : context_(context) {
        if (desc.data_.empty()) {
            throw std::runtime_error("缓冲数据不能为空");
        }
        const VkBufferUsageFlags usage = desc.usage_ == BufferUsage::Vertex
                                             ? VK_BUFFER_USAGE_VERTEX_BUFFER_BIT
                                             : VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
        size_ = static_cast<VkDeviceSize>(desc.data_.size());

        if (desc.dynamic_) {
            // 动态缓冲：主机可见 + 持久映射，update() 直接写入（小数据几何用）
            try {
                buffer_ = createRawBuffer(context_, size_, usage,
                                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                              VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
                requireSuccess(
                    vkMapMemory(context_.device(), buffer_.memory_, 0, size_, 0, &mapped_),
                    "动态缓冲映射");
                std::memcpy(mapped_, desc.data_.data(), static_cast<std::size_t>(size_));
            } catch (...) {
                destroy();
                throw;
            }
            return;
        }

        // 静态缓冲：暂存上传 → 设备本地
        RawBuffer staging{};
        try {
            staging = createRawBuffer(context_, size_, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            void* mapped = nullptr;
            requireSuccess(vkMapMemory(context_.device(), staging.memory_, 0, size_, 0, &mapped),
                           "暂存缓冲映射");
            std::memcpy(mapped, desc.data_.data(), static_cast<std::size_t>(size_));
            vkUnmapMemory(context_.device(), staging.memory_);

            buffer_ = createRawBuffer(context_, size_, usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            copyBufferOnce(context_, staging.buffer_, buffer_.buffer_, size_);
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

// ===== 管线 =====

class VulkanPipeline final : public Pipeline {
public:
    VulkanPipeline(Context& context, VkFormat color_format, const PipelineDesc& desc)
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
            push_range.size = desc.pushConstantSize_;

            VkPipelineLayoutCreateInfo layout_info{};
            layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
            if (desc.pushConstantSize_ > 0) {
                layout_info.pushConstantRangeCount = 1;
                layout_info.pPushConstantRanges = &push_range;
            }
            requireSuccess(
                vkCreatePipelineLayout(context_.device(), &layout_info, nullptr, &layout_),
                "管线布局创建");

            VkVertexInputBindingDescription binding{};
            binding.binding = 0;
            binding.stride = desc.vertexLayout_.stride_;
            binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

            std::vector<VkVertexInputAttributeDescription> attributes;
            attributes.reserve(desc.vertexLayout_.attributes_.size());
            for (const VertexAttribute& attribute : desc.vertexLayout_.attributes_) {
                VkVertexInputAttributeDescription description{};
                description.location = attribute.location_;
                description.binding = 0;
                description.format = vertexFormat(attribute.componentCount_);
                description.offset = attribute.offset_;
                attributes.push_back(description);
            }

            VkPipelineVertexInputStateCreateInfo vertex_input{};
            vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
            vertex_input.vertexBindingDescriptionCount = 1;
            vertex_input.pVertexBindingDescriptions = &binding;
            vertex_input.vertexAttributeDescriptionCount =
                static_cast<std::uint32_t>(attributes.size());
            vertex_input.pVertexAttributeDescriptions = attributes.data();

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

            VkPipelineMultisampleStateCreateInfo multisample{};
            multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
            multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

            VkPipelineDepthStencilStateCreateInfo depth_stencil{};
            depth_stencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
            depth_stencil.depthTestEnable = desc.depthTest_ ? VK_TRUE : VK_FALSE;
            depth_stencil.depthWriteEnable = desc.depthWrite_ ? VK_TRUE : VK_FALSE;
            depth_stencil.depthCompareOp = VK_COMPARE_OP_LESS;
            depth_stencil.stencilTestEnable = VK_FALSE;

            VkPipelineColorBlendAttachmentState blend_attachment{};
            blend_attachment.blendEnable = VK_FALSE;
            blend_attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                              VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

            VkPipelineColorBlendStateCreateInfo color_blend{};
            color_blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
            color_blend.attachmentCount = 1;
            color_blend.pAttachments = &blend_attachment;

            const VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT,
                                                     VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo dynamic{};
            dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
            dynamic.dynamicStateCount = 2;
            dynamic.pDynamicStates = dynamic_states;

            VkPipelineRenderingCreateInfo rendering{};
            rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
            rendering.colorAttachmentCount = 1;
            rendering.pColorAttachmentFormats = &color_format;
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
};

// ===== 命令录制 =====

class VulkanCommandList final : public CommandList {
public:
    void setCommandBuffer(VkCommandBuffer command_buffer) noexcept {
        command_buffer_ = command_buffer;
    }

    void bindPipeline(Pipeline& pipeline) override {
        auto& vulkan_pipeline = static_cast<VulkanPipeline&>(pipeline);
        vkCmdBindPipeline(command_buffer_, VK_PIPELINE_BIND_POINT_GRAPHICS, vulkan_pipeline.handle());
        current_layout_ = vulkan_pipeline.layout();
    }

    void bindVertexBuffer(Buffer& buffer) override {
        const VkBuffer handle = static_cast<VulkanBuffer&>(buffer).handle();
        const VkDeviceSize offset = 0;
        vkCmdBindVertexBuffers(command_buffer_, 0, 1, &handle, &offset);
    }

    void bindIndexBuffer(Buffer& buffer) override {
        vkCmdBindIndexBuffer(command_buffer_, static_cast<VulkanBuffer&>(buffer).handle(), 0,
                             VK_INDEX_TYPE_UINT32);
    }

    void pushConstants(const void* data, std::uint32_t size) override {
        vkCmdPushConstants(command_buffer_, current_layout_, VK_SHADER_STAGE_VERTEX_BIT, 0, size,
                           data);
    }

    void drawIndexed(std::uint32_t index_count) override {
        vkCmdDrawIndexed(command_buffer_, index_count, 1, 0, 0, 0);
    }

private:
    VkCommandBuffer command_buffer_ = VK_NULL_HANDLE;
    VkPipelineLayout current_layout_ = VK_NULL_HANDLE;
};

// ===== 设备 =====

class VulkanDevice final : public Device {
public:
    VulkanDevice(void* native_window, bool enable_validation)
        : context_(native_window, enable_validation), swapchain_(context_, native_window) {}

    [[nodiscard]] std::string_view backendName() const noexcept override {
        return "Vulkan";
    }

    [[nodiscard]] bool beginFrame() override {
        const bool ok = swapchain_.beginFrame(clear_color_);
        if (ok) {
            command_list_.setCommandBuffer(swapchain_.commandBuffer());
        }
        return ok;
    }

    void endFrame() override {
        swapchain_.endFrame();
    }

    void waitIdle() override {
        swapchain_.waitIdle();
    }

    void setClearColor(const ClearColor& color) override {
        clear_color_ = color;
    }

    [[nodiscard]] Extent2D extent() const noexcept override {
        const VkExtent2D extent = swapchain_.extent();
        return {extent.width, extent.height};
    }

    [[nodiscard]] std::unique_ptr<Buffer> createBuffer(const BufferDesc& desc) override {
        return std::make_unique<VulkanBuffer>(context_, desc);
    }

    [[nodiscard]] std::unique_ptr<Pipeline> createPipeline(const PipelineDesc& desc) override {
        return std::make_unique<VulkanPipeline>(context_, swapchain_.format(), desc);
    }

    [[nodiscard]] CommandList& commandList() override {
        return command_list_;
    }

    [[nodiscard]] std::uint32_t validationErrorCount() const noexcept override {
        return context_.validationErrorCount();
    }

private:
    Context context_;
    Swapchain swapchain_;
    VulkanCommandList command_list_;
    ClearColor clear_color_{};
};

} // namespace ow::rhi::vulkan_backend

namespace ow::rhi {

std::unique_ptr<Device> createVulkanDevice(const VulkanDeviceDesc& desc) {
    if (desc.native_window_ == nullptr) {
        throw std::runtime_error("Vulkan 后端需要非空的原生窗口句柄");
    }
    return std::make_unique<vulkan_backend::VulkanDevice>(desc.native_window_,
                                                          desc.enable_validation_);
}

} // namespace ow::rhi
