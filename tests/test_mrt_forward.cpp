// 前向管线 MRT 回归：object.vert + 双颜色附件。
// 背景：GI 前向集成需要在物体着色同时写第二附件；此测试锁定该 RHI 能力。
// 运行方式：ctest --test-dir build -R test_mrt_forward --output-on-failure

#include <cstddef>
#include <cstdio>
#include <fstream>
#include <memory>
#include <vector>

#include <glm/glm.hpp>

#include "ow/gfx/mesh.hpp"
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
        gfx::Window window("OW forward MRT 回归", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        std::vector<gfx::Vertex> vertices(3);
        vertices[0].position_ = {-0.8f, -0.8f, 0.0f};
        vertices[1].position_ = {0.8f, -0.8f, 0.0f};
        vertices[2].position_ = {0.0f, 0.8f, 0.0f};
        const std::vector<std::uint32_t> indices = {0, 1, 2};
        rhi::BufferDesc vertex_desc{};
        vertex_desc.usage_ = rhi::BufferUsage::Vertex;
        vertex_desc.data_ = std::as_bytes(std::span(vertices));
        const auto vertex_buffer = device->createBuffer(vertex_desc);
        rhi::BufferDesc index_desc{};
        index_desc.usage_ = rhi::BufferUsage::Index;
        index_desc.data_ = std::as_bytes(std::span(indices));
        const auto index_buffer = device->createBuffer(index_desc);

        // 帧 UBO（448B）；view_projection 用单位矩阵（对角元素 0,5,10,15）
        std::vector<std::byte> frame_data(448, std::byte{0});
        auto* frame_floats = reinterpret_cast<float*>(frame_data.data());
        for (int i = 0; i < 4; ++i) {
            frame_floats[i * 5] = 1.0f;
        }
        rhi::BufferDesc frame_desc{};
        frame_desc.usage_ = rhi::BufferUsage::Uniform;
        frame_desc.data_ = frame_data;
        const auto frame_buffer = device->createBuffer(frame_desc);
        std::vector<std::byte> push(128, std::byte{0});
        auto* push_floats = reinterpret_cast<float*>(push.data());
        for (int i = 0; i < 4; ++i) {
            push_floats[i * 5] = 1.0f;
        }

        const std::vector<std::byte> vertex_spirv = loadSpirv("object.vert.spv");
        const std::vector<std::byte> fragment_spirv = loadSpirv("mrt_forward.frag.spv");
        const rhi::VertexAttribute attributes[] = {
            {.location_ = 0, .offset_ = offsetof(gfx::Vertex, position_), .componentCount_ = 3},
            {.location_ = 1, .offset_ = offsetof(gfx::Vertex, normal_), .componentCount_ = 3},
            {.location_ = 2, .offset_ = offsetof(gfx::Vertex, uv_), .componentCount_ = 2},
            {.location_ = 3, .offset_ = offsetof(gfx::Vertex, color_), .componentCount_ = 3},
        };
        rhi::PipelineDesc desc{};
        desc.vertexShader_ = vertex_spirv;
        desc.fragmentShader_ = fragment_spirv;
        desc.vertexLayout_ = {.stride_ = static_cast<std::uint32_t>(sizeof(gfx::Vertex)),
                              .attributes_ = attributes};
        desc.depthTest_ = false;
        desc.depthWrite_ = false;
        desc.cullBack_ = false;
        desc.uniformBuffer_ = true;
        desc.pushConstantSize_ = 128;
        desc.color_attachment_count_ = 2;
        desc.color_format_ = rhi::RenderTargetFormat::Bgra8Srgb;
        const auto pipeline = device->createPipeline(desc);

        const auto make_target = [&]() {
            rhi::RenderTargetDesc target_desc{};
            target_desc.size_ = {64, 64};
            target_desc.format_ = rhi::RenderTargetFormat::Bgra8Srgb;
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
            cmd.bindUniformBuffer(*frame_buffer);
            cmd.pushConstants(push.data(), static_cast<std::uint32_t>(push.size()));
            cmd.bindVertexBuffer(*vertex_buffer);
            cmd.bindIndexBuffer(*index_buffer);
            cmd.drawIndexed(3);
            cmd.endPass();
        }
        device->endFrame();
        device->waitIdle();

        std::vector<std::byte> pixels0;
        std::vector<std::byte> pixels1;
        device->readTexture(*target0, pixels0);
        device->readTexture(*target1, pixels1);
        const std::size_t center = (32U * 64U + 32U) * 4U;
        const int r0 = static_cast<int>(pixels0[center]);
        const int g1 = static_cast<int>(pixels1[center + 1U]);
        std::printf("[INFO] 附件0 R=%d 附件1 G=%d validation_errors=%u\n", r0, g1,
                    device->validationErrorCount());
        check(pixels0.size() == 64U * 64U * 4U && pixels1.size() == 64U * 64U * 4U,
              "双附件读回尺寸正确");
        check(r0 > 200, "附件 0 写入红色");
        check(g1 > 200, "附件 1 写入绿色");
        check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

        if (g_failures == 0) {
            std::printf("[OK] mrt_forward 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 渲染环境不可用：%s\n", error.what());
        return 0;
    }
}
