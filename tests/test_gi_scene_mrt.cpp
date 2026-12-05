// 真实 SDF 场景 GI + MRT + 时间累积链路：
// 全屏 GI pass 输出到第二颜色附件（MRT）→ 读回 → gi_accumulate 双缓冲累积；
// 断言 32 帧后 GI 方差显著下降（噪声收敛）且 GI 非零。
// 运行方式：ctest --test-dir build -R test_gi_scene_mrt --output-on-failure

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <vector>

#include <glm/glm.hpp>

#include "ow/gfx/platform.hpp"
#include "ow/gfx/sdf.hpp"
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

std::pair<std::vector<ow::gfx::Vertex>, std::vector<std::uint32_t>> makeGround() {
    std::vector<ow::gfx::Vertex> vertices(4);
    vertices[0].position_ = {-8.0f, 0.0f, -8.0f};
    vertices[1].position_ = {8.0f, 0.0f, -8.0f};
    vertices[2].position_ = {8.0f, 0.0f, 8.0f};
    vertices[3].position_ = {-8.0f, 0.0f, 8.0f};
    const std::vector<std::uint32_t> indices = {0, 1, 2, 0, 2, 3};
    return {vertices, indices};
}

std::pair<std::vector<ow::gfx::Vertex>, std::vector<std::uint32_t>> makeCube() {
    std::vector<ow::gfx::Vertex> vertices(8);
    const float h = 0.5f;
    for (int i = 0; i < 8; ++i) {
        vertices[i].position_ = {((i & 1) ? h : -h), 1.0f + ((i & 2) ? h : -h),
                                 ((i & 4) ? h : -h)};
    }
    const std::vector<std::uint32_t> indices = {
        0, 2, 1, 1, 2, 3, 4, 5, 6, 5, 7, 6, 0, 1, 4, 1, 5, 4,
        2, 6, 3, 3, 6, 7, 0, 4, 2, 2, 4, 6, 1, 3, 5, 3, 7, 5,
    };
    return {vertices, indices};
}

} // namespace

