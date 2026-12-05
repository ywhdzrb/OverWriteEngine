// storage image 链路验证：compute 写 RG32UI → 全屏 resolve pass 采样 → 读回像素。
// 覆盖：TextureFormat::Rg32Uint、TextureDesc.storage_（GENERAL 布局）、
// compute storage image 描述符绑定、usampler2D 采样。
// 运行方式：ctest --test-dir build -R test_storage_image --output-on-failure

#include <cmath>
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
        gfx::Window window("OW storage image 测试", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = false,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        // storage 纹理：64x64 RG32UI，初始零
        std::vector<std::uint32_t> zero(64 * 64 * 2, 0);
        rhi::TextureDesc visibility_desc{};
        visibility_desc.size_ = {64, 64};
        visibility_desc.format_ = rhi::TextureFormat::Rg32Uint;
        visibility_desc.pixels_ = std::as_bytes(std::span(zero));
        visibility_desc.storage_ = true;
        visibility_desc.generateMipmaps_ = false;
        const auto visibility = device->createTexture(visibility_desc);
        // 回归：texturePixelBytes 必须包含 Rg32Uint（缺分支曾导致 staging buffer
        // 只有一半大小 → vkCmdCopyBufferToImage 越界 → DEVICE_LOST）
        check(visibility != nullptr, "storage 纹理创建（Rg32Uint，staging 大小回归）");

        // compute 写 pattern
        const std::vector<std::byte> compute_spirv = loadSpirv("storage_image_test.comp.spv");
        rhi::ComputePipelineDesc compute_desc{};
        compute_desc.computeShader_ = compute_spirv;
        compute_desc.storage_buffer_count_ = 0;
        compute_desc.storage_image_count_ = 1;
        const std::unique_ptr<rhi::Pipeline> compute_pipeline =
            device->createComputePipeline(compute_desc);
        check(compute_pipeline != nullptr, "compute storage image 管线创建");

        device->beginFrame();
        {
            rhi::CommandList& cmd = device->commandList();
            cmd.bindComputePipeline(*compute_pipeline);
            cmd.bindComputeStorageImage(*visibility, 0, 0);
            cmd.dispatch(8, 8, 1);
            cmd.computeBarrier();
        }
        device->endFrame();
        device->waitIdle();

        // resolve pass：全屏三角形采样 visibility
        const std::vector<std::byte> vertex_spirv = loadSpirv("fullscreen.vert.spv");
        const std::vector<std::byte> fragment_spirv =
            loadSpirv("storage_image_resolve.frag.spv");
        rhi::PipelineDesc resolve_desc{};
        resolve_desc.vertexShader_ = vertex_spirv;
        resolve_desc.fragmentShader_ = fragment_spirv;
        resolve_desc.vertexLayout_ = {};
        resolve_desc.depthTest_ = false;
        resolve_desc.depthWrite_ = false;
        resolve_desc.cullBack_ = false;
        resolve_desc.texture_ = true;
        resolve_desc.color_format_ = rhi::RenderTargetFormat::Bgra8Srgb;
        const std::unique_ptr<rhi::Pipeline> resolve_pipeline =
            device->createPipeline(resolve_desc);
        check(resolve_pipeline != nullptr, "resolve 管线创建");

        rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = {64, 64};
        color_desc.format_ = rhi::RenderTargetFormat::Bgra8Srgb;
        const auto color_target = device->createRenderTarget(color_desc);

        device->beginFrame();
        {
            rhi::CommandList& cmd = device->commandList();
            rhi::RenderTarget* targets[] = {color_target.get()};
            rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
            cmd.beginPass(pass);
            cmd.bindPipeline(*resolve_pipeline);
            cmd.bindTexture(*visibility, rhi::TextureSlot::Albedo);
            cmd.draw(3);
            cmd.endPass();
        }
        device->endFrame();
        device->waitIdle();

        std::vector<std::byte> pixels;
        device->readTexture(*color_target, pixels);
        const auto sample = [&](std::uint32_t x, std::uint32_t y, int channel) {
            return static_cast<int>(pixels[(static_cast<std::size_t>(y) * 64 + x) * 4 + channel]);
        };
        // 目标为 sRGB 格式：resolve 输出线性值，读回为 sRGB 编码后的字节
        const auto to_srgb_byte = [](double linear) {
            const double encoded =
                linear <= 0.0031308 ? 12.92 * linear : 1.055 * std::pow(linear, 1.0 / 2.4) - 0.055;
            return static_cast<int>(std::lround(encoded * 255.0));
        };
        const int expected_r = to_srgb_byte(40.0 / 255.0);
        const int expected_g = to_srgb_byte(80.0 / 255.0);
        std::printf("[INFO] pixel(10,20)=(%d,%d,%d) 期望 R=%d G=%d\n", sample(10, 20, 0),
                    sample(10, 20, 1), sample(10, 20, 2), expected_r, expected_g);
        check(std::abs(sample(10, 20, 0) - expected_r) <= 3, "storage image R 通道读回（x*4）");
        check(std::abs(sample(10, 20, 1) - expected_g) <= 3, "storage image G 通道读回（y*4）");
        check(std::abs(sample(30, 40, 0) - to_srgb_byte(120.0 / 255.0)) <= 3 &&
                  std::abs(sample(30, 40, 1) - to_srgb_byte(160.0 / 255.0)) <= 3,
              "另一像素 pattern 正确");

        if (g_failures == 0) {
            std::printf("[OK] storage_image 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 渲染环境不可用：%s\n", error.what());
        return 0;
    }
}
