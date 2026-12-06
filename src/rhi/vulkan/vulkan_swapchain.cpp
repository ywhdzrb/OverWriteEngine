// Vulkan 后端：交换链实现（帧交换、重建、深度附件、命令录制骨架）。
// 适配自早期 gfx 模块的 Swapchain。

#include "vulkan_internal.hpp"

#include <algorithm>
#include <format>
#include <stdexcept>
#include <vector>

#include <SDL3/SDL.h>

#include "ow/log.hpp"

namespace ow::rhi::vulkan_backend {
namespace {

void requireSuccess(VkResult result, const char* operation) {
    if (result != VK_SUCCESS) {
        throw std::runtime_error(std::format("{}失败：{}", operation, vkResultName(result)));
    }
}

// 交换链范围：优先表面给定值；未定义时用窗口像素尺寸裁剪到允许区间
VkExtent2D chooseExtent(const VkSurfaceCapabilitiesKHR& capabilities, std::uint32_t window_width,
                        std::uint32_t window_height) {
    if (capabilities.currentExtent.width != UINT32_MAX) {
        return capabilities.currentExtent;
    }
    VkExtent2D extent{};
    extent.width = std::clamp(window_width, capabilities.minImageExtent.width,
                              capabilities.maxImageExtent.width);
    extent.height = std::clamp(window_height, capabilities.minImageExtent.height,
                               capabilities.maxImageExtent.height);
    return extent;
}

// 表面格式：优先 8 位 sRGB；处理单格式 UNDEFINED 的历史特例
VkSurfaceFormatKHR chooseSurfaceFormat(const std::vector<VkSurfaceFormatKHR>& formats) {
    if (formats.size() == 1 && formats.front().format == VK_FORMAT_UNDEFINED) {
        return {VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    }
    for (const VkSurfaceFormatKHR& format : formats) {
        if (format.format == VK_FORMAT_B8G8R8A8_SRGB &&
            format.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            return format;
        }
    }
    return formats.front();
}

// 呈现模式：优先 MAILBOX（低延迟）；FIFO 由规范保证恒可用，作为保底
VkPresentModeKHR choosePresentMode(const std::vector<VkPresentModeKHR>& modes) {
    for (const VkPresentModeKHR mode : modes) {
        if (mode == VK_PRESENT_MODE_MAILBOX_KHR) {
            return mode;
        }
    }
    return VK_PRESENT_MODE_FIFO_KHR;
}

// 合成模式：优先不透明；否则取第一个受支持位
VkCompositeAlphaFlagBitsKHR chooseCompositeAlpha(VkCompositeAlphaFlagsKHR supported) {
    if ((supported & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) != 0) {
        return VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    }
    for (std::uint32_t bit = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
         bit <= VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR; bit <<= 1) {
        if ((supported & bit) != 0) {
            return static_cast<VkCompositeAlphaFlagBitsKHR>(bit);
        }
    }
    return VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
}

} // namespace

Swapchain::Swapchain(Context& context, void* native_window)
    : context_(context), window_(native_window), sample_count_(context.sampleCount()) {
    createFrameSlots();
    createSwapchainResources();
}

Swapchain::~Swapchain() {
    vkDeviceWaitIdle(context_.device());
    destroySwapchainResources();
    destroyFrameSlots();
}

bool Swapchain::beginFrame(const ClearColor& clear_color) {
    clear_color_ = clear_color;

    // 最小化保护：尺寸为 0 时既不渲染也不重建
    int window_width = 0;
    int window_height = 0;
    SDL_GetWindowSizeInPixels(static_cast<SDL_Window*>(window_), &window_width, &window_height);
    if (window_width <= 0 || window_height <= 0) {
        return false;
    }

    if (rebuild_pending_ || static_cast<std::uint32_t>(window_width) != extent_.width ||
        static_cast<std::uint32_t>(window_height) != extent_.height) {
        rebuild();
    }

    FrameSlot& frame = frames_[frame_slot_];
    requireSuccess(vkWaitForFences(context_.device(), 1, &frame.in_flight_, VK_TRUE, UINT64_MAX),
                   "等待帧围栏");

    std::uint32_t index = 0;
    const VkResult acquire =
        vkAcquireNextImageKHR(context_.device(), swapchain_, UINT64_MAX, frame.image_available_,
                              VK_NULL_HANDLE, &index);
    if (acquire == VK_ERROR_OUT_OF_DATE_KHR) {
        rebuild_pending_ = true;
        return false;
    }
    if (acquire != VK_SUCCESS && acquire != VK_SUBOPTIMAL_KHR) {
        throw std::runtime_error(std::format("获取交换链图像失败：{}", vkResultName(acquire)));
    }
    if (acquire == VK_SUBOPTIMAL_KHR) {
        rebuild_pending_ = true;  // 本帧可继续呈现，下帧重建
    }

    image_index_ = index;
    requireSuccess(vkResetFences(context_.device(), 1, &frame.in_flight_), "重置帧围栏");
    requireSuccess(vkResetCommandPool(context_.device(), frame.pool_, 0), "重置命令池");

    VkCommandBufferBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    requireSuccess(vkBeginCommandBuffer(frame.commands_, &begin_info), "开始命令录制");

    const bool use_msaa = sample_count_ != VK_SAMPLE_COUNT_1_BIT;

    // 颜色目标布局：MSAA 时交换链图像只作为 resolve 目标；否则直接作为渲染附件
    VkImageMemoryBarrier to_attachment{};
    to_attachment.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    to_attachment.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    to_attachment.newLayout = use_msaa ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL
                                       : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    to_attachment.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_attachment.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_attachment.image = images_[image_index_];
    to_attachment.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    to_attachment.srcAccessMask = 0;
    to_attachment.dstAccessMask = use_msaa ? VK_ACCESS_TRANSFER_WRITE_BIT
                                           : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    // 交换链图像来自 present 引擎，acquire 信号在 COLOR_ATTACHMENT_OUTPUT 等待；
    // 布局转换的 srcStage 必须覆盖该阶段，否则转换可能先于 acquire 完成
    vkCmdPipelineBarrier(frame.commands_, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                         use_msaa ? VK_PIPELINE_STAGE_TRANSFER_BIT
                                  : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &to_attachment);

    if (use_msaa) {
        // MSAA 颜色附件：每帧丢弃旧内容（清屏重写），转为 COLOR_ATTACHMENT
        VkImageMemoryBarrier msaa_barrier{};
        msaa_barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        msaa_barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        msaa_barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        msaa_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        msaa_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        msaa_barrier.image = msaa_color_images_[image_index_];
        msaa_barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        msaa_barrier.srcAccessMask = 0;
        msaa_barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        vkCmdPipelineBarrier(frame.commands_, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0,
                             nullptr, 1, &msaa_barrier);
    }

    // 深度布局：UNDEFINED → DEPTH_ATTACHMENT_OPTIMAL（每帧整体清除重写）
    VkImageMemoryBarrier depth_barrier{};
    depth_barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    depth_barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    depth_barrier.newLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depth_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    depth_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    depth_barrier.image = depth_image_;
    depth_barrier.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    depth_barrier.srcAccessMask = 0;
    depth_barrier.dstAccessMask =
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    vkCmdPipelineBarrier(frame.commands_, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, 0, 0, nullptr, 0, nullptr, 1,
                         &depth_barrier);

    in_frame_ = true;
    return true;
}

void Swapchain::beginPass() {
    if (!in_frame_ || in_pass_) {
        return;
    }
    FrameSlot& frame = frames_[frame_slot_];
    const bool use_msaa = sample_count_ != VK_SAMPLE_COUNT_1_BIT;
    // 动态渲染开始：清除并开启绘制区段
    VkClearValue clear_value{};
    clear_value.color.float32[0] = clear_color_.red_;
    clear_value.color.float32[1] = clear_color_.green_;
    clear_value.color.float32[2] = clear_color_.blue_;
    clear_value.color.float32[3] = clear_color_.alpha_;

    VkRenderingAttachmentInfo color_attachment{};
    color_attachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    color_attachment.imageView = use_msaa ? msaa_color_views_[image_index_]
                                          : image_views_[image_index_];
    color_attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color_attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color_attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color_attachment.clearValue = clear_value;

    VkRenderingAttachmentInfo depth_attachment{};
    depth_attachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    depth_attachment.imageView = depth_view_;
    depth_attachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depth_attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth_attachment.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depth_attachment.clearValue.depthStencil = {1.0f, 0};

    VkRenderingInfo rendering{};
    rendering.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    rendering.renderArea = {{0, 0}, extent_};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &color_attachment;
    rendering.pDepthAttachment = &depth_attachment;
    vkCmdBeginRendering(frame.commands_, &rendering);

    // 视口与剪刀固定为交换链范围（分屏/多视口需求出现时再扩 RHI 接口）
    VkViewport viewport{};
    viewport.x = 0.0f;
    viewport.y = 0.0f;
    viewport.width = static_cast<float>(extent_.width);
    viewport.height = static_cast<float>(extent_.height);
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;
    vkCmdSetViewport(frame.commands_, 0, 1, &viewport);
    VkRect2D scissor{};
    scissor.offset = {0, 0};
    scissor.extent = extent_;
    vkCmdSetScissor(frame.commands_, 0, 1, &scissor);

    in_pass_ = true;
}

void Swapchain::endPass() {
    if (!in_pass_) {
        return;
    }
    vkCmdEndRendering(frames_[frame_slot_].commands_);
    in_pass_ = false;
}


void Swapchain::endFrame() {
    if (!in_frame_) {
        return;
    }
    FrameSlot& frame = frames_[frame_slot_];
    endPass();

    const bool use_msaa = sample_count_ != VK_SAMPLE_COUNT_1_BIT;
    if (use_msaa) {
        // MSAA 颜色 → TRANSFER_SRC，交换链图像保持 TRANSFER_DST（beginFrame 已转换）
        VkImageMemoryBarrier msaa_to_src{};
        msaa_to_src.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        msaa_to_src.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        msaa_to_src.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        msaa_to_src.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        msaa_to_src.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        msaa_to_src.image = msaa_color_images_[image_index_];
        msaa_to_src.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        msaa_to_src.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        msaa_to_src.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(frame.commands_, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &msaa_to_src);

        VkImageResolve resolve{};
        resolve.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        resolve.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        resolve.extent = {extent_.width, extent_.height, 1};
        vkCmdResolveImage(frame.commands_, msaa_color_images_[image_index_],
                          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, images_[image_index_],
                          VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &resolve);

        VkImageMemoryBarrier to_present{};
        to_present.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        to_present.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        to_present.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        to_present.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        to_present.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        to_present.image = images_[image_index_];
        to_present.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        to_present.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        to_present.dstAccessMask = 0;
        vkCmdPipelineBarrier(frame.commands_, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &to_present);
    } else {
        // 直接渲染到交换链：COLOR_ATTACHMENT_OPTIMAL → PRESENT_SRC_KHR
        VkImageMemoryBarrier to_present{};
        to_present.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        to_present.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        to_present.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        to_present.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        to_present.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        to_present.image = images_[image_index_];
        to_present.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        to_present.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        to_present.dstAccessMask = 0;
        vkCmdPipelineBarrier(frame.commands_, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                             VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1,
                             &to_present);
    }

    requireSuccess(vkEndCommandBuffer(frame.commands_), "结束命令录制");

    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &frame.image_available_;
    submit.pWaitDstStageMask = &wait_stage;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &frame.commands_;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &render_finished_[image_index_];
    requireSuccess(vkQueueSubmit(context_.graphicsQueue(), 1, &submit, frame.in_flight_),
                   "提交图形队列");

    VkPresentInfoKHR present{};
    present.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores = &render_finished_[image_index_];
    present.swapchainCount = 1;
    present.pSwapchains = &swapchain_;
    present.pImageIndices = &image_index_;
    const VkResult result = vkQueuePresentKHR(context_.presentQueue(), &present);
    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) {
        rebuild_pending_ = true;
    } else if (result != VK_SUCCESS) {
        throw std::runtime_error(std::format("图像呈现失败：{}", vkResultName(result)));
    }

