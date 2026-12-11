// WebView 插件实现：共享 GTK/WebKit 线程 + 离屏快照 + 纹理上传。

#include "webview.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#include <cairo.h>
#include <gtk/gtk.h>
#include <webkit2/webkit2.h>

#include <ow/log.hpp>

namespace webview {
namespace {

struct ViewState {
    std::uint32_t id_ = 0;
    std::uint32_t width_ = 1;
    std::uint32_t height_ = 1;
    WebKitWebView* view_ = nullptr;  // 仅 GTK 线程
    WebKitWebContext* context_ = nullptr;  // 仅 GTK 线程
    GtkWidget* offscreen_ = nullptr;  // 仅 GTK 线程
    bool loaded_ = false;
    bool removed_ = false;
    bool destroyed_ = false;
    bool snapshot_pending_ = false;
    bool ready_ = false;
    std::uint64_t frames_ = 0;
    std::string pending_url_;
    std::string pending_html_;
    std::string pending_base_uri_;
    std::vector<std::string> pending_scripts_;
    std::vector<std::byte> pixels_;  // RGBA8，主线程消费
    bool dirty_ = false;
    std::string error_;
    std::int64_t last_snapshot_us_ = 0;
    std::uint32_t refresh_ms_ = 100;
};

struct SnapshotRequest;
struct Runtime;

// 进程级共享 GTK 运行时；有意泄漏到进程退出（避免静态析构顺序与 GTK 线程 join）。
// ponytail: 单线程 + 每 33ms tick；视图数量大时改为事件驱动、快照请求合批。
struct Runtime {
    std::mutex mutex_;
    std::condition_variable init_cv_;
    std::condition_variable destroy_cv_;
    std::unordered_map<std::uint32_t, std::shared_ptr<ViewState>> views_;
    std::uint32_t next_id_ = 1;
    bool started_ = false;
    bool initialized_ = false;
    bool init_failed_ = false;
    bool stopping_ = false;
    GMainLoop* loop_ = nullptr;
    std::thread thread_;

    ~Runtime();
    bool ensureStarted();
    void add(std::shared_ptr<ViewState> state);
    void remove(std::uint32_t id);
    void tick();
    void createView(ViewState& state);
    void destroyView(ViewState& state);
    void markLoaded(std::uint32_t id, bool loaded, const std::string& error);
    void handleSnapshot(ViewState& state, cairo_surface_t* surface);
};

Runtime& runtime() {
    static Runtime instance;
    return instance;
}

// 把 cairo 的 BGRA（预乘 alpha）缩放为 RGBA8 并强制不透明。
void copyScaledBgraToRgba(const unsigned char* source, int source_width, int source_height,
                          int stride, std::uint32_t target_width,
                          std::uint32_t target_height, std::vector<std::byte>& output) {
    output.resize(static_cast<std::size_t>(target_width) * target_height * 4U);
    if (source == nullptr || source_width <= 0 || source_height <= 0) {
        std::memset(output.data(), 0, output.size());
        return;
    }
    for (std::uint32_t y = 0; y < target_height; ++y) {
        const int source_y = static_cast<int>(
            (static_cast<std::uint64_t>(y) * static_cast<std::uint64_t>(source_height)) /
            target_height);
        const unsigned char* row = source + static_cast<std::size_t>(source_y) * stride;
        for (std::uint32_t x = 0; x < target_width; ++x) {
            const int source_x = static_cast<int>(
                (static_cast<std::uint64_t>(x) * static_cast<std::uint64_t>(source_width)) /
                target_width);
            const unsigned char* pixel = row + static_cast<std::size_t>(source_x) * 4U;
            std::byte* destination =
                output.data() + (static_cast<std::size_t>(y) * target_width + x) * 4U;
            destination[0] = static_cast<std::byte>(pixel[2]);  // R
            destination[1] = static_cast<std::byte>(pixel[1]);  // G
            destination[2] = static_cast<std::byte>(pixel[0]);  // B
            destination[3] = std::byte{0xFF};                    // 页面按不透明处理
        }
    }
}

void onLoadChanged(WebKitWebView* view, WebKitLoadEvent event, gpointer data) {
    auto* runtime_ptr = static_cast<Runtime*>(data);
    const auto id = static_cast<std::uint32_t>(
        GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(view), "ow-view-id")));
    if (event == WEBKIT_LOAD_FINISHED) {
        runtime_ptr->markLoaded(id, true, {});
    } else if (event == WEBKIT_LOAD_STARTED) {
        runtime_ptr->markLoaded(id, false, {});
    }
}

