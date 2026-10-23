// 调试叠加层实现：ImGui 上下文 + SDL3/Vulkan 后端 + 事件接管。
// 依赖 Vulkan 类型仅限本文件（公共头不出现图形 API 类型）。

#include "ow/debug/overlay.hpp"

#include <filesystem>
#include <format>
#include <stdexcept>
#include <string>
#include <utility>

#include <SDL3/SDL.h>

#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_vulkan.h>

#include "ow/gfx/window.hpp"
#include "ow/log.hpp"
#include "ow/rhi/vulkan.hpp"

namespace ow::debug {
namespace {

// 中文字体候选：找不到时退回 ImGui 默认字体（英文可读，中文显示为方块）
const char* kFontCandidates[] = {
    "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/adobe-source-han-sans/SourceHanSansCN-Regular.otf",
    "/usr/share/fonts/wenquanyi/wqy-zenhei/wqy-zenhei.ttc",
};

} // namespace

struct DebugOverlay::Impl {
    rhi::Device* device = nullptr;
    gfx::Window* window = nullptr;
    std::function<void()> panel;
    std::function<void()> hud;
    FrameStats stats{};
    bool visible = true;
    bool initialized = false;

    void bindEventSink() {
        window->setEventSink([this](const void* native_event) {
            ImGui_ImplSDL3_ProcessEvent(static_cast<const SDL_Event*>(native_event));
        });
    }
};

DebugOverlay::DebugOverlay(rhi::Device& device, gfx::Window& window)
    : impl_(std::make_unique<Impl>()) {
    impl_->device = &device;
    impl_->window = &window;

    const rhi::NativeVulkanHandles handles = device.nativeVulkanHandles();
    if (handles.device_ == nullptr || handles.instance_ == nullptr) {
        throw std::runtime_error("调试叠加层需要 Vulkan 后端（原生句柄为空）");
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = nullptr;  // 不落盘 imgui.ini，避免污染运行目录

    for (const char* candidate : kFontCandidates) {
        if (std::filesystem::exists(candidate)) {
            const ImWchar* ranges = io.Fonts->GetGlyphRangesChineseSimplifiedCommon();
            if (io.Fonts->AddFontFromFileTTF(candidate, 17.0f, nullptr, ranges) != nullptr) {
                OW_LOG_INFO("调试 UI 字体：{}", candidate);
            }
            break;
        }
    }

    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 6.0f;
    style.FrameRounding = 4.0f;
    style.WindowBorderSize = 1.0f;
    style.Colors[ImGuiCol_WindowBg].w = 0.88f;

    if (!ImGui_ImplSDL3_InitForVulkan(static_cast<SDL_Window*>(window.nativeHandle()))) {
        ImGui::DestroyContext();
        throw std::runtime_error("ImGui SDL3 后端初始化失败");
    }

    ImGui_ImplVulkan_InitInfo init{};
    init.ApiVersion = handles.api_version_;
    init.Instance = static_cast<VkInstance>(handles.instance_);
    init.PhysicalDevice = static_cast<VkPhysicalDevice>(handles.physical_device_);
    init.Device = static_cast<VkDevice>(handles.device_);
    init.QueueFamily = handles.queue_family_;
    init.Queue = static_cast<VkQueue>(handles.queue_);
    init.DescriptorPoolSize = 64;  // 由 ImGui 内部创建描述符池
    init.MinImageCount = handles.min_image_count_;
    init.ImageCount = handles.image_count_;
    init.MSAASamples = static_cast<VkSampleCountFlagBits>(handles.sample_count_);
    init.UseDynamicRendering = true;
    init.MinAllocationSize = 1024 * 1024;

    VkFormat color_format = static_cast<VkFormat>(handles.color_format_);
    init.PipelineRenderingCreateInfo.sType =
        VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    init.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    init.PipelineRenderingCreateInfo.pColorAttachmentFormats = &color_format;
    // 与 Vulkan 后端交换链深度格式一致（Swapchain::DEPTH_FORMAT）；
    // 动态渲染时 pipeline 的附件格式必须匹配当前 VkRenderingInfo
    init.PipelineRenderingCreateInfo.depthAttachmentFormat = VK_FORMAT_D32_SFLOAT;

    ImGui_ImplVulkan_Init(&init);
    impl_->bindEventSink();
    impl_->initialized = true;
    OW_LOG_INFO("调试叠加层就绪：ImGui {}（F1 开关）", IMGUI_VERSION);
}

DebugOverlay::~DebugOverlay() {
    if (impl_->window != nullptr) {
        impl_->window->setEventSink({});
    }
    if (impl_->initialized) {
        impl_->device->waitIdle();
        ImGui_ImplVulkan_Shutdown();
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
    }
}

void DebugOverlay::beginFrame() {
    ImGui_ImplSDL3_NewFrame();
    ImGui_ImplVulkan_NewFrame();
    ImGui::NewFrame();
}

void DebugOverlay::endFrame(rhi::CommandList& commands) {
    (void)commands;  // ImGui 通过原生命令缓冲录制（工具层逃口），保留接口对称
    if (impl_->visible) {
        // 内置统计窗口
        ImGui::SetNextWindowPos(ImVec2(12.0f, 12.0f), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(300.0f, 0.0f), ImGuiCond_FirstUseEver);
        if (ImGui::Begin("调试面板")) {
            ImGui::Text("FPS %.1f（%.2f ms）", impl_->stats.fps_, impl_->stats.frame_ms_);
            ImGui::Text("draw calls %u / 实体 %u", impl_->stats.draw_calls_,
                        impl_->stats.entity_count_);
            ImGui::Separator();
            if (impl_->panel) {
                impl_->panel();
            }
        }
        ImGui::End();
    }

    if (impl_->hud) {
        impl_->hud();
    }

    ImGui::Render();
    const rhi::NativeVulkanHandles handles = impl_->device->nativeVulkanHandles();
    if (handles.command_buffer_ == nullptr || ImGui::GetDrawData() == nullptr) {
        return;
    }
    ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(),
                                    static_cast<VkCommandBuffer>(handles.command_buffer_));
    // commands 仅为接口对称保留：ImGui 需要原生命令缓冲录制（工具层逃口）
}

void DebugOverlay::setStats(const FrameStats& stats) {
    impl_->stats = stats;
}

void DebugOverlay::setPanel(std::function<void()> panel) {
    impl_->panel = std::move(panel);
}

void DebugOverlay::setHud(std::function<void()> hud) {
    impl_->hud = std::move(hud);
}

void DebugOverlay::setVisible(bool visible) noexcept {
    impl_->visible = visible;
}

bool DebugOverlay::visible() const noexcept {
    return impl_->visible;
}

void DebugOverlay::toggleVisible() noexcept {
    impl_->visible = !impl_->visible;
}

bool DebugOverlay::wantsMouse() const {
    return ImGui::GetIO().WantCaptureMouse;
}

bool DebugOverlay::wantsKeyboard() const {
    return ImGui::GetIO().WantCaptureKeyboard;
}

} // namespace ow::debug