    in_frame_ = false;
    frame_slot_ = (frame_slot_ + 1) % static_cast<std::uint32_t>(frames_.size());
}

void Swapchain::waitIdle() {
    vkDeviceWaitIdle(context_.device());
}

VkCommandBuffer Swapchain::commandBuffer() const noexcept {
    return frames_[frame_slot_].commands_;
}

VkExtent2D Swapchain::extent() const noexcept {
    return extent_;
}

VkFormat Swapchain::format() const noexcept {
    return format_;
}

void Swapchain::createFrameSlots() {
    for (FrameSlot& frame : frames_) {
        VkCommandPoolCreateInfo pool_info{};
        pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pool_info.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        pool_info.queueFamilyIndex = context_.graphicsFamily();
        requireSuccess(vkCreateCommandPool(context_.device(), &pool_info, nullptr, &frame.pool_),
                       "命令池创建");

        VkCommandBufferAllocateInfo allocate_info{};
        allocate_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocate_info.commandPool = frame.pool_;
        allocate_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocate_info.commandBufferCount = 1;
        requireSuccess(
            vkAllocateCommandBuffers(context_.device(), &allocate_info, &frame.commands_),
            "命令缓冲分配");

        VkSemaphoreCreateInfo semaphore_info{};
        semaphore_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        requireSuccess(vkCreateSemaphore(context_.device(), &semaphore_info, nullptr,
                                         &frame.image_available_),
                       "图像就绪信号量创建");

        VkFenceCreateInfo fence_info{};
        fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        requireSuccess(vkCreateFence(context_.device(), &fence_info, nullptr, &frame.in_flight_),
                       "帧围栏创建");
    }
}

void Swapchain::destroyFrameSlots() {
    for (FrameSlot& frame : frames_) {
        if (frame.in_flight_ != VK_NULL_HANDLE) {
            vkDestroyFence(context_.device(), frame.in_flight_, nullptr);
        }
        if (frame.image_available_ != VK_NULL_HANDLE) {
            vkDestroySemaphore(context_.device(), frame.image_available_, nullptr);
        }
        if (frame.pool_ != VK_NULL_HANDLE) {
            vkDestroyCommandPool(context_.device(), frame.pool_, nullptr);
        }
        frame = {};
    }
}

void Swapchain::createSwapchainResources() {
    const VkPhysicalDevice physical = context_.physicalDevice();

    VkSurfaceCapabilitiesKHR capabilities{};
    requireSuccess(
        vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, context_.surface(), &capabilities),
        "查询表面能力");