gboolean onLoadFailed(WebKitWebView* view, WebKitLoadEvent /*event*/, const gchar* /*uri*/,
                      GError* error, gpointer data) {
    auto* runtime_ptr = static_cast<Runtime*>(data);
    const auto id = static_cast<std::uint32_t>(
        GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(view), "ow-view-id")));
    runtime_ptr->markLoaded(id, false, error != nullptr ? error->message : "load failed");
    return FALSE;
}

void onScriptFinished(GObject* object, GAsyncResult* result, gpointer data) {
    GError* error = nullptr;
    JSCValue* value = webkit_web_view_evaluate_javascript_finish(
        WEBKIT_WEB_VIEW(object), result, &error);
    if (value != nullptr) {
        g_object_unref(value);
    }
    if (error != nullptr) {
        OW_LOG_WARN("[webview] JS 执行失败：{}", error->message);
        g_error_free(error);
    }
    (void)data;
}

struct SnapshotRequest {
    Runtime* runtime_ = nullptr;
    std::shared_ptr<ViewState> state_;
};

void onSnapshot(GObject* object, GAsyncResult* result, gpointer data) {
    auto* request = static_cast<SnapshotRequest*>(data);
    std::shared_ptr<ViewState> state = request->state_;
    Runtime* runtime_ptr = request->runtime_;
    delete request;

    GError* error = nullptr;
    cairo_surface_t* surface =
        webkit_web_view_get_snapshot_finish(WEBKIT_WEB_VIEW(object), result, &error);
    if (surface == nullptr) {
        std::lock_guard<std::mutex> lock(runtime_ptr->mutex_);
        state->snapshot_pending_ = false;
        state->error_ = error != nullptr ? error->message : "snapshot failed";
        if (error != nullptr) {
            g_error_free(error);
        }
        return;
    }
    {
        std::lock_guard<std::mutex> lock(runtime_ptr->mutex_);
        runtime_ptr->handleSnapshot(*state, surface);
    }
    cairo_surface_destroy(surface);
}

gboolean onTick(gpointer data) {
    static_cast<Runtime*>(data)->tick();
    return G_SOURCE_CONTINUE;
}

bool Runtime::ensureStarted() {
    std::unique_lock<std::mutex> lock(mutex_);
    if (started_) {
        init_cv_.wait_for(lock, std::chrono::seconds(8),
                          [this] { return initialized_ || init_failed_; });
        return initialized_;
    }
    started_ = true;
    // NVIDIA + Wayland：DMABUF 渲染器在线程内创建 GBM 失败，退回 CPU 合成
    setenv("WEBKIT_DISABLE_DMABUF_RENDERER", "1", 0);
    thread_ = std::thread([this] {
        int argc = 0;
        char** argv = nullptr;
        if (!gtk_init_check(&argc, &argv)) {
            std::lock_guard<std::mutex> guard(mutex_);
            init_failed_ = true;
            init_cv_.notify_all();
            return;
        }
        GMainLoop* loop = g_main_loop_new(nullptr, FALSE);
        {
            std::lock_guard<std::mutex> guard(mutex_);
            loop_ = loop;
            initialized_ = true;
            init_cv_.notify_all();
        }
        g_timeout_add(33, onTick, this);
        g_main_loop_run(loop);
        {
            std::lock_guard<std::mutex> guard(mutex_);
            for (auto& [id, state] : views_) {
                (void)id;
                destroyView(*state);
                state->destroyed_ = true;
            }
            views_.clear();
            loop_ = nullptr;
            destroy_cv_.notify_all();
        }
        g_main_loop_unref(loop);
    });
    init_cv_.wait_for(lock, std::chrono::seconds(8),
                      [this] { return initialized_ || init_failed_; });
    return initialized_;
}

