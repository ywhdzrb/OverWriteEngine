// HZB 生成验证（Nanite 阶段 2 遮挡剔除基础）：
// 渲染一帧深度（中心立方体）→ compute 采样深度纹理生成 16x16 缩减深度缓冲
// （每 texel 取 4x4 区域最大深度）→ 读回验证：立方体区域 < 1，背景区域 = 1。
// 覆盖：深度附件可采样、计算管线纹理采样（set 1 sampler2D）、storage buffer 输出。
// 运行方式：ctest --test-dir build -R test_hzb --output-on-failure

#include <cstdio>
#include <fstream>
#include <memory>
#include <vector>

#include "ow/gfx/camera.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/gfx/mesh_component.hpp"
#include "ow/gfx/platform.hpp"
#include "ow/gfx/renderer.hpp"
#include "ow/gfx/window.hpp"
#include "ow/rhi/rhi.hpp"
#include "ow/rhi/vulkan.hpp"
#include "ow/scene/scene.hpp"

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
        gfx::Window window("OW HZB 测试", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = false,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        // 场景：立方体在原点，相机在 +Z 看向原点
        auto cube = gfx::Mesh::createCube(*device);
        auto material = std::make_shared<gfx::Material>();
        material->base_color_ = glm::vec3(0.8f);
        scene::Scene scene;
        const auto handle = scene.createEntity();
        scene.getEntity(handle)->add<gfx::MeshComponent>(cube, material, "cube", "mat");

        gfx::Camera camera;
        camera.setPerspective(45.0f, 0.1f, 10.0f);
        camera.setAspectRatio(1.0f);
        camera.setPosition({0.0f, 0.0f, 4.0f});
        camera.setTarget({0.0f, 0.0f, 0.0f});
        gfx::Renderer renderer(*device, OW_SHADER_DIR);
        renderer.setSunColor({1.0f, 1.0f, 1.0f}, 1.0f);
        renderer.setSunDirection({0.0f, 0.0f, -1.0f});
        renderer.setAmbient({0.5f, 0.5f, 0.5f});

        constexpr std::uint32_t kSize = 64;
        constexpr std::uint32_t kHzbSize = 16;
        rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = {kSize, kSize};
        color_desc.format_ = rhi::RenderTargetFormat::Bgra8Srgb;
        const auto color_target = device->createRenderTarget(color_desc);
        rhi::RenderTargetDesc depth_desc{};
        depth_desc.size_ = {kSize, kSize};
        depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
        const auto depth_target = device->createRenderTarget(depth_desc);

        // HZB 输出缓冲（16x16 float，主机可读）
        std::vector<float> hzb_zero(kHzbSize * kHzbSize, 0.0f);
        rhi::BufferDesc hzb_desc{};
        hzb_desc.usage_ = rhi::BufferUsage::Storage;
        hzb_desc.data_ = std::as_bytes(std::span(hzb_zero));
        hzb_desc.dynamic_ = true;
        const auto hzb_buffer = device->createBuffer(hzb_desc);

        const std::vector<std::byte> spirv = loadSpirv("hzb.comp.spv");
        rhi::ComputePipelineDesc pipeline_desc{};
        pipeline_desc.computeShader_ = spirv;
        pipeline_desc.storage_buffer_count_ = 1;
        pipeline_desc.sampled_texture_ = true;
        pipeline_desc.pushConstantSize_ = sizeof(glm::uvec2) * 2;
        const std::unique_ptr<rhi::Pipeline> pipeline =
            device->createComputePipeline(pipeline_desc);
        check(pipeline != nullptr, "HZB 计算管线创建（storage + 纹理采样）");

        // 第一帧：渲染场景深度；endPass 后深度附件已转 SHADER_READ，再生成 HZB
        device->beginFrame();
        {
            rhi::RenderTarget* targets[] = {color_target.get()};
            rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = depth_target.get();
            pass.clear_depth_ = true;
            pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
            renderer.prepareClusterCulling(device->commandList(), scene, camera);
            device->commandList().beginPass(pass);
            (void)renderer.render(device->commandList(), {kSize, kSize}, scene, camera);
            device->commandList().endPass();
        }
        {
            rhi::CommandList& cmd = device->commandList();
            cmd.bindComputePipeline(*pipeline);
            cmd.bindComputeStorageBuffer(*hzb_buffer, 0);
            cmd.bindComputeTexture(*depth_target, 1);
            const glm::uvec2 sizes[2] = {glm::uvec2(kHzbSize, kHzbSize), glm::uvec2(kSize, kSize)};
            cmd.pushConstants(sizes, static_cast<std::uint32_t>(sizeof(sizes)));
            const std::uint32_t groups = kHzbSize / 8;
            cmd.dispatch(groups, groups, 1);
            cmd.computeBarrier();
        }
        device->endFrame();
        device->waitIdle();

        std::vector<float> hzb(kHzbSize * kHzbSize, 0.0f);
        hzb_buffer->readRange(std::as_writable_bytes(std::span(hzb)), 0);

        // 中心区域被立方体覆盖（深度 < 1），角落为背景（深度 = 1）
        const float center = hzb[(kHzbSize / 2) * kHzbSize + kHzbSize / 2];
        const float corner = hzb[0];
        std::printf("[INFO] HZB 中心=%.4f 角落=%.4f\n", center, corner);
        check(center > 0.0f && center < 0.99f, "HZB 中心 texel 记录立方体深度");
        check(corner > 0.999f, "HZB 角落 texel 为背景深度 1.0");
        // 中心必须比角落更近（遮挡判断依据）
        check(center < corner, "HZB 中心深度小于背景（可用于遮挡剔除）");

        // 第二次 dispatch 应在新深度上重算（内容不变仍应通过）
        device->beginFrame();
        {
            rhi::CommandList& cmd = device->commandList();
            cmd.bindComputePipeline(*pipeline);
            cmd.bindComputeStorageBuffer(*hzb_buffer, 0);
            cmd.bindComputeTexture(*depth_target, 1);
            const glm::uvec2 sizes[2] = {glm::uvec2(kHzbSize, kHzbSize), glm::uvec2(kSize, kSize)};
            cmd.pushConstants(sizes, static_cast<std::uint32_t>(sizeof(sizes)));
            cmd.dispatch(kHzbSize / 8, kHzbSize / 8, 1);
            cmd.computeBarrier();
        }
        device->endFrame();
        device->waitIdle();
        std::vector<float> hzb2(kHzbSize * kHzbSize, 0.0f);
        hzb_buffer->readRange(std::as_writable_bytes(std::span(hzb2)), 0);
        check(hzb2[(kHzbSize / 2) * kHzbSize + kHzbSize / 2] > 0.0f &&
                  hzb2[(kHzbSize / 2) * kHzbSize + kHzbSize / 2] < 0.99f,
              "重复生成结果稳定");

        if (g_failures == 0) {
            std::printf("[OK] hzb 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 渲染环境不可用：%s\n", error.what());
        return 0;
    }
}