    std::uint32_t format_count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical, context_.surface(), &format_count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(format_count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical, context_.surface(), &format_count,
                                         formats.data());

    std::uint32_t mode_count = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(physical, context_.surface(), &mode_count, nullptr);
    std::vector<VkPresentModeKHR> present_modes(mode_count);
    vkGetPhysicalDeviceSurfacePresentModesKHR(physical, context_.surface(), &mode_count,
                                              present_modes.data());

    if (formats.empty() || present_modes.empty()) {
        throw std::runtime_error("表面不支持任何图像格式或呈现模式");
    }

    const VkSurfaceFormatKHR surface_format = chooseSurfaceFormat(formats);
    const VkPresentModeKHR present_mode = choosePresentMode(present_modes);
    format_ = surface_format.format;

    int window_width = 0;
    int window_height = 0;
    SDL_GetWindowSizeInPixels(static_cast<SDL_Window*>(window_), &window_width, &window_height);
    extent_ = chooseExtent(capabilities, static_cast<std::uint32_t>(window_width),
                           static_cast<std::uint32_t>(window_height));

    std::uint32_t image_count = capabilities.minImageCount + 1;
    if (capabilities.maxImageCount > 0 && image_count > capabilities.maxImageCount) {
        image_count = capabilities.maxImageCount;
    }

