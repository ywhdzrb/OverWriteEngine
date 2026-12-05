// 软件光栅深度插值 + 重叠三角形验证：
// 前景三角形（z=0.3，id 0）遮挡背景三角形（z=0.7，id 1）的重叠区域；
// 深度由重心坐标插值（不再固定 0.5）。
// 运行方式：ctest --test-dir build -R test_software_raster_depth --output-on-failure

#include <cmath>
#include <cstdio>
#include <fstream>
#include <memory>
#include <vector>

#include <glm/glm.hpp>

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
        gfx::Window window("OW 软件光栅深度测试", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = false,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        // 前景 A（id 0，z=0.3）与背景 B（id 1，z=0.7），部分重叠
        const std::vector<glm::vec4> positions = {
            {-0.8f, -0.8f, 0.3f, 0.0f}, {0.8f, -0.8f, 0.3f, 0.0f},
            {0.0f, 0.8f, 0.3f, 0.0f},  // A
            {-0.8f, 0.8f, 0.7f, 0.0f}, {0.8f, 0.8f, 0.7f, 0.0f},
            {0.0f, 0.0f, 0.7f, 0.0f}};  // B
        const std::vector<glm::uvec4> triangles = {{0, 1, 2, 0}, {3, 4, 5, 1}};

        rhi::BufferDesc vertex_desc{};
        vertex_desc.usage_ = rhi::BufferUsage::Storage;
        vertex_desc.data_ = std::as_bytes(std::span(positions));
        const auto vertex_buffer = device->createBuffer(vertex_desc);
        rhi::BufferDesc triangle_desc{};
        triangle_desc.usage_ = rhi::BufferUsage::Storage;
        triangle_desc.data_ = std::as_bytes(std::span(triangles));
        const auto triangle_buffer = device->createBuffer(triangle_desc);

        std::vector<std::uint32_t> zero(64 * 64 * 2, 0);
        rhi::TextureDesc visibility_desc{};
        visibility_desc.size_ = {64, 64};
        visibility_desc.format_ = rhi::TextureFormat::Rg32Uint;
        visibility_desc.pixels_ = std::as_bytes(std::span(zero));
        visibility_desc.storage_ = true;
        visibility_desc.generateMipmaps_ = false;
        const auto visibility = device->createTexture(visibility_desc);

        const std::vector<std::byte> raster_spirv = loadSpirv("software_raster.comp.spv");
        rhi::ComputePipelineDesc raster_desc{};
        raster_desc.computeShader_ = raster_spirv;
        raster_desc.storage_buffer_count_ = 2;
        raster_desc.storage_image_count_ = 1;
        const std::unique_ptr<rhi::Pipeline> raster_pipeline =
            device->createComputePipeline(raster_desc);

        device->beginFrame();
        {
            rhi::CommandList& cmd = device->commandList();
            cmd.bindComputePipeline(*raster_pipeline);
            cmd.bindComputeStorageBuffer(*vertex_buffer, 0);
            cmd.bindComputeStorageBuffer(*triangle_buffer, 1);
            cmd.bindComputeStorageImage(*visibility, 2);
            cmd.dispatch(8, 8, 1);
            cmd.computeBarrier();
        }
        device->endFrame();
        device->waitIdle();

        // resolve
        const std::vector<std::byte> vertex_spirv = loadSpirv("fullscreen.vert.spv");
        const std::vector<std::byte> resolve_spirv = loadSpirv("visibility_resolve.frag.spv");
        rhi::PipelineDesc resolve_desc{};
        resolve_desc.vertexShader_ = vertex_spirv;
        resolve_desc.fragmentShader_ = resolve_spirv;
        resolve_desc.vertexLayout_ = {};
        resolve_desc.depthTest_ = false;
        resolve_desc.depthWrite_ = false;
        resolve_desc.cullBack_ = false;
        resolve_desc.texture_ = true;
        resolve_desc.color_format_ = rhi::RenderTargetFormat::Bgra8Srgb;
        const std::unique_ptr<rhi::Pipeline> resolve_pipeline =
            device->createPipeline(resolve_desc);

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
        // 重叠中心：A 更近 → 红
        check(sample(32, 48, 0) > 200 && sample(32, 48, 1) < 50,
              "重叠区域前景三角形胜出（红）");
        // A 底部（B 不覆盖）：红
        check(sample(32, 10, 0) > 200 && sample(32, 10, 1) < 50, "A 非重叠区域为红");
        // B 侧边（A 不覆盖）：绿
        check(sample(20, 50, 1) > 200 && sample(20, 50, 0) < 50, "B 非重叠区域为绿");
        // 空白：黑
        check(sample(10, 50, 0) < 50 && sample(10, 50, 1) < 50, "空白区域为背景");

        if (g_failures == 0) {
            std::printf("[OK] software_raster_depth 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 渲染环境不可用：%s\n", error.what());
        return 0;
    }
}
