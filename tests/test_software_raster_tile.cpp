// 微三角形 tile 批处理验证：
// 64 个小三角形（8×8 网格）→ tile 光栅（workgroup 预收集 tile 相交三角形）
// 与暴力逐像素全量遍历的 resolve 像素完全一致；帧时断言 tile 不慢于暴力。
// 运行方式：ctest --test-dir build -R test_software_raster_tile --output-on-failure

#include <algorithm>
#include <chrono>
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

} // namespace

int main() {
    using namespace ow;

    try {
        gfx::Platform platform;
        gfx::Window window("OW tile 光栅测试", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = false,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        // 8×8 tile，每个 tile 内 64 个小三角形（共 4096，深度/位置抖动）。
        // 工作量放大到 4096 让 GPU 时间压过 CPU 提交抖动，性能断言对系统负载不敏感。
        constexpr int kGrid = 8;
        constexpr int kPerTile = 64;
        std::vector<glm::vec4> positions;
        positions.reserve(kGrid * kGrid * kPerTile * 3);
        std::vector<std::uint32_t> indices;
        indices.reserve(kGrid * kGrid * kPerTile * 3);
        std::vector<glm::uvec4> triangles;
        triangles.reserve(kGrid * kGrid * kPerTile);
        std::uint32_t seed = 0x12345678U;
        const auto next_random = [&seed]() {
            seed = seed * 1664525U + 1013904223U;
            return static_cast<float>(seed >> 8) / 16777216.0f;
        };
        for (int z = 0; z < kGrid; ++z) {
            for (int x = 0; x < kGrid; ++x) {
                const float tile_cx = (static_cast<float>(x) + 0.5f) / kGrid * 2.0f - 1.0f;
                const float tile_cy = (static_cast<float>(z) + 0.5f) / kGrid * 2.0f - 1.0f;
                const float tile_half = 1.0f / kGrid;
                for (int t = 0; t < kPerTile; ++t) {
                    const float cx = tile_cx + (next_random() - 0.5f) * tile_half * 0.8f;
                    const float cy = tile_cy + (next_random() - 0.5f) * tile_half * 0.8f;
                    const float half = 0.02f + next_random() * 0.03f;
                    const float depth = 0.1f + next_random() * 0.8f;
                    const std::uint32_t base = static_cast<std::uint32_t>(positions.size());
                    positions.push_back({cx - half, cy - half, depth, 0.0f});
                    positions.push_back({cx + half, cy - half, depth, 0.0f});
                    positions.push_back({cx, cy + half, depth, 0.0f});
                    indices.push_back(base);
                    indices.push_back(base + 1);
                    indices.push_back(base + 2);
                    triangles.push_back({base, base + 1, base + 2, base / 3u});
                }
            }
        }

        const auto make_storage = [&](const void* data, std::size_t bytes) {
            rhi::BufferDesc desc{};
            desc.usage_ = rhi::BufferUsage::Storage;
            desc.data_ = std::span<const std::byte>(static_cast<const std::byte*>(data), bytes);
            return device->createBuffer(desc);
        };
        const auto vertex_buffer =
            make_storage(positions.data(), positions.size() * sizeof(glm::vec4));
        const auto index_buffer =
            make_storage(indices.data(), indices.size() * sizeof(std::uint32_t));
        const auto triangle_buffer =
            make_storage(triangles.data(), triangles.size() * sizeof(glm::uvec4));
        // 单 cluster 包含全部三角形
        std::vector<std::uint32_t> commands = {static_cast<std::uint32_t>(indices.size()), 1u, 0u,
                                               0u, 0u};
        const auto command_buffer =
            make_storage(commands.data(), commands.size() * sizeof(std::uint32_t));
        const std::uint32_t visible = 1;
        const auto count_buffer = make_storage(&visible, sizeof(visible));

        const auto make_visibility = [&]() {
            std::vector<std::uint32_t> zero(64 * 64 * 2, 0);
            rhi::TextureDesc desc{};
            desc.size_ = {64, 64};
            desc.format_ = rhi::TextureFormat::Rg32Uint;
            desc.pixels_ = std::as_bytes(std::span(zero));
            desc.storage_ = true;
            desc.generateMipmaps_ = false;
            return device->createTexture(desc);
        };
        const auto tile_visibility = make_visibility();
        const auto brute_visibility = make_visibility();

        const std::vector<std::byte> tile_spirv = loadSpirv("software_raster_tile.comp.spv");
        rhi::ComputePipelineDesc tile_desc{};
        tile_desc.computeShader_ = tile_spirv;
        tile_desc.storage_buffer_count_ = 4;
        tile_desc.storage_image_count_ = 1;
        const std::unique_ptr<rhi::Pipeline> tile_pipeline =
            device->createComputePipeline(tile_desc);

        const std::vector<std::byte> brute_spirv = loadSpirv("software_raster.comp.spv");
        rhi::ComputePipelineDesc brute_desc{};
        brute_desc.computeShader_ = brute_spirv;
        brute_desc.storage_buffer_count_ = 2;
        brute_desc.storage_image_count_ = 1;
        const std::unique_ptr<rhi::Pipeline> brute_pipeline =
            device->createComputePipeline(brute_desc);
        check(tile_pipeline != nullptr && brute_pipeline != nullptr, "tile/暴力光栅管线创建");

        const auto run_tile = [&]() {
            device->beginFrame();
            rhi::CommandList& cmd = device->commandList();
            cmd.bindComputePipeline(*tile_pipeline);
            cmd.bindComputeStorageBuffer(*vertex_buffer, 0);
            cmd.bindComputeStorageBuffer(*index_buffer, 1);
            cmd.bindComputeStorageBuffer(*command_buffer, 2);
            cmd.bindComputeStorageBuffer(*count_buffer, 3);
            cmd.bindComputeStorageImage(*tile_visibility, 4);
            cmd.dispatch(8, 8, 1);
            cmd.computeBarrier();
            device->endFrame();
            device->waitIdle();
        };
        const auto run_brute = [&]() {
            device->beginFrame();
            rhi::CommandList& cmd = device->commandList();
            cmd.bindComputePipeline(*brute_pipeline);
            cmd.bindComputeStorageBuffer(*vertex_buffer, 0);
            cmd.bindComputeStorageBuffer(*triangle_buffer, 1);
            cmd.bindComputeStorageImage(*brute_visibility, 2);
            cmd.dispatch(8, 8, 1);
            cmd.computeBarrier();
            device->endFrame();
            device->waitIdle();
        };

        // 预热：让 GPU 进入稳定频率，避免微秒级基准的时钟抖动
        for (int i = 0; i < 3; ++i) {
            run_tile();
            run_brute();
        }

        // 计时（各 20 次，奇偶交替顺序；用逐对比值的中位抵抗单次时钟抖动）
        std::vector<double> tile_ms;
        std::vector<double> brute_ms;
        std::vector<double> ratios;
        const auto measure = [](auto&& fn) {
            const auto start = std::chrono::steady_clock::now();
            fn();
            return std::chrono::duration<double, std::milli>(
                       std::chrono::steady_clock::now() - start)
                .count();
        };
        for (int i = 0; i < 20; ++i) {
            double tile = 0.0;
            double brute = 0.0;
            if (i % 2 == 0) {
                tile = measure(run_tile);
                brute = measure(run_brute);
            } else {
                brute = measure(run_brute);
                tile = measure(run_tile);
            }
            tile_ms.push_back(tile);
            brute_ms.push_back(brute);
            ratios.push_back(tile / std::max(brute, 1e-6));
        }
        std::sort(tile_ms.begin(), tile_ms.end());
        std::sort(brute_ms.begin(), brute_ms.end());
        std::sort(ratios.begin(), ratios.end());
        const double tile_median = tile_ms[tile_ms.size() / 2];
        const double brute_median = brute_ms[brute_ms.size() / 2];
        const double ratio_median = ratios[ratios.size() / 2];
        std::printf("[INFO] tile 中位 %.3f ms，暴力中位 %.3f ms，比值中位 %.3f\n", tile_median,
                    brute_median, ratio_median);
        check(tile_median > 0.0, "tile 光栅帧时有效");
        check(ratio_median < 0.6,
              "tile 批处理显著快于暴力路径（4096 三角形，逐对比值中位 <0.6x）");

        // 像素一致性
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

        const auto resolve_to = [&](rhi::Texture& visibility, std::vector<std::byte>& out) {
            rhi::RenderTargetDesc color_desc{};
            color_desc.size_ = {64, 64};
            color_desc.format_ = rhi::RenderTargetFormat::Bgra8Srgb;
            const auto target = device->createRenderTarget(color_desc);
            device->beginFrame();
            {
                rhi::CommandList& cmd = device->commandList();
                rhi::RenderTarget* targets[] = {target.get()};
                rhi::RenderPassDesc pass{};
                pass.color_targets_ = targets;
                pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
                cmd.beginPass(pass);
                cmd.bindPipeline(*resolve_pipeline);
                cmd.bindTexture(visibility, rhi::TextureSlot::Albedo);
                cmd.draw(3);
                cmd.endPass();
            }
            device->endFrame();
            device->waitIdle();
            device->readTexture(*target, out);
        };
        std::vector<std::byte> tile_pixels;
        std::vector<std::byte> brute_pixels;
        resolve_to(*tile_visibility, tile_pixels);
        resolve_to(*brute_visibility, brute_pixels);
        check(tile_pixels.size() == brute_pixels.size() &&
                  std::memcmp(tile_pixels.data(), brute_pixels.data(), tile_pixels.size()) == 0,
              "tile 批处理与暴力光栅像素完全一致");

        if (g_failures == 0) {
            std::printf("[OK] software_raster_tile 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 渲染环境不可用：%s\n", error.what());
        return 0;
    }
}
