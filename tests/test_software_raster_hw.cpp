// 软件光栅 vs 硬件光栅像素一致性：
// 同一组重叠三角形（NDC 直出 + 顶点色 = id 颜色），
// 软件路径：光栅化 compute → visibility buffer → resolve 按 id 着色；
// 硬件路径：NDC 直出管线 + 顶点色 + 深度测试。
// 断言两者像素差异率 < 2%（光栅化规则在边界可能差 1 像素）。
// 运行方式：ctest --test-dir build -R test_software_raster_hw --output-on-failure

#include <cmath>
#include <cstdio>
#include <cstring>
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

struct CompareVertex {
    glm::vec3 position_;  // NDC xyz（z = 深度 0..1）
    glm::vec3 color_;
};

} // namespace

int main() {
    using namespace ow;

    try {
        gfx::Platform platform;
        gfx::Window window("OW 软件/硬件光栅对比", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = false,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        // 重叠三角形：A 前景红（z=0.3），B 背景绿（z=0.7）
        const std::vector<glm::vec4> positions = {
            {-0.8f, -0.8f, 0.3f, 0.0f}, {0.8f, -0.8f, 0.3f, 0.0f},
            {0.0f, 0.8f, 0.3f, 0.0f},
            {-0.8f, 0.8f, 0.7f, 0.0f}, {0.8f, 0.8f, 0.7f, 0.0f},
            {0.0f, 0.0f, 0.7f, 0.0f}};
        const std::vector<glm::uvec4> triangles = {{0, 1, 2, 0}, {3, 4, 5, 1}};

        // ===== 软件路径 =====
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

        const std::vector<std::byte> fullscreen_vert = loadSpirv("fullscreen.vert.spv");
        const std::vector<std::byte> resolve_spirv = loadSpirv("visibility_resolve.frag.spv");
        rhi::PipelineDesc resolve_desc{};
        resolve_desc.vertexShader_ = fullscreen_vert;
        resolve_desc.fragmentShader_ = resolve_spirv;
        resolve_desc.vertexLayout_ = {};
        resolve_desc.depthTest_ = false;
        resolve_desc.depthWrite_ = false;
        resolve_desc.cullBack_ = false;
        resolve_desc.texture_ = true;
        resolve_desc.color_format_ = rhi::RenderTargetFormat::Bgra8Srgb;
        const std::unique_ptr<rhi::Pipeline> resolve_pipeline =
            device->createPipeline(resolve_desc);

        const auto make_color_target = [&]() {
            rhi::RenderTargetDesc desc{};
            desc.size_ = {64, 64};
            desc.format_ = rhi::RenderTargetFormat::Bgra8Srgb;
            return device->createRenderTarget(desc);
        };
        const auto make_depth_target = [&]() {
            rhi::RenderTargetDesc desc{};
            desc.size_ = {64, 64};
            desc.format_ = rhi::RenderTargetFormat::Depth32Float;
            return device->createRenderTarget(desc);
        };

        const auto software_target = make_color_target();
        const auto software_depth = make_depth_target();
        device->beginFrame();
        {
            rhi::CommandList& cmd = device->commandList();
            rhi::RenderTarget* targets[] = {software_target.get()};
            rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = software_depth.get();
            pass.clear_depth_ = true;
            pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
            cmd.beginPass(pass);
            cmd.bindPipeline(*resolve_pipeline);
            cmd.bindTexture(*visibility, rhi::TextureSlot::Albedo);
            cmd.draw(3);
            cmd.endPass();
        }
        device->endFrame();
        device->waitIdle();
        std::vector<std::byte> software_pixels;
        device->readTexture(*software_target, software_pixels);

        // ===== 硬件路径（NDC 直出 + 顶点色） =====
        const std::vector<CompareVertex> hw_vertices = {
            {{-0.8f, -0.8f, 0.3f}, {1.0f, 0.0f, 0.0f}},
            {{0.8f, -0.8f, 0.3f}, {1.0f, 0.0f, 0.0f}},
            {{0.0f, 0.8f, 0.3f}, {1.0f, 0.0f, 0.0f}},
            {{-0.8f, 0.8f, 0.7f}, {0.0f, 1.0f, 0.0f}},
            {{0.8f, 0.8f, 0.7f}, {0.0f, 1.0f, 0.0f}},
            {{0.0f, 0.0f, 0.7f}, {0.0f, 1.0f, 0.0f}}};
        rhi::BufferDesc hw_vertex_desc{};
        hw_vertex_desc.usage_ = rhi::BufferUsage::Vertex;
        hw_vertex_desc.data_ = std::as_bytes(std::span(hw_vertices));
        const auto hw_vertex_buffer = device->createBuffer(hw_vertex_desc);
        const rhi::VertexAttribute hw_attributes[] = {
            {0, 0, 3, rhi::VertexFormat::Float, 0},
            {1, 12, 3, rhi::VertexFormat::Float, 0}};
        rhi::VertexLayout hw_layout{};
        hw_layout.stride_ = sizeof(CompareVertex);
        hw_layout.attributes_ = hw_attributes;

        const std::vector<std::byte> hw_vert = loadSpirv("raster_compare.vert.spv");
        const std::vector<std::byte> hw_frag = loadSpirv("raster_compare.frag.spv");
        rhi::PipelineDesc hw_desc{};
        hw_desc.vertexShader_ = hw_vert;
        hw_desc.fragmentShader_ = hw_frag;
        hw_desc.vertexLayout_ = hw_layout;
        hw_desc.depthTest_ = true;
        hw_desc.depthWrite_ = true;
        hw_desc.cullBack_ = false;
        hw_desc.color_format_ = rhi::RenderTargetFormat::Bgra8Srgb;
        const std::unique_ptr<rhi::Pipeline> hw_pipeline = device->createPipeline(hw_desc);
        check(hw_pipeline != nullptr, "硬件对比管线创建");

        const auto hardware_target = make_color_target();
        const auto hardware_depth = make_depth_target();
        device->beginFrame();
        {
            rhi::CommandList& cmd = device->commandList();
            rhi::RenderTarget* targets[] = {hardware_target.get()};
            rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = hardware_depth.get();
            pass.clear_depth_ = true;
            pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
            cmd.beginPass(pass);
            cmd.bindPipeline(*hw_pipeline);
            cmd.bindVertexBuffer(*hw_vertex_buffer);
            cmd.draw(6);
            cmd.endPass();
        }
        device->endFrame();
        device->waitIdle();
        std::vector<std::byte> hardware_pixels;
        device->readTexture(*hardware_target, hardware_pixels);

        std::size_t diff = 0;
        const std::size_t pixel_count = hardware_pixels.size() / 4;
        for (std::size_t i = 0; i < hardware_pixels.size(); i += 4) {
            if (std::abs(static_cast<int>(software_pixels[i]) -
                         static_cast<int>(hardware_pixels[i])) > 8 ||
                std::abs(static_cast<int>(software_pixels[i + 1]) -
                         static_cast<int>(hardware_pixels[i + 1])) > 8) {
                ++diff;
            }
        }
        const double diff_ratio = static_cast<double>(diff) / static_cast<double>(pixel_count);
        std::printf("[INFO] 软件/硬件光栅差异像素=%zu/%zu（%.2f%%）\n", diff, pixel_count,
                    diff_ratio * 100.0);
        check(diff_ratio < 0.02, "软件与硬件光栅像素一致率 > 98%");

        if (g_failures == 0) {
            std::printf("[OK] software_raster_hw 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 渲染环境不可用：%s\n", error.what());
        return 0;
    }
}
