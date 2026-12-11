// WebView 插件：WebKitGTK 离屏渲染到引擎纹理。
// 依赖系统 webkit2gtk-4.1（GTK3）；未找到时插件不构建。
//
// 线程模型：构造时启动共享 GTK 线程，WebKit 全部操作在该线程；
// update() 在主线程把最新快照上传到 RHI 纹理。多个 WebView 共享同一 GTK 线程。
// 限制：默认 10fps 快照刷新；提供点击、键盘、滚轮、拖拽与合成 IME 预编辑事件注入
// （合成事件不触发原生 HTML5 拖放/系统输入法），真实 IME 与光标定位需平台集成。

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include <ow/gfx/texture.hpp>
#include <ow/rhi/rhi.hpp>

namespace webview {

class WebView {
public:
    // 宽高为逻辑像素；纹理实际按此尺寸创建，快照缩放对齐。
    WebView(ow::rhi::Device& device, std::uint32_t width, std::uint32_t height);
    ~WebView();
    WebView(const WebView&) = delete;
    WebView& operator=(const WebView&) = delete;
    WebView(WebView&&) = delete;
    WebView& operator=(WebView&&) = delete;

    // GTK/WebKit 是否可用（无显示环境时为 false）。
    [[nodiscard]] bool available() const noexcept;

    // 加载 URL（http/https/file/data）或 HTML 字符串；在 GTK 线程执行。
    bool loadUrl(std::string_view url);
    bool loadHtml(std::string html, std::string_view base_uri = "about:blank");

    // 主线程每帧调用：有新快照时上传纹理（内部等待 GPU 空闲）。
    void update();

    // 注入一次点击（CSS 像素坐标）：elementFromPoint(x,y).click()
    void click(float x, float y);
    // 注入键盘按下/抬起：key 如 "a"/"W"/" "，code 如 "KeyA"/"Space"。
    // 只接受 ASCII 字母数字与 -_+ 空格，拒绝其他字符。
    void sendKey(std::string_view key, std::string_view code, bool pressed);
    // 注入滚轮事件并对页面执行 window.scrollBy(dx, dy)
    void scroll(float delta_x, float delta_y);
    // 注入鼠标拖拽事件序列（pointer + mouse，应用层监听可收到；
    // 合成事件不触发浏览器原生 HTML5 拖放）。steps 1..64。
    void drag(float from_x, float from_y, float to_x, float to_y, int steps = 8);
    // 注入合成 IME 预编辑事件：text 作为 compositionupdate/end 的 data。
    // commit=false 只更新预编辑，commit=true 结束组合；不接管系统输入法与光标定位。
    void imeCompose(std::string_view text, bool commit);

    // 快照刷新间隔（毫秒，默认 100）
    void setRefreshInterval(std::uint32_t milliseconds);

    [[nodiscard]] std::shared_ptr<ow::gfx::Texture> texture() const noexcept;
    [[nodiscard]] bool ready() const noexcept;
    [[nodiscard]] std::uint64_t frameCount() const noexcept;
    [[nodiscard]] std::string lastError() const;
    [[nodiscard]] ow::rhi::Extent2D size() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace webview
