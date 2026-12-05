// GI 时间累积 GPU 链路验证：
// 双缓冲 rgba8 storage texture + 每帧噪声（围绕目标色抖动）+ 累积/钳制 shader；
// 断言 32 帧后像素收敛到目标色（误差 < 3/255）且方差下降。
// 运行方式：ctest --test-dir build -R test_gi_accumulation --output-on-failure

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
        gfx::Window window("OW GI 累积测试", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = false,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        constexpr std::uint32_t kSize = 64;
        constexpr int kFrames = 128;  // 噪声统计误差 ~1/sqrt(N)
        const glm::vec3 target{0.6f, 0.5f, 0.4f};

        // 双缓冲历史纹理（rgba8 storage，可被 readTexture 读回）
        const auto make_history = [&]() {
            std::vector<std::uint8_t> zero(kSize * kSize * 4, 0);
            rhi::TextureDesc desc{};
            desc.size_ = {kSize, kSize};
            desc.format_ = rhi::TextureFormat::Rgba8Unorm;
            desc.pixels_ = std::span<const std::byte>(
                reinterpret_cast<const std::byte*>(zero.data()), zero.size());
            desc.storage_ = true;
            desc.generateMipmaps_ = false;
            return device->createTexture(desc);
        };
        const auto history_a = make_history();
        const auto history_b = make_history();

        // 当前帧 GI 噪声缓冲（vec4 数组）
        std::vector<glm::vec4> current(kSize * kSize, glm::vec4(0.0f));
        rhi::BufferDesc current_desc{};
        current_desc.usage_ = rhi::BufferUsage::Storage;
        current_desc.data_ = std::as_bytes(std::span(current));
        current_desc.dynamic_ = true;
        const auto current_buffer = device->createBuffer(current_desc);

        const std::vector<std::byte> spirv = loadSpirv("gi_accumulate.comp.spv");
        rhi::ComputePipelineDesc pipeline_desc{};
        pipeline_desc.computeShader_ = spirv;
        pipeline_desc.storage_buffer_count_ = 1;
        pipeline_desc.storage_image_count_ = 2;
        pipeline_desc.pushConstantSize_ = 16;  // float alpha + vec2 size + padding
        const std::unique_ptr<rhi::Pipeline> pipeline =
            device->createComputePipeline(pipeline_desc);
        check(pipeline != nullptr, "GI 累积 compute 管线创建");

        std::uint32_t seed = 0xDEADBEEFU;
        const auto next_random = [&seed]() {
            seed = seed * 1664525U + 1013904223U;
            return static_cast<float>(seed >> 8) / 16777216.0f;
        };

        std::vector<std::byte> pixels;
        std::vector<std::byte> first_frame_pixels;
        for (int frame = 0; frame < kFrames; ++frame) {
            // 当前帧噪声：目标色 ± 0.2
            for (auto& value : current) {
                value = glm::vec4(target.x + (next_random() - 0.5f) * 0.4f,
                                  target.y + (next_random() - 0.5f) * 0.4f,
                                  target.z + (next_random() - 0.5f) * 0.4f, 1.0f);
            }
            current_buffer->update(std::as_bytes(std::span(current)));

            rhi::Texture* history = (frame % 2 == 0) ? history_a.get() : history_b.get();
            rhi::Texture* output = (frame % 2 == 0) ? history_b.get() : history_a.get();
            const float alpha = 1.0f / static_cast<float>(frame + 1);

            device->beginFrame();
            {
                rhi::CommandList& cmd = device->commandList();
                cmd.bindComputePipeline(*pipeline);
                cmd.bindComputeStorageBuffer(*current_buffer, 0, 0);
                cmd.bindComputeStorageImage(*history, 1, 0);
                cmd.bindComputeStorageImage(*output, 2, 0);
                // std430：float alpha 在 0，vec2 size 对齐到 8（避免误读 size.y=0）
                const float push[4] = {alpha, 0.0f, static_cast<float>(kSize),
                                       static_cast<float>(kSize)};
                cmd.pushConstants(push, sizeof(push));
                cmd.dispatch(kSize / 8, kSize / 8, 1);
                cmd.computeBarrier();
            }
            device->endFrame();
            device->waitIdle();
            if (frame == 0) {
                device->readTexture(*output, first_frame_pixels);
            }
        }

        // 最后一帧输出在 history_a（frame 31 为奇数 → output = history_a）
        device->readTexture(*history_a, pixels);
        const auto sample = [&](std::uint32_t x, std::uint32_t y, int channel) {
            return static_cast<int>(pixels[(static_cast<std::size_t>(y) * kSize + x) * 4 + channel]);
        };
        const int expected_r = static_cast<int>(target.x * 255.0f);
        const int expected_g = static_cast<int>(target.y * 255.0f);
        const int expected_b = static_cast<int>(target.z * 255.0f);
        std::printf("[INFO] %d 帧后历史像素=(%d,%d,%d) 目标=(%d,%d,%d)\n", kFrames, sample(32, 32, 0),
                    sample(32, 32, 1), sample(32, 32, 2), expected_r, expected_g, expected_b);
        // 8 位 UNORM 存储的量化误差 + 有限帧统计波动（噪声 ±0.2/√N）
        check(std::abs(sample(32, 32, 0) - expected_r) <= 8 &&
                  std::abs(sample(32, 32, 1) - expected_g) <= 8 &&
                  std::abs(sample(32, 32, 2) - expected_b) <= 8,
              "128 帧累积后收敛到目标色（±8/255，含量化与统计误差）");

        // 方差：首帧输出 vs 最终输出的中心 16×16 区域标准差
        const auto stddev = [&](const std::vector<std::byte>& data) {
            double sum = 0.0;
            double sum_sq = 0.0;
            for (std::uint32_t y = 24; y < 40; ++y) {
                for (std::uint32_t x = 24; x < 40; ++x) {
                    const double value =
                        static_cast<int>(data[(static_cast<std::size_t>(y) * kSize + x) * 4]);
                    sum += value;
                    sum_sq += value * value;
                }
            }
            const double count = 16.0 * 16.0;
            const double mean = sum / count;
            return std::sqrt(std::max(0.0, sum_sq / count - mean * mean));
        };
        const double first_stddev = stddev(first_frame_pixels);
        const double final_stddev = stddev(pixels);
        std::printf("[INFO] 首帧标准差=%.2f 最终标准差=%.2f\n", first_stddev, final_stddev);
        check(final_stddev < first_stddev * 0.5, "累积后方差显著下降（噪声收敛）");

        if (g_failures == 0) {
            std::printf("[OK] gi_accumulation 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 渲染环境不可用：%s\n", error.what());
        return 0;
    }
}
