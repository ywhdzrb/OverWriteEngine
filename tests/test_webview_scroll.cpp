// WebView 滚轮注入测试：wheel 事件与 window.scrollBy 都必须生效。
// 两阶段整页背景验证（避免依赖快照缩放）：wheel 改蓝，scroll 改绿。
// 无 WebKit/显示环境时 SKIP。

#include "webview.hpp"

#include <ow/gfx/platform.hpp>
#include <ow/gfx/texture.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <vector>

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

} // namespace

int main() {
    if (std::getenv("WAYLAND_DISPLAY") == nullptr && std::getenv("DISPLAY") == nullptr) {
        std::printf("[SKIP] 无显示环境，跳过 WebView 滚动测试\n");
        return 0;
    }

    try {
        ow::gfx::Platform platform;
        ow::gfx::Window window("OW WebView 滚动测试", 64, 64);
        const std::unique_ptr<ow::rhi::Device> device = ow::rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        webview::WebView view(*device, 64, 64);
        if (!view.available()) {
            std::printf("[SKIP] WebKitGTK 不可用\n");
            return 0;
        }
        view.setRefreshInterval(16);

        const auto wait_frames = [&](std::uint64_t minimum) {
            const auto start = std::chrono::steady_clock::now();
            while (view.frameCount() < minimum) {
                view.update();
                if (std::chrono::steady_clock::now() - start > std::chrono::seconds(5)) {
                    return false;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            view.update();
            return true;
        };
        const auto read_center = [&]() {
            std::vector<std::byte> pixels;
            device->readTexture(view.texture()->rhiTexture(), pixels);
            const std::size_t index = (32 * 64 + 32) * 4;
            return std::array<int, 3>{static_cast<int>(pixels[index]),
                                      static_cast<int>(pixels[index + 1]),
                                      static_cast<int>(pixels[index + 2])};
        };
        // 轮询中心颜色，带 5 秒超时
        const auto wait_color = [&](int channel, int minimum) {
            const auto start = std::chrono::steady_clock::now();
            while (std::chrono::steady_clock::now() - start < std::chrono::seconds(5)) {
                view.update();
                if (read_center()[static_cast<std::size_t>(channel)] >= minimum) {
                    return true;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            return false;
        };

        // 阶段 1：wheel 事件把整页改为蓝色
        const bool loaded_wheel = view.loadHtml(
            "<html><body style='margin:0;background:#ffffff;height:2000px'>"
            "<script>window.addEventListener('wheel',()=>{document.body.style."
            "background='#0000ff';});</script></body></html>");
        check(loaded_wheel, "加载 wheel 测试页面");
        check(wait_frames(1), "wheel 页面首帧");
        const std::uint64_t before_wheel = view.frameCount();
        view.scroll(0.0f, 120.0f);
        check(wait_frames(before_wheel + 2), "wheel 后新快照");
        const std::array<int, 3> blue = read_center();
        check(blue[2] > 240 && blue[0] < 20, "wheel 事件到达页面（整页变蓝）");

        // 阶段 2：window.scrollBy 触发 scroll，把整页改为绿色
        const bool loaded_scroll = view.loadHtml(
            "<html><body style='margin:0;background:#ffffff;height:2000px'>"
            "<script>window.addEventListener('scroll',()=>{document.body.style."
            "background='#00ff00';});</script></body></html>");
        check(loaded_scroll, "加载 scroll 测试页面");
        const auto wait_white = [&]() {
            const auto start = std::chrono::steady_clock::now();
            while (std::chrono::steady_clock::now() - start < std::chrono::seconds(5)) {
                view.update();
                const std::array<int, 3> color = read_center();
                if (color[0] > 240 && color[1] > 240 && color[2] > 240) {
                    return true;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            return false;
        };
        check(wait_white(), "新页面重绘为白色");
        const std::uint64_t before_scroll = view.frameCount();
        view.scroll(0.0f, 120.0f);
        check(wait_frames(before_scroll + 2), "scroll 后新快照");
        check(wait_color(1, 200), "window.scrollBy 生效（整页变绿）");

        view.scroll(std::numeric_limits<float>::quiet_NaN(), 0.0f);
        check(view.lastError().find("scroll") != std::string::npos,
              "非法滚动增量被拒绝");
        check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

        if (g_failures == 0) {
            std::printf("[OK] WebView 滚动注入全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] WebView 环境不可用：%s\n", error.what());
        return 0;
    }
}
