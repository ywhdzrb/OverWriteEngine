// WebView 插件测试：离屏加载 HTML、快照上传纹理、重新加载与点击注入。

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

#include <ow/gfx/platform.hpp>
#include <ow/gfx/texture.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>

#include "webview.hpp"

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (condition) {
        std::printf("[OK] %s\n", what);
    } else {
        std::printf("[FAIL] %s\n", what);
        ++g_failures;
    }
}

struct Pixel {
    int r_ = 0;
    int g_ = 0;
    int b_ = 0;
};

Pixel centerPixel(const std::vector<std::byte>& pixels, int width, int height) {
    const int x = width / 2;
    const int y = height / 2;
    const std::size_t index = (static_cast<std::size_t>(y) * width + x) * 4U;
    if (index + 3U >= pixels.size()) {
        return {};
    }
    return {std::to_integer<int>(pixels[index]), std::to_integer<int>(pixels[index + 1U]),
            std::to_integer<int>(pixels[index + 2U])};
}

bool waitReady(webview::WebView& view, std::uint64_t minimum_frames, int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        view.update();
        if (view.ready() && view.frameCount() >= minimum_frames) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
}

} // namespace

int main() {
    using namespace ow;

    const bool has_display = std::getenv("WAYLAND_DISPLAY") != nullptr ||
                             std::getenv("DISPLAY") != nullptr;
    gfx::Platform platform;
    gfx::Window window("OW WebView 测试", 64, 64);
    const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = true,
        .sample_count_ = 1,
    });
    if (device == nullptr) {
        std::printf("[SKIP] Vulkan 设备创建失败\n");
        return 0;
    }

    webview::WebView view(*device, 64, 48);
    if (!view.available()) {
        if (!has_display) {
            std::printf("[SKIP] 无显示环境，WebKitGTK 不可用\n");
            return 0;
        }
        std::printf("[FAIL] WebKitGTK 初始化失败：%s\n", view.lastError().c_str());
        return 1;
    }
    check(view.size().width_ == 64 && view.size().height_ == 48, "纹理尺寸与请求一致");
    check(view.texture() != nullptr, "纹理已创建");

    check(view.loadHtml(
              "<html><body style='margin:0;background:#e02020'>"
              "<div style='color:#fff'>OW WEBVIEW</div></body></html>"),
          "加载 HTML 成功");
    const bool first_ready = waitReady(view, 1, 10000);
    check(first_ready, "首帧快照就绪");
    if (!first_ready) {
        std::printf("[INFO] WebView 错误：%s\n", view.lastError().c_str());
        return 1;
    }

    view.update();
    std::vector<std::byte> pixels;
    device->readTexture(view.texture()->rhiTexture(), pixels);
    const Pixel red = centerPixel(pixels, 64, 48);
    std::printf("[INFO] 首帧中心 RGB=%d/%d/%d，帧数=%llu\n", red.r_, red.g_, red.b_,
                static_cast<unsigned long long>(view.frameCount()));
    check(red.r_ > 150 && red.g_ < 100 && red.b_ < 100, "HTML 背景渲染为红色");
    check(view.frameCount() >= 1, "快照计数递增");

    // 重新加载为绿色并点击注入：点击后背景变蓝
    check(view.loadHtml(
              "<html><body style='margin:0;background:#20c020' "
              "onclick=\"document.body.style.background='#2040e0'\">"
              "<div style='width:64px;height:48px'>click</div></body></html>"),
          "重新加载 HTML 成功");
    const bool second_ready = waitReady(view, view.frameCount() + 1, 10000);
    check(second_ready, "重新加载后快照更新");
    view.update();
    device->readTexture(view.texture()->rhiTexture(), pixels);
    const Pixel green = centerPixel(pixels, 64, 48);
    std::printf("[INFO] 重载中心 RGB=%d/%d/%d\n", green.r_, green.g_, green.b_);
    check(green.g_ > 120 && green.r_ < 100, "重新加载后背景为绿色");

    view.click(32.0f, 24.0f);
    const auto click_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    Pixel blue{};
    while (std::chrono::steady_clock::now() < click_deadline) {
        view.update();
        device->readTexture(view.texture()->rhiTexture(), pixels);
        blue = centerPixel(pixels, 64, 48);
        if (blue.b_ > 120 && blue.r_ < 100) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    std::printf("[INFO] 点击后中心 RGB=%d/%d/%d\n", blue.r_, blue.g_, blue.b_);
    check(blue.b_ > 120 && blue.r_ < 100, "点击注入触发页面脚本");
    // 多视图共享 GTK 线程：第二个视图独立加载蓝色页面
    {
        webview::WebView second(*device, 32, 32);
        check(second.available(), "第二个 WebView 可用");
        check(second.loadHtml(
                  "<html><body style='margin:0;background:#2040e0'></body></html>"),
              "第二个视图加载成功");
        const bool second_ready2 = waitReady(second, 1, 10000);
        check(second_ready2, "第二个视图快照就绪");
        if (second_ready2) {
            second.update();
            std::vector<std::byte> second_pixels;
            device->readTexture(second.texture()->rhiTexture(), second_pixels);
            const Pixel blue2 = centerPixel(second_pixels, 32, 32);
            std::printf("[INFO] 第二视图中心 RGB=%d/%d/%d\n", blue2.r_, blue2.g_, blue2.b_);
            check(blue2.b_ > 150 && blue2.r_ < 100, "第二个视图渲染蓝色");
        }
    }
    check(device->validationErrorCount() == 0, "WebView 纹理上传无验证错误");

    if (g_failures == 0) {
        std::printf("[OK] WebView：加载/快照/重载/点击\n");
        return 0;
    }
    return 1;
}
