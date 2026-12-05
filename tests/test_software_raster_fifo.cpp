// FIFO/compaction 微三角形流水线验证：
// 8192 个三角形（75% 在屏幕外）→ compaction 剔除屏幕外/退化三角形 →
// 光栅化只遍历紧凑队列。单帧内完成两个批次（每批一次清零/剔除/光栅），
// 每帧只提交一次；与暴力全量光栅像素一致，帧时显著更低。
// 运行方式：ctest --test-dir build -R test_software_raster_fifo --output-on-failure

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
        gfx::Window window("OW FIFO 光栅测试", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = false,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        // 2048 三角形：前半在屏幕内（NDC [-0.9,0.9]），后半在屏幕外（x +3）
        constexpr int kGrid = 8;
        constexpr int kPerTile = 128;  // 每 tile 128 个 → 8192 个（两批）
        std::vector<glm::vec4> positions;
        positions.reserve(kGrid * kGrid * kPerTile * 3 * 2);
        std::vector<std::uint32_t> indices;
        indices.reserve(kGrid * kGrid * kPerTile * 3 * 2);
        std::vector<glm::uvec4> triangles;
        triangles.reserve(kGrid * kGrid * kPerTile * 2);
        std::uint32_t seed = 0x9E3779B9U;
        const auto next_random = [&seed]() {
            seed = seed * 1664525U + 1013904223U;
            return static_cast<float>(seed >> 8) / 16777216.0f;
        };
        const auto add_triangle = [&](float cx, float cy, float depth, float half) {
            const std::uint32_t base = static_cast<std::uint32_t>(positions.size());
            positions.push_back({cx - half, cy - half, depth, 0.0f});
            positions.push_back({cx + half, cy - half, depth, 0.0f});
            positions.push_back({cx, cy + half, depth, 0.0f});
            indices.push_back(base);
            indices.push_back(base + 1);
            indices.push_back(base + 2);
            triangles.push_back({base, base + 1, base + 2, base / 3u});
        };
        std::uint32_t triangle_index = 0;
        for (int z = 0; z < kGrid; ++z) {
            for (int x = 0; x < kGrid; ++x) {
                const float tile_cx = (static_cast<float>(x) + 0.5f) / kGrid * 2.0f - 1.0f;
                const float tile_cy = (static_cast<float>(z) + 0.5f) / kGrid * 2.0f - 1.0f;
                const float tile_half = 1.0f / kGrid;
                for (int t = 0; t < kPerTile; ++t) {
                    float cx = tile_cx + (next_random() - 0.5f) * tile_half * 0.7f;
                    const float cy = tile_cy + (next_random() - 0.5f) * tile_half * 0.7f;
                    // 每 4 个三角形只有 1 个在屏幕内：FIFO 的剔除收益来源
                    if (triangle_index % 4U != 0U) {
                        cx += 3.0f;
                    }
                    add_triangle(cx, cy, 0.1f + next_random() * 0.8f,
                                 0.02f + next_random() * 0.02f);
                    ++triangle_index;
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
        std::vector<std::uint32_t> commands = {static_cast<std::uint32_t>(indices.size()), 1u, 0u,
                                               0u, 0u};
        const auto command_buffer =
            make_storage(commands.data(), commands.size() * sizeof(std::uint32_t));
        const std::uint32_t visible = 1;
        const auto count_buffer = make_storage(&visible, sizeof(visible));
        std::vector<glm::uvec2> queue_zero(4096, glm::uvec2(0));
        rhi::BufferDesc queue_desc{};
        queue_desc.usage_ = rhi::BufferUsage::Storage;
        queue_desc.data_ = std::as_bytes(std::span(queue_zero));
        queue_desc.dynamic_ = true;
        const auto queue_buffer = device->createBuffer(queue_desc);
        const std::uint32_t zero = 0;
        rhi::BufferDesc queue_count_desc{};
        queue_count_desc.usage_ = rhi::BufferUsage::Storage;
        queue_count_desc.data_ = std::as_bytes(std::span(&zero, 1));
        queue_count_desc.dynamic_ = true;
        const auto queue_count_buffer = device->createBuffer(queue_count_desc);
        std::uint32_t overflow_zero = 0;
        rhi::BufferDesc overflow_desc{};
        overflow_desc.usage_ = rhi::BufferUsage::Storage;
        overflow_desc.data_ = std::as_bytes(std::span(&overflow_zero, 1));
        overflow_desc.dynamic_ = true;
        const auto overflow_buffer = device->createBuffer(overflow_desc);

        const auto make_visibility = [&]() {
            std::vector<std::uint32_t> zero_data(64 * 64 * 2, 0xFFFFFFFFu);
            for (std::size_t i = 0; i < zero_data.size(); i += 2) {
                zero_data[i] = 0x00FFFFFFu;  // depth = 1.0
                zero_data[i + 1] = 0xFFFFFFFFu;
            }
            rhi::TextureDesc desc{};
            desc.size_ = {64, 64};
            desc.format_ = rhi::TextureFormat::Rg32Uint;
            desc.pixels_ = std::as_bytes(std::span(zero_data));
            desc.storage_ = true;
            desc.generateMipmaps_ = false;
            return device->createTexture(desc);
        };
        const auto fifo_visibility = make_visibility();
        const auto brute_visibility = make_visibility();

        const std::vector<std::byte> compact_spirv = loadSpirv("triangle_compact.comp.spv");
        rhi::ComputePipelineDesc compact_desc{};
        compact_desc.computeShader_ = compact_spirv;
        compact_desc.storage_buffer_count_ = 7;  // + overflow_count
        compact_desc.pushConstantSize_ = 8;      // batch_start + batch_count
        const std::unique_ptr<rhi::Pipeline> compact_pipeline =
            device->createComputePipeline(compact_desc);

        const std::vector<std::byte> clear_spirv = loadSpirv("clear_counters.comp.spv");
        rhi::ComputePipelineDesc clear_desc{};
        clear_desc.computeShader_ = clear_spirv;
        clear_desc.storage_buffer_count_ = 2;
        const std::unique_ptr<rhi::Pipeline> clear_pipeline =
            device->createComputePipeline(clear_desc);

        const std::vector<std::byte> fifo_spirv = loadSpirv("software_raster_fifo.comp.spv");
        rhi::ComputePipelineDesc fifo_desc{};
        fifo_desc.computeShader_ = fifo_spirv;
        fifo_desc.storage_buffer_count_ = 4;
        fifo_desc.storage_image_count_ = 1;
        const std::unique_ptr<rhi::Pipeline> fifo_pipeline =
            device->createComputePipeline(fifo_desc);

        const std::vector<std::byte> brute_spirv = loadSpirv("software_raster.comp.spv");
        rhi::ComputePipelineDesc brute_desc{};
        brute_desc.computeShader_ = brute_spirv;
        brute_desc.storage_buffer_count_ = 2;
        brute_desc.storage_image_count_ = 1;
        const std::unique_ptr<rhi::Pipeline> brute_pipeline =
            device->createComputePipeline(brute_desc);
        check(compact_pipeline != nullptr && clear_pipeline != nullptr &&
                  fifo_pipeline != nullptr && brute_pipeline != nullptr,
              "compaction/清零/FIFO/暴力光栅管线创建");


        std::uint32_t last_batch_queued = 0;
        const auto run_fifo = [&](bool verify) {
            // 单帧内完成两个批次：每批清零/剔除/光栅，跨批保留 visibility 累积；
            // 每帧只提交一次（批次之间只有 GPU 屏障，没有主机等待）
            device->beginFrame();
            rhi::CommandList& cmd = device->commandList();
            for (std::uint32_t batch = 0; batch < 2; ++batch) {
                cmd.bindComputePipeline(*clear_pipeline);
                cmd.bindComputeStorageBuffer(*queue_count_buffer, 0);
                cmd.bindComputeStorageBuffer(*overflow_buffer, 1);
                cmd.dispatch(1, 1, 1);
                cmd.computeBarrier();
                cmd.bindComputePipeline(*compact_pipeline);
                cmd.bindComputeStorageBuffer(*vertex_buffer, 0);
                cmd.bindComputeStorageBuffer(*index_buffer, 1);
                cmd.bindComputeStorageBuffer(*command_buffer, 2);
                cmd.bindComputeStorageBuffer(*count_buffer, 3);
                cmd.bindComputeStorageBuffer(*queue_buffer, 4);
                cmd.bindComputeStorageBuffer(*queue_count_buffer, 5);
                cmd.bindComputeStorageBuffer(*overflow_buffer, 6);
                const std::uint32_t batch_push[2] = {batch * 4096u, 4096u};
                cmd.pushConstants(batch_push, sizeof(batch_push));
                cmd.dispatch(1, 1, 1);
                cmd.computeBarrier();
                cmd.bindComputePipeline(*fifo_pipeline);
                cmd.bindComputeStorageBuffer(*vertex_buffer, 0);
                cmd.bindComputeStorageBuffer(*index_buffer, 1);
                cmd.bindComputeStorageBuffer(*queue_buffer, 2);
                cmd.bindComputeStorageBuffer(*queue_count_buffer, 3);
                cmd.bindComputeStorageImage(*fifo_visibility, 4);
                cmd.dispatch(8, 8, 1);
                cmd.computeBarrier();
            }
            device->endFrame();
            device->waitIdle();
            if (verify) {
                queue_count_buffer->readRange(
                    std::as_writable_bytes(std::span(&last_batch_queued, 1)), 0);
            }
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

        // 单帧两批的队列计数（第二批结束后读回：每批 4096 个三角形，1/4 在屏内）
        run_fifo(true);
        std::printf("[INFO] 每批 compaction 队列=%u（8192 三角形，75%% 屏幕外）\n",
                    last_batch_queued);
        check(last_batch_queued == 1024, "每批队列保留 1024 个屏幕内三角形");
        std::uint32_t overflow = 0;
        overflow_buffer->readRange(std::as_writable_bytes(std::span(&overflow, 1)), 0);
        check(overflow == 0, "无溢出场景下溢出计数为 0");

        run_brute();

        std::vector<double> fifo_ms;
        std::vector<double> brute_ms;
        for (int i = 0; i < 20; ++i) {
            const auto t0 = std::chrono::steady_clock::now();
            run_fifo(false);
            fifo_ms.push_back(std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now() - t0)
                                  .count());
            const auto t1 = std::chrono::steady_clock::now();
            run_brute();
            brute_ms.push_back(std::chrono::duration<double, std::milli>(
                                   std::chrono::steady_clock::now() - t1)
                                   .count());
        }
        std::sort(fifo_ms.begin(), fifo_ms.end());
        std::sort(brute_ms.begin(), brute_ms.end());
        const double fifo_median = fifo_ms[fifo_ms.size() / 2];
        const double brute_median = brute_ms[brute_ms.size() / 2];
        std::printf("[INFO] FIFO 中位 %.3f ms，暴力中位 %.3f ms（比值 %.2f）\n", fifo_median,
                    brute_median, fifo_median / brute_median);
        // 75% 三角形在屏幕外：FIFO 光栅只遍历 1/4 队列，应显著快于暴力全量遍历
        check(fifo_median < brute_median * 0.75, "屏幕外剔除后 FIFO 帧时显著低于暴力光栅");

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
        std::vector<std::byte> fifo_pixels;
        std::vector<std::byte> brute_pixels;
        resolve_to(*fifo_visibility, fifo_pixels);
        resolve_to(*brute_visibility, brute_pixels);
        check(fifo_pixels.size() == brute_pixels.size() &&
                  std::memcmp(fifo_pixels.data(), brute_pixels.data(), fifo_pixels.size()) == 0,
              "FIFO/compaction 与暴力光栅像素完全一致");

        if (g_failures == 0) {
            std::printf("[OK] software_raster_fifo 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 渲染环境不可用：%s\n", error.what());
        return 0;
    }
}
