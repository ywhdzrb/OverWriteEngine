// WebView 键盘注入测试：keydown 改背景为红、keyup 改绿，像素回读验证。
// 需要 WebKitGTK 与显示环境；缺失时 SKIP。

#include "webview.hpp"

#include <ow/gfx/platform.hpp>
#include <ow/gfx/texture.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>

#include <chrono>
#include <cstddef>
#include <cstdio>
#include <array>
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
        std::printf("[SKIP] 无显示环境，跳过 WebView 测试\n");
        return 0;
    }

    try {
        ow::gfx::Platform platform;
        ow::gfx::Window window("OW WebView 键盘测试", 64, 64);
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
        const bool loaded = view.loadHtml(
            "<html><body style='margin:0;background:#ffffff'><script>"
            "document.addEventListener('keydown',()=>{document.body.style.background='#ff0000';});"
            "document.addEventListener('keyup',()=>{document.body.style.background='#00ff00';});"
            "</script></body></html>");
        check(loaded, "加载测试页面");

        // 条件等待快照：最多 5 秒，每 10ms 轮询一次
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

        check(wait_frames(1), "首帧快照就绪");
        const auto read_center = [&]() {
            std::vector<std::byte> pixels;
            device->readTexture(view.texture()->rhiTexture(), pixels);
            const std::size_t index = (32 * 64 + 32) * 4;
            return std::array<int, 3>{static_cast<int>(pixels[index]),
                                      static_cast<int>(pixels[index + 1]),
                                      static_cast<int>(pixels[index + 2])};
        };
        const auto white = read_center();
        check(white[0] > 240 && white[1] > 240 && white[2] > 240, "初始背景为白色");

        const std::uint64_t before = view.frameCount();
        view.sendKey("a", "KeyA", true);
        check(wait_frames(before + 2), "keydown 后新快照");
        const auto red = read_center();
        check(red[0] > 240 && red[1] < 20 && red[2] < 20, "keydown 将背景改为红色");

        view.sendKey("a", "KeyA", false);
        check(wait_frames(view.frameCount() + 1), "keyup 后新快照");
        const auto green = read_center();
        check(green[1] > 240 && green[0] < 20 && green[2] < 20, "keyup 将背景改为绿色");

        view.sendKey("bad'quote", "KeyB", true);
        check(view.lastError().find("sendKey") != std::string::npos, "非法 key 被拒绝");

        check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");
        if (g_failures == 0) {
            std::printf("[OK] WebView 键盘注入全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] WebView 环境不可用：%s\n", error.what());
        return 0;
    }
}