    std::uint32_t family_indices[] = {context_.graphicsFamily(), context_.presentFamily()};
    const bool single_family = context_.graphicsFamily() == context_.presentFamily();
    VkSharingMode sharing_mode = VK_SHARING_MODE_EXCLUSIVE;
    std::uint32_t family_count = 0;
    if (!single_family) {
        sharing_mode = VK_SHARING_MODE_CONCURRENT;
        family_count = 2;
    }

    // MSAA 需要交换链图像能作为 resolve 目标（TRANSFER_DST）
    if (sample_count_ != VK_SAMPLE_COUNT_1_BIT &&
        (capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) == 0) {
        OW_LOG_WARN("交换链不支持 TRANSFER_DST，MSAA 回退为关闭");
        sample_count_ = VK_SAMPLE_COUNT_1_BIT;
    }

    VkSwapchainCreateInfoKHR create_info{};
    create_info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    create_info.surface = context_.surface();
    create_info.minImageCount = image_count;
    create_info.imageFormat = surface_format.format;
    create_info.imageColorSpace = surface_format.colorSpace;
    create_info.imageExtent = extent_;
    create_info.imageArrayLayers = 1;
    create_info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (sample_count_ != VK_SAMPLE_COUNT_1_BIT) {
        create_info.imageUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    }
    create_info.imageSharingMode = sharing_mode;
    create_info.queueFamilyIndexCount = family_count;
    create_info.pQueueFamilyIndices = family_count > 0 ? family_indices : nullptr;
    create_info.preTransform = capabilities.currentTransform;
    create_info.compositeAlpha = chooseCompositeAlpha(capabilities.supportedCompositeAlpha);
    create_info.presentMode = present_mode;
    create_info.clipped = VK_TRUE;
    create_info.oldSwapchain = VK_NULL_HANDLE;

