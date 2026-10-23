// 调试 UI：Dear ImGui 叠加层（帧统计、场景/光照面板、自定义面板）。
// 职责：
//   - 初始化 ImGui 的 SDL3/Vulkan 后端（动态渲染，不创建 render pass）
//   - 每帧开始/结束 ImGui 帧，并把绘制数据录进当前命令列表
//   - 接管原始 SDL 事件（窗口的 EventSink），保证输入框/滑块可用
//   - 暴露 wantsMouse/wantsKeyboard：游戏输入应据此让位
// 约束：
//   - 必须在 rhi::Device 与 gfx::Window 之后构造、之前销毁
//   - 只能用于 Vulkan 后端（工具层逃口，不进入 RHI 抽象契约）
// 线程安全：主线程。

#pragma once

#include <cstdint>
#include <functional>
#include <memory>

#include "ow/rhi/rhi.hpp"

namespace ow::gfx {
class Window;
} // namespace ow::gfx

namespace ow::debug {

// 帧统计（示例/工具填入，叠加层负责显示）
struct FrameStats {
    float fps_ = 0.0f;
    float frame_ms_ = 0.0f;
    std::uint32_t draw_calls_ = 0;
    std::uint32_t entity_count_ = 0;
};

class DebugOverlay {
public:
    DebugOverlay(rhi::Device& device, gfx::Window& window);
    ~DebugOverlay();
    DebugOverlay(const DebugOverlay&) = delete;
    DebugOverlay& operator=(const DebugOverlay&) = delete;
    DebugOverlay(DebugOverlay&&) = delete;
    DebugOverlay& operator=(DebugOverlay&&) = delete;

    // 每帧：beginFrame（ImGui::NewFrame）→ 游戏/面板更新 → endFrame（绘制）
    void beginFrame();
    void endFrame(rhi::CommandList& commands);

    void setStats(const FrameStats& stats);
    // 自定义面板回调（在 ImGui 帧内执行，可自由调用 ImGui API；仅面板可见时调用）
    void setPanel(std::function<void()> panel);
    // HUD 回调（每帧调用，不受面板可见性影响；用于准星/得分等常驻 UI）
    void setHud(std::function<void()> hud);

    void setVisible(bool visible) noexcept;
    [[nodiscard]] bool visible() const noexcept;
    void toggleVisible() noexcept;

    // 游戏输入让位判断（鼠标/键盘是否被 ImGui 占用）
    [[nodiscard]] bool wantsMouse() const;
    [[nodiscard]] bool wantsKeyboard() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace ow::debug