Runtime::~Runtime() {
    GMainLoop* loop = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!started_) {
            return;
        }
        loop = loop_;
    }
    if (loop != nullptr) {
        g_main_loop_quit(loop);
    }
    if (thread_.joinable()) {
        thread_.join();
    }
}

void Runtime::add(std::shared_ptr<ViewState> state) {
    if (!ensureStarted()) {
        std::lock_guard<std::mutex> lock(mutex_);
        state->destroyed_ = true;
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    state->id_ = next_id_++;
    views_[state->id_] = std::move(state);
}

void Runtime::remove(std::uint32_t id) {
    std::unique_lock<std::mutex> lock(mutex_);
    const auto found = views_.find(id);
    if (found == views_.end()) {
        return;
    }
    // 持有 shared_ptr 再等待：GTK tick 可能在 wait 期间销毁并 erase map 节点，
    // 捕获迭代器会变成悬垂引用（ASAN heap-use-after-free）
    std::shared_ptr<ViewState> state = found->second;
    state->removed_ = true;
    const bool destroyed = destroy_cv_.wait_for(
        lock, std::chrono::seconds(3), [state] { return state->destroyed_; });
    if (!destroyed) {
        // 保留在 map 中由 GTK tick 继续销毁；直接 erase 会丢失视图并泄漏 WebKit 对象
        OW_LOG_WARN("WebView 销毁超时，保留状态等待 GTK 线程回收");
        return;
    }
    views_.erase(id);
    if (!views_.empty()) {
        return;
    }
    // 最后一个视图销毁后停止 GTK 线程：WebKit 的进程退出清理不能与 GTK 主循环并发
    GMainLoop* loop = loop_;
    lock.unlock();
    if (loop != nullptr) {
        g_main_loop_quit(loop);
    }
    if (thread_.joinable()) {
        thread_.join();
    }
    lock.lock();
    started_ = false;
    initialized_ = false;
    init_failed_ = false;
}

void Runtime::createView(ViewState& state) {
    if (state.view_ != nullptr) {
        return;
    }
    state.context_ = webkit_web_context_new();
    state.view_ = WEBKIT_WEB_VIEW(webkit_web_view_new_with_context(state.context_));
    gtk_widget_set_size_request(GTK_WIDGET(state.view_), static_cast<int>(state.width_),
                                static_cast<int>(state.height_));
    GdkRGBA background{1.0f, 1.0f, 1.0f, 1.0f};
    webkit_web_view_set_background_color(state.view_, &background);
    g_object_set_data(G_OBJECT(state.view_), "ow-view-id", GUINT_TO_POINTER(state.id_));
    g_signal_connect(state.view_, "load-changed", G_CALLBACK(onLoadChanged), this);
    g_signal_connect(state.view_, "load-failed", G_CALLBACK(onLoadFailed), this);

    state.offscreen_ = gtk_offscreen_window_new();
    gtk_widget_set_size_request(state.offscreen_, static_cast<int>(state.width_),
                                static_cast<int>(state.height_));
    gtk_container_add(GTK_CONTAINER(state.offscreen_), GTK_WIDGET(state.view_));
    gtk_widget_show_all(state.offscreen_);
}

void Runtime::destroyView(ViewState& state) {
    if (state.offscreen_ != nullptr) {
        if (state.view_ != nullptr) {
            webkit_web_view_stop_loading(state.view_);
            webkit_web_view_try_close(state.view_);
        }
        gtk_widget_destroy(state.offscreen_);
        state.offscreen_ = nullptr;
        state.view_ = nullptr;
    }
    if (state.context_ != nullptr) {
        g_object_unref(state.context_);
        state.context_ = nullptr;
    }
}

void Runtime::markLoaded(std::uint32_t id, bool loaded, const std::string& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = views_.find(id);
    if (found == views_.end()) {
        return;
    }
    found->second->loaded_ = loaded;
    if (!error.empty()) {
        found->second->error_ = error;
    }
}

void Runtime::handleSnapshot(ViewState& state, cairo_surface_t* surface) {
    state.snapshot_pending_ = false;
    if (surface == nullptr) {
        return;
    }
    cairo_surface_flush(surface);
    const int width = cairo_image_surface_get_width(surface);
    const int height = cairo_image_surface_get_height(surface);
    unsigned char* data = cairo_image_surface_get_data(surface);
    const int stride = cairo_image_surface_get_stride(surface);
    if (width <= 0 || height <= 0 || data == nullptr) {
        return;
    }
    copyScaledBgraToRgba(data, width, height, stride, state.width_, state.height_, state.pixels_);
    state.dirty_ = true;
    state.ready_ = true;
    ++state.frames_;
}

void Runtime::tick() {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::int64_t now = g_get_monotonic_time();
    for (auto iterator = views_.begin(); iterator != views_.end();) {
        std::shared_ptr<ViewState> state = iterator->second;
        if (state->removed_) {
            destroyView(*state);
            state->destroyed_ = true;
            destroy_cv_.notify_all();
            iterator = views_.erase(iterator);
            continue;
        }
        createView(*state);
        if (state->view_ != nullptr) {
            if (!state->pending_url_.empty()) {
                const std::string url = std::move(state->pending_url_);
                state->pending_url_.clear();
                state->loaded_ = false;
                webkit_web_view_load_uri(state->view_, url.c_str());
            } else if (!state->pending_html_.empty()) {
                const std::string html = std::move(state->pending_html_);
                const std::string base = std::move(state->pending_base_uri_);
                state->pending_html_.clear();
                state->pending_base_uri_.clear();
                state->loaded_ = false;
                webkit_web_view_load_html(state->view_, html.c_str(), base.c_str());
            }
            for (const std::string& script : state->pending_scripts_) {
                webkit_web_view_evaluate_javascript(state->view_, script.c_str(), -1, nullptr,
                                                    nullptr, nullptr, onScriptFinished,
                                                    state.get());
            }
            state->pending_scripts_.clear();
            if (state->loaded_ && !state->snapshot_pending_ &&
                now - state->last_snapshot_us_ >=
                    static_cast<std::int64_t>(state->refresh_ms_) * 1000) {
                state->last_snapshot_us_ = now;
                state->snapshot_pending_ = true;
                auto* request = new SnapshotRequest{this, state};
                webkit_web_view_get_snapshot(state->view_, WEBKIT_SNAPSHOT_REGION_VISIBLE,
                                             WEBKIT_SNAPSHOT_OPTIONS_NONE, nullptr,
                                             onSnapshot, request);
            }
        }
        ++iterator;
    }
}

} // namespace

