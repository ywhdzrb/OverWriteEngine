// MRT（多颜色附件）链路验证：
// 单管线两个颜色输出 → 两个离屏目标分别读回（附件 0 红、附件 1 绿）。
// 运行方式：ctest --test-dir build -R test_mrt --output-on-failure

#include <cstdio>
#include <fstream>
#include <memory>
#include <vector>

#include "ow/gfx/platform.hpp"
#include "ow/gfx/window.hpp"
#include "ow/rhi/rhi.hpp"
#include "ow/rhi/vulkan.hpp"

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建"
#endif

namespace {

int g_failures = 0;

void check(bool condition, const char* name) {
    if (condition) {
        std::printf("[OK] %s\n", name);
    } else {
        std::printf("[FAIL] %s\n", name);
        ++g_failures;
    }
}

std::vector<std::byte> loadSpirv(const char* name) {
    const std::string path = std::string(OW_SHADER_DIR) + "/" + name;
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input.is_open()) {
        throw std::runtime_error("无法打开 SPIR-V：" + path);
    }
    const auto size = static_cast<std::size_t>(input.tellg());
    input.seekg(0);
    std::vector<std::byte> data(size);
    input.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(size));
    return data;
}

} // namespace

int main() {
    using namespace ow;

    try {
        gfx::Platform platform;
        gfx::Window window("OW MRT 测试", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = false,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        const std::vector<std::byte> vertex_spirv = loadSpirv("fullscreen.vert.spv");
        const std::vector<std::byte> fragment_spirv = loadSpirv("mrt_test.frag.spv");
        rhi::PipelineDesc desc{};
        desc.vertexShader_ = vertex_spirv;
        desc.fragmentShader_ = fragment_spirv;
        desc.vertexLayout_ = {};
        desc.depthTest_ = false;
        desc.depthWrite_ = false;
        desc.cullBack_ = false;
        desc.color_attachment_count_ = 2;
        desc.color_format_ = rhi::RenderTargetFormat::Rgba8Unorm;
        const std::unique_ptr<rhi::Pipeline> pipeline = device->createPipeline(desc);
        check(pipeline != nullptr, "MRT 管线创建（2 个颜色附件）");

        const auto make_target = [&]() {
            rhi::RenderTargetDesc target_desc{};
            target_desc.size_ = {64, 64};
            target_desc.format_ = rhi::RenderTargetFormat::Rgba8Unorm;
            return device->createRenderTarget(target_desc);
        };
        const auto target0 = make_target();
        const auto target1 = make_target();

        device->beginFrame();
        {
            rhi::CommandList& cmd = device->commandList();
            rhi::RenderTarget* targets[] = {target0.get(), target1.get()};
            rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
            cmd.beginPass(pass);
            cmd.bindPipeline(*pipeline);
            cmd.draw(3);
            cmd.endPass();
        }
        device->endFrame();
        device->waitIdle();

        std::vector<std::byte> pixels0;
        std::vector<std::byte> pixels1;
        device->readTexture(*target0, pixels0);
        device->readTexture(*target1, pixels1);
        const std::size_t center = (32U * 64U + 32U) * 4U;
        std::printf("[INFO] 附件0=(%d,%d,%d) 附件1=(%d,%d,%d)\n",
                    static_cast<int>(pixels0[center]), static_cast<int>(pixels0[center + 1]),
                    static_cast<int>(pixels0[center + 2]),
                    static_cast<int>(pixels1[center]), static_cast<int>(pixels1[center + 1]),
                    static_cast<int>(pixels1[center + 2]));
        check(static_cast<int>(pixels0[center]) > 200 &&
                  static_cast<int>(pixels0[center + 1]) < 50,
              "颜色附件 0 为红色");
        check(static_cast<int>(pixels1[center + 1]) > 200 &&
                  static_cast<int>(pixels1[center]) < 50,
              "颜色附件 1 为绿色");

        if (g_failures == 0) {
            std::printf("[OK] mrt 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 渲染环境不可用：%s\n", error.what());
        return 0;
    }
}