    requireSuccess(vkCreateSwapchainKHR(context_.device(), &create_info, nullptr, &swapchain_),
                   "交换链创建");

    std::uint32_t actual_count = 0;
    vkGetSwapchainImagesKHR(context_.device(), swapchain_, &actual_count, nullptr);
    images_.resize(actual_count);
    vkGetSwapchainImagesKHR(context_.device(), swapchain_, &actual_count, images_.data());

    image_views_.resize(actual_count);
    for (std::uint32_t i = 0; i < actual_count; ++i) {
        VkImageViewCreateInfo view_info{};
        view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view_info.image = images_[i];
        view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view_info.format = format_;
        view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        requireSuccess(vkCreateImageView(context_.device(), &view_info, nullptr, &image_views_[i]),
                       "交换链图像视图创建");
    }

    render_finished_.resize(actual_count);
    for (VkSemaphore& semaphore : render_finished_) {
        VkSemaphoreCreateInfo semaphore_info{};
        semaphore_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        requireSuccess(vkCreateSemaphore(context_.device(), &semaphore_info, nullptr, &semaphore),
                       "呈现信号量创建");
    }

    createDepthResources();
    createMsaaColorResources();

    OW_LOG_INFO("交换链就绪：{}x{}，{} 图像，呈现模式 {}，VkFormat({})，MSAA {}x", extent_.width,
                extent_.height, actual_count, static_cast<int>(present_mode),
                static_cast<int>(format_), static_cast<int>(sample_count_));
}

void Swapchain::destroySwapchainResources() {
    destroyMsaaColorResources();
    destroyDepthResources();

    for (const VkSemaphore semaphore : render_finished_) {
        vkDestroySemaphore(context_.device(), semaphore, nullptr);
    }
    render_finished_.clear();

    for (const VkImageView view : image_views_) {
        vkDestroyImageView(context_.device(), view, nullptr);
    }
    image_views_.clear();
    images_.clear();

    if (swapchain_ != VK_NULL_HANDLE) {
        vkDestroySwapchainKHR(context_.device(), swapchain_, nullptr);
        swapchain_ = VK_NULL_HANDLE;
    }
}