struct WebView::Impl {
    ow::rhi::Device* device_ = nullptr;
    std::shared_ptr<ViewState> state_;
    std::shared_ptr<ow::gfx::Texture> texture_;
};

WebView::WebView(ow::rhi::Device& device, std::uint32_t width, std::uint32_t height)
    : impl_(std::make_unique<Impl>()) {
    impl_->device_ = &device;
    impl_->state_ = std::make_shared<ViewState>();
    impl_->state_->width_ = std::clamp(width, 1U, 4096U);
    impl_->state_->height_ = std::clamp(height, 1U, 4096U);

    std::vector<std::byte> empty(
        static_cast<std::size_t>(impl_->state_->width_) * impl_->state_->height_ * 4U,
        std::byte{0});
    ow::rhi::TextureDesc desc{};
    desc.size_ = {impl_->state_->width_, impl_->state_->height_};
    desc.format_ = ow::rhi::TextureFormat::Rgba8Srgb;
    desc.pixels_ = empty;
    desc.generateMipmaps_ = false;
    desc.address_u_ = ow::rhi::SamplerAddressMode::ClampToEdge;
    desc.address_v_ = ow::rhi::SamplerAddressMode::ClampToEdge;
    desc.anisotropy_ = 1.0f;
    impl_->texture_ =
        std::make_shared<ow::gfx::Texture>(device.createTexture(desc));
    runtime().add(impl_->state_);
}

WebView::~WebView() {
    if (impl_ && impl_->state_) {
        runtime().remove(impl_->state_->id_);
    }
}

bool WebView::available() const noexcept {
    std::lock_guard<std::mutex> lock(runtime().mutex_);
    return runtime().initialized_ && !runtime().init_failed_;
}

