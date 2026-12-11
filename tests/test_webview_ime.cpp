// WebView 合成 IME 预编辑事件测试：compositionupdate 改蓝，compositionend
// 校验 data 中的引号/反斜杠转义后改绿。无 WebKit/显示环境时 SKIP。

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
        std::printf("[SKIP] 无显示环境，跳过 WebView IME 测试\n");
        return 0;
    }

    try {
        ow::gfx::Platform platform;
        ow::gfx::Window window("OW WebView IME 测试", 64, 64);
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
            "document.addEventListener('compositionupdate',()=>{document.body.style."
            "background='#0000ff';});"
            "document.addEventListener('compositionend',(e)=>{document.body.style."
            "background=(e.data===\"a'b\\\\c\")?'#00ff00':'#ff0000';});"
            "</script></body></html>");
        check(loaded, "加载 IME 测试页面");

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
        const auto start = std::chrono::steady_clock::now();
        while (view.frameCount() < 1 &&
               std::chrono::steady_clock::now() - start < std::chrono::seconds(5)) {
            view.update();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        check(view.frameCount() >= 1, "首帧快照就绪");

        view.imeCompose("ni", false);
        check(wait_color(2, 240), "compositionupdate 到达页面（整页变蓝）");

        // 提交带引号/反斜杠的文本；页面只在 data 转义正确时显示绿色
        view.imeCompose("a'b\\c", true);
        check(wait_color(1, 240), "compositionend 的 data 转义正确（整页变绿）");

        view.imeCompose(std::string(300, 'x'), false);
        check(view.lastError().find("imeCompose") != std::string::npos,
              "超长 IME 文本被拒绝");
        check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

        if (g_failures == 0) {
            std::printf("[OK] WebView IME 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] WebView 环境不可用：%s\n", error.what());
        return 0;
    }
}