void Swapchain::createDepthResources() {
    try {
        VkImageCreateInfo image_info{};
        image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        image_info.imageType = VK_IMAGE_TYPE_2D;
        image_info.format = DEPTH_FORMAT;
        image_info.extent = {extent_.width, extent_.height, 1};
        image_info.mipLevels = 1;
        image_info.arrayLayers = 1;
        image_info.samples = sample_count_;
        image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
        image_info.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        requireSuccess(vkCreateImage(context_.device(), &image_info, nullptr, &depth_image_),
                       "深度图像创建");

        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(context_.device(), depth_image_, &requirements);
        VkMemoryAllocateInfo allocate_info{};
        allocate_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocate_info.allocationSize = requirements.size;
        allocate_info.memoryTypeIndex = context_.findMemoryType(requirements.memoryTypeBits,
                                                                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        requireSuccess(vkAllocateMemory(context_.device(), &allocate_info, nullptr, &depth_memory_),
                       "深度内存分配");
        context_.trackMemoryAllocate(depth_memory_, allocate_info.allocationSize);
        requireSuccess(vkBindImageMemory(context_.device(), depth_image_, depth_memory_, 0),
                       "深度内存绑定");

        VkImageViewCreateInfo view_info{};
        view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        view_info.image = depth_image_;
        view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view_info.format = DEPTH_FORMAT;
        view_info.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        requireSuccess(vkCreateImageView(context_.device(), &view_info, nullptr, &depth_view_),
                       "深度视图创建");
    } catch (...) {
        destroyDepthResources();
        throw;
    }
}

void Swapchain::destroyDepthResources() {
    if (depth_view_ != VK_NULL_HANDLE) {
        vkDestroyImageView(context_.device(), depth_view_, nullptr);
        depth_view_ = VK_NULL_HANDLE;
    }
    if (depth_memory_ != VK_NULL_HANDLE) {
        vkFreeMemory(context_.device(), depth_memory_, nullptr);
        depth_memory_ = VK_NULL_HANDLE;
    }
    if (depth_image_ != VK_NULL_HANDLE) {
        vkDestroyImage(context_.device(), depth_image_, nullptr);
        depth_image_ = VK_NULL_HANDLE;
    }
}

void Swapchain::createMsaaColorResources() {
    if (sample_count_ == VK_SAMPLE_COUNT_1_BIT) {
        return;
    }
    const std::size_t count = images_.size();
    msaa_color_images_.assign(count, VK_NULL_HANDLE);
    msaa_color_memories_.assign(count, VK_NULL_HANDLE);
    msaa_color_views_.assign(count, VK_NULL_HANDLE);
    try {
        for (std::size_t i = 0; i < count; ++i) {
            VkImageCreateInfo image_info{};
            image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
            image_info.imageType = VK_IMAGE_TYPE_2D;
            image_info.format = format_;
            image_info.extent = {extent_.width, extent_.height, 1};
            image_info.mipLevels = 1;
            image_info.arrayLayers = 1;
            image_info.samples = sample_count_;
            image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
            image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
            image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            requireSuccess(vkCreateImage(context_.device(), &image_info, nullptr,
                                         &msaa_color_images_[i]),
                           "MSAA 颜色图像创建");

            VkMemoryRequirements requirements{};
            vkGetImageMemoryRequirements(context_.device(), msaa_color_images_[i], &requirements);
            VkMemoryAllocateInfo allocate_info{};
            allocate_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            allocate_info.allocationSize = requirements.size;
            allocate_info.memoryTypeIndex = context_.findMemoryType(
                requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            requireSuccess(vkAllocateMemory(context_.device(), &allocate_info, nullptr,
                                            &msaa_color_memories_[i]),
                           "MSAA 颜色内存分配");
            context_.trackMemoryAllocate(msaa_color_memories_[i], allocate_info.allocationSize);
            requireSuccess(vkBindImageMemory(context_.device(), msaa_color_images_[i],
                                             msaa_color_memories_[i], 0),
                           "MSAA 颜色内存绑定");

            VkImageViewCreateInfo view_info{};
            view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            view_info.image = msaa_color_images_[i];
            view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
            view_info.format = format_;
            view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            requireSuccess(vkCreateImageView(context_.device(), &view_info, nullptr,
                                             &msaa_color_views_[i]),
                           "MSAA 颜色视图创建");
        }
    } catch (...) {
        destroyMsaaColorResources();
        throw;
    }
}

void Swapchain::destroyMsaaColorResources() {
    for (const VkImageView view : msaa_color_views_) {
        if (view != VK_NULL_HANDLE) {
            vkDestroyImageView(context_.device(), view, nullptr);
        }
    }
    msaa_color_views_.clear();
    for (const VkDeviceMemory memory : msaa_color_memories_) {
        if (memory != VK_NULL_HANDLE) {
            context_.trackMemoryFree(memory);
            vkFreeMemory(context_.device(), memory, nullptr);
        }
    }
    msaa_color_memories_.clear();
    for (const VkImage image : msaa_color_images_) {
        if (image != VK_NULL_HANDLE) {
            vkDestroyImage(context_.device(), image, nullptr);
        }
    }
    msaa_color_images_.clear();
}

void Swapchain::rebuild() {
    vkDeviceWaitIdle(context_.device());
    destroySwapchainResources();
    createSwapchainResources();
    rebuild_pending_ = false;
    in_frame_ = false;
    in_pass_ = false;
    OW_LOG_INFO("交换链已重建：{}x{}", extent_.width, extent_.height);
}

} // namespace ow::rhi::vulkan_backend