bool WebView::loadUrl(std::string_view url) {
    std::lock_guard<std::mutex> lock(runtime().mutex_);
    if (!runtime().initialized_ || impl_->state_->removed_) {
        return false;
    }
    impl_->state_->pending_url_ = std::string(url);
    impl_->state_->pending_html_.clear();
    return true;
}

bool WebView::loadHtml(std::string html, std::string_view base_uri) {
    std::lock_guard<std::mutex> lock(runtime().mutex_);
    if (!runtime().initialized_ || impl_->state_->removed_) {
        return false;
    }
    impl_->state_->pending_html_ = std::move(html);
    impl_->state_->pending_base_uri_ = std::string(base_uri);
    impl_->state_->pending_url_.clear();
    return true;
}

void WebView::update() {
    std::vector<std::byte> pixels;
    {
        std::lock_guard<std::mutex> lock(runtime().mutex_);
        if (!impl_->state_->dirty_) {
            return;
        }
        pixels.swap(impl_->state_->pixels_);
        impl_->state_->dirty_ = false;
    }
    impl_->device_->updateTexture(impl_->texture_->rhiTexture(), pixels);
}

void WebView::click(float x, float y) {
    const std::string script = "document.elementFromPoint(" + std::to_string(x) + "," +
                               std::to_string(y) + ")?.click()";
    std::lock_guard<std::mutex> lock(runtime().mutex_);
    impl_->state_->pending_scripts_.push_back(script);
}

void WebView::sendKey(std::string_view key, std::string_view code, bool pressed) {
    const auto valid = [](std::string_view text) {
        if (text.empty() || text.size() > 32) {
            return false;
        }
        for (char c : text) {
            const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '+' ||
                            c == ' ';
            if (!ok) {
                return false;
            }
        }
        return true;
    };
    if (!valid(key) || !valid(code)) {
        std::lock_guard<std::mutex> lock(runtime().mutex_);
        impl_->state_->error_ = "sendKey：key/code 只允许 ASCII 标识符";
        return;
    }
    const std::string script =
        std::string("document.dispatchEvent(new KeyboardEvent('") +
        (pressed ? "keydown" : "keyup") + "', {key: '" + std::string(key) +
        "', code: '" + std::string(code) +
        "', bubbles: true, cancelable: true}))";
    std::lock_guard<std::mutex> lock(runtime().mutex_);
    impl_->state_->pending_scripts_.push_back(script);
}

void WebView::scroll(float delta_x, float delta_y) {
    if (!std::isfinite(delta_x) || !std::isfinite(delta_y) ||
        std::abs(delta_x) > 1.0e6f || std::abs(delta_y) > 1.0e6f) {
        std::lock_guard<std::mutex> lock(runtime().mutex_);
        impl_->state_->error_ = "scroll：增量必须是有限值且在 ±1e6 内";
        return;
    }
    const std::string script =
        "(() => { const dx = " + std::to_string(delta_x) + ", dy = " +
        std::to_string(delta_y) +
        "; window.dispatchEvent(new WheelEvent('wheel', {deltaX: dx, deltaY: dy,"
        "bubbles: true, cancelable: true}));"
        "window.scrollBy(dx, dy); })()";
    std::lock_guard<std::mutex> lock(runtime().mutex_);
    impl_->state_->pending_scripts_.push_back(script);
}

