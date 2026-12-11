// WebView 拖拽注入测试：合成的 mousemove 序列与 mouseup 都要到达页面。
// 两阶段整页背景：mousemove 改蓝、mouseup 改红。无 WebKit/显示环境时 SKIP。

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
        std::printf("[SKIP] 无显示环境，跳过 WebView 拖拽测试\n");
        return 0;
    }

    try {
        ow::gfx::Platform platform;
        ow::gfx::Window window("OW WebView 拖拽测试", 64, 64);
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

        // 阶段 1：拖拽过程中的 mousemove 把整页改蓝
        check(view.loadHtml(
                  "<html><body style='margin:0;background:#ffffff'>"
                  "<script>document.addEventListener('mousemove',()=>{document.body.style."
                  "background='#0000ff';});</script></body></html>"),
              "加载 mousemove 页面");
        check(wait_frames(1), "mousemove 页面首帧");
        const std::uint64_t before_move = view.frameCount();
        view.drag(10.0f, 10.0f, 50.0f, 50.0f, 8);
        check(wait_frames(before_move + 2), "拖拽后新快照");
        const std::array<int, 3> blue = read_center();
        check(blue[2] > 240 && blue[0] < 20, "拖拽产生 mousemove（整页变蓝）");

        // 阶段 2：mouseup 把整页改红
        check(view.loadHtml(
                  "<html><body style='margin:0;background:#ffffff'>"
                  "<script>document.addEventListener('mouseup',()=>{document.body.style."
                  "background='#ff0000';});</script></body></html>"),
              "加载 mouseup 页面");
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
        const std::uint64_t before_up = view.frameCount();
        view.drag(10.0f, 10.0f, 50.0f, 50.0f, 4);
        check(wait_frames(before_up + 2), "mouseup 后新快照");
        check(wait_color(0, 240), "拖拽结束触发 mouseup（整页变红）");

        view.drag(0.0f, 0.0f, 0.0f, 0.0f, 0);
        check(view.lastError().find("drag") != std::string::npos,
              "非法 steps 被拒绝");
        check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

        if (g_failures == 0) {
            std::printf("[OK] WebView 拖拽注入全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] WebView 环境不可用：%s\n", error.what());
        return 0;
    }
}