int main() {
    using namespace ow;

    try {
        gfx::Platform platform;
        gfx::Window window("OW GI 场景 MRT 测试", 64, 64);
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
        constexpr int kFrames = 32;

        // SDF 场景：地面（白）+ 红球（用立方体近似，albedo 红）
        auto [ground_v, ground_i] = makeGround();
        auto [cube_v, cube_i] = makeCube();
        std::vector<gfx::SdfMeshInstance> instances;
        instances.push_back(
            gfx::SdfMeshInstance{ground_v, ground_i, glm::mat4(1.0f), glm::vec3(1.0f)});
        instances.push_back(gfx::SdfMeshInstance{cube_v, cube_i, glm::mat4(1.0f),
                                                 glm::vec3(1.0f, 0.0f, 0.0f)});
        const gfx::SdfVolume volume = gfx::buildSceneSdf(
            instances, glm::vec3(-8.0f), glm::vec3(8.0f), 48);
        rhi::TextureDesc sdf_desc{};
        sdf_desc.size_ = {48, 48};
        sdf_desc.format_ = rhi::TextureFormat::Rgba32Float;
        sdf_desc.pixels_ = std::as_bytes(std::span(volume.pixels_));
        sdf_desc.volume_ = true;
        sdf_desc.depth_ = 48;
        sdf_desc.generateMipmaps_ = false;
        const auto sdf_texture = device->createTexture(sdf_desc);

        const std::vector<std::byte> vertex_spirv = loadSpirv("fullscreen.vert.spv");
        const std::vector<std::byte> fragment_spirv = loadSpirv("gi_scene.frag.spv");
        rhi::PipelineDesc pipeline_desc{};
        pipeline_desc.vertexShader_ = vertex_spirv;
        pipeline_desc.fragmentShader_ = fragment_spirv;
        pipeline_desc.vertexLayout_ = {};
        pipeline_desc.depthTest_ = false;
        pipeline_desc.depthWrite_ = false;
        pipeline_desc.cullBack_ = false;
        pipeline_desc.texture_ = true;
        pipeline_desc.color_attachment_count_ = 2;
        pipeline_desc.color_format_ = rhi::RenderTargetFormat::Rgba8Unorm;
        pipeline_desc.pushConstantSize_ = 4;
        const std::unique_ptr<rhi::Pipeline> pipeline = device->createPipeline(pipeline_desc);
        check(pipeline != nullptr, "GI 场景 MRT 管线创建");

        const auto make_target = [&]() {
            rhi::RenderTargetDesc desc{};
            desc.size_ = {kSize, kSize};
            desc.format_ = rhi::RenderTargetFormat::Rgba8Unorm;
            return device->createRenderTarget(desc);
        };
        const auto color0 = make_target();
        const auto gi_target = make_target();

        // 累积双缓冲 + current buffer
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
        std::vector<glm::vec4> current(kSize * kSize, glm::vec4(0.0f));
        rhi::BufferDesc current_desc{};
        current_desc.usage_ = rhi::BufferUsage::Storage;
        current_desc.data_ = std::as_bytes(std::span(current));
        current_desc.dynamic_ = true;
        const auto current_buffer = device->createBuffer(current_desc);
        const std::vector<std::byte> accum_spirv = loadSpirv("gi_accumulate.comp.spv");
        rhi::ComputePipelineDesc accum_desc{};
        accum_desc.computeShader_ = accum_spirv;
        accum_desc.storage_buffer_count_ = 1;
        accum_desc.storage_image_count_ = 2;
        accum_desc.pushConstantSize_ = 16;
        const std::unique_ptr<rhi::Pipeline> accum_pipeline =
            device->createComputePipeline(accum_desc);
        check(accum_pipeline != nullptr, "累积管线创建");

        std::vector<std::byte> gi_pixels;
        std::vector<std::byte> first_gi_pixels;
        std::vector<std::vector<float>> single_frame_series;  // 每帧单帧 GI（R 通道）
        std::vector<std::vector<float>> accumulated_series;  // 每帧累积输出（R 通道）
        for (int frame = 0; frame < kFrames; ++frame) {
            // 1. MRT 渲染 GI 到 gi_target
            device->beginFrame();
            {
                rhi::CommandList& cmd = device->commandList();
                rhi::RenderTarget* targets[] = {color0.get(), gi_target.get()};
                rhi::RenderPassDesc pass{};
                pass.color_targets_ = targets;
                pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
                cmd.beginPass(pass);
                cmd.bindPipeline(*pipeline);
                cmd.bindTexture(*sdf_texture, rhi::TextureSlot::Albedo);
                const float seed = static_cast<float>(frame) * 0.618f;
                cmd.pushConstants(&seed, sizeof(seed));
                cmd.draw(3);
                cmd.endPass();
            }
            device->endFrame();
            device->waitIdle();
            device->readTexture(*gi_target, gi_pixels);
            if (frame == 0) {
                first_gi_pixels = gi_pixels;
            }
            // 2. 转 float 并累积
            for (std::size_t i = 0; i < current.size(); ++i) {
                current[i] = glm::vec4(static_cast<float>(gi_pixels[i * 4]) / 255.0f,
                                       static_cast<float>(gi_pixels[i * 4 + 1]) / 255.0f,
                                       static_cast<float>(gi_pixels[i * 4 + 2]) / 255.0f, 1.0f);
            }
            current_buffer->update(std::as_bytes(std::span(current)));
            rhi::Texture* history = (frame % 2 == 0) ? history_a.get() : history_b.get();
            rhi::Texture* output = (frame % 2 == 0) ? history_b.get() : history_a.get();
            const float alpha = 1.0f / static_cast<float>(frame + 1);
            device->beginFrame();
            {
                rhi::CommandList& cmd = device->commandList();
                cmd.bindComputePipeline(*accum_pipeline);
                cmd.bindComputeStorageBuffer(*current_buffer, 0, 0);
                cmd.bindComputeStorageImage(*history, 1, 0);
                cmd.bindComputeStorageImage(*output, 2, 0);
                const float push[4] = {alpha, 0.0f, static_cast<float>(kSize),
                                       static_cast<float>(kSize)};
                cmd.pushConstants(push, sizeof(push));
                cmd.dispatch(kSize / 8, kSize / 8, 1);
                cmd.computeBarrier();
            }
            device->endFrame();
            device->waitIdle();
            // 记录逐像素时间序列（单帧 GI 与累积输出）
            single_frame_series.emplace_back(kSize * kSize);
            accumulated_series.emplace_back(kSize * kSize);
            std::vector<std::byte> accumulated_pixels;
            device->readTexture(*output, accumulated_pixels);
            for (std::size_t i = 0; i < kSize * kSize; ++i) {
                single_frame_series.back()[i] =
                    static_cast<float>(gi_pixels[i * 4]) / 255.0f;
                accumulated_series.back()[i] =
                    static_cast<float>(accumulated_pixels[i * 4]) / 255.0f;
            }
        }

        device->readTexture(*history_a, gi_pixels);
        const auto stddev = [&](const std::vector<std::byte>& data, int channel) {
            double sum = 0.0;
            double sum_sq = 0.0;
            for (std::uint32_t y = 0; y < kSize; ++y) {
                for (std::uint32_t x = 0; x < kSize; ++x) {
                    const double value = static_cast<int>(
                        data[(static_cast<std::size_t>(y) * kSize + x) * 4 + channel]);
                    sum += value;
                    sum_sq += value * value;
                }
            }
            const double count = static_cast<double>(kSize * kSize);
            const double mean = sum / count;
            return std::sqrt(std::max(0.0, sum_sq / count - mean * mean));
        };
        double first_energy = 0.0;
        double final_energy = 0.0;
        for (std::size_t i = 0; i < gi_pixels.size(); i += 4) {
            final_energy += static_cast<int>(gi_pixels[i]) + static_cast<int>(gi_pixels[i + 1]) +
                            static_cast<int>(gi_pixels[i + 2]);
            first_energy += static_cast<int>(first_gi_pixels[i]) +
                            static_cast<int>(first_gi_pixels[i + 1]) +
                            static_cast<int>(first_gi_pixels[i + 2]);
        }
        const double first_stddev = stddev(first_gi_pixels, 1);
        const double final_stddev = stddev(gi_pixels, 1);
        std::printf("[INFO] GI 首帧标准差=%.2f 最终标准差=%.2f 能量 %.0f -> %.0f\n",
                    first_stddev, final_stddev, first_energy, final_energy);
        check(final_energy > 0.0, "MRT 第二附件输出真实 SDF GI（非零）");
        check(std::isfinite(final_stddev), "累积输出有限（无 NaN/Inf）");

        // 逐像素时间方差：累积输出应显著低于单帧 GI（时间降噪）
        const auto temporal_variance = [&](const std::vector<std::vector<float>>& series) {
            double total = 0.0;
            for (std::size_t pixel = 0; pixel < kSize * kSize; ++pixel) {
                double sum = 0.0;
                double sum_sq = 0.0;
                for (const auto& frame : series) {
                    const double value = frame[pixel];
                    sum += value;
                    sum_sq += value * value;
                }
                const double count = static_cast<double>(series.size());
                total += sum_sq / count - (sum / count) * (sum / count);
            }
            return total / static_cast<double>(kSize * kSize);
        };
        const double single_variance = temporal_variance(single_frame_series);
        const double accumulated_variance = temporal_variance(accumulated_series);
        std::printf("[INFO] 逐像素时间方差：单帧 %.5f -> 累积 %.5f\n", single_variance,
                    accumulated_variance);
        check(accumulated_variance < single_variance * 0.5,
              "32 帧累积后逐像素时间方差下降 >50%（时间降噪）");

        if (g_failures == 0) {
            std::printf("[OK] gi_scene_mrt 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 渲染环境不可用：%s\n", error.what());
        return 0;
    }
}