void WebView::drag(float from_x, float from_y, float to_x, float to_y, int steps) {
    const auto finite = [](float value) {
        return std::isfinite(value) && std::abs(value) <= 1.0e6f;
    };
    if (!finite(from_x) || !finite(from_y) || !finite(to_x) || !finite(to_y) ||
        steps < 1 || steps > 64) {
        std::lock_guard<std::mutex> lock(runtime().mutex_);
        impl_->state_->error_ = "drag：坐标必须是有限值，steps 必须在 1..64";
        return;
    }
    const std::string script =
        "(() => { const x0 = " + std::to_string(from_x) + ", y0 = " +
        std::to_string(from_y) + ", x1 = " + std::to_string(to_x) +
        ", y1 = " + std::to_string(to_y) + ", steps = " + std::to_string(steps) +
        "; const target = document.elementFromPoint(x0, y0) || document.body;"
        "const init = (x, y, buttons) => ({clientX: x, clientY: y, bubbles: true,"
        "cancelable: true, buttons: buttons, button: 0});"
        "target.dispatchEvent(new PointerEvent('pointerdown', init(x0, y0, 1)));"
        "target.dispatchEvent(new MouseEvent('mousedown', init(x0, y0, 1)));"
        "for (let i = 1; i <= steps; ++i) { const t = i / steps;"
        "const x = x0 + (x1 - x0) * t, y = y0 + (y1 - y0) * t;"
        "const element = document.elementFromPoint(x, y) || target;"
        "element.dispatchEvent(new PointerEvent('pointermove', init(x, y, 1)));"
        "element.dispatchEvent(new MouseEvent('mousemove', init(x, y, 1))); }"
        "target.dispatchEvent(new PointerEvent('pointerup', init(x1, y1, 0)));"
        "target.dispatchEvent(new MouseEvent('mouseup', init(x1, y1, 0))); })()";
    std::lock_guard<std::mutex> lock(runtime().mutex_);
    impl_->state_->pending_scripts_.push_back(script);
}

namespace {
std::string escapeJsString(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (std::size_t i = 0; i < text.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        switch (c) {
            case '\\':
                out += "\\\\";
                break;
            case '\'':
                out += "\\'";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                // U+2028/U+2029 在 JS 字符串字面量中不安全
                if (c == 0xE2 && i + 2 < text.size() &&
                    static_cast<unsigned char>(text[i + 1]) == 0x80) {
                    const unsigned char tail = static_cast<unsigned char>(text[i + 2]);
                    if (tail == 0xA8 || tail == 0xA9) {
                        out += tail == 0xA8 ? "\\u2028" : "\\u2029";
                        i += 2;
                        break;
                    }
                }
                if (c < 0x20) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x", c);
                    out += buffer;
                } else {
                    out += static_cast<char>(c);
                }
                break;
        }
    }
    return out;
}
} // namespace

void WebView::imeCompose(std::string_view text, bool commit) {
    if (text.size() > 256U) {
        std::lock_guard<std::mutex> lock(runtime().mutex_);
        impl_->state_->error_ = "imeCompose：文本超过 256 字节";
        return;
    }
    const std::string escaped = escapeJsString(text);
    const std::string script =
        "(() => { const target = document.activeElement || document.body;"
        "if (!window.__owImeActive) {"
        "target.dispatchEvent(new CompositionEvent('compositionstart',"
        "{data: '', bubbles: true, cancelable: true}));"
        "window.__owImeActive = true; }"
        "target.dispatchEvent(new CompositionEvent('compositionupdate',"
        "{data: '" + escaped + "', bubbles: true, cancelable: true}));" +
        (commit ? "target.dispatchEvent(new CompositionEvent('compositionend',"
                  "{data: '" + escaped + "', bubbles: true, cancelable: true}));"
                  "window.__owImeActive = false;"
                : std::string()) +
        " })()";
    std::lock_guard<std::mutex> lock(runtime().mutex_);
    impl_->state_->pending_scripts_.push_back(script);
}

void WebView::setRefreshInterval(std::uint32_t milliseconds) {
    std::lock_guard<std::mutex> lock(runtime().mutex_);
    impl_->state_->refresh_ms_ = std::clamp(milliseconds, 16U, 5000U);
}

std::shared_ptr<ow::gfx::Texture> WebView::texture() const noexcept {
    return impl_->texture_;
}

bool WebView::ready() const noexcept {
    std::lock_guard<std::mutex> lock(runtime().mutex_);
    return impl_->state_->ready_;
}

std::uint64_t WebView::frameCount() const noexcept {
    std::lock_guard<std::mutex> lock(runtime().mutex_);
    return impl_->state_->frames_;
}

std::string WebView::lastError() const {
    std::lock_guard<std::mutex> lock(runtime().mutex_);
    return impl_->state_->error_;
}

ow::rhi::Extent2D WebView::size() const noexcept {
    return {impl_->state_->width_, impl_->state_->height_};
}

} // namespace webview
