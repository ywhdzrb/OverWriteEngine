// SDF 镜面反射测试：场景只有一个金属球，SDF 体积里放一个包围球的大立方体
// （白/红 albedo，立方体本身不渲染）。反射射线命中 SDF 盒壁后取 albedo 着色；
// 红色 SDF 应让球面像素的绿色通道明显下降。
// 运行方式：ctest --test-dir build -R test_sdf_reflection --output-on-failure

#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

#include "ow/gfx/camera.hpp"
#include "ow/gfx/material.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/gfx/mesh_component.hpp"
#include "ow/gfx/platform.hpp"
#include "ow/gfx/renderer.hpp"
#include "ow/gfx/sdf.hpp"
#include "ow/gfx/texture.hpp"
#include "ow/gfx/window.hpp"
#include "ow/rhi/rhi.hpp"
#include "ow/rhi/vulkan.hpp"
#include "ow/scene/scene.hpp"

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

constexpr std::uint32_t kSdfResolution = 48;
constexpr float kSdfMin = -8.0f;
constexpr float kSdfSize = 16.0f;

// 包围整个 SDF 范围的立方体表面（只进 SDF，不渲染）
std::pair<std::vector<ow::gfx::Vertex>, std::vector<std::uint32_t>> makeBox() {
    std::vector<ow::gfx::Vertex> vertices(8);
    const float h = kSdfSize * 0.5f;
    for (int i = 0; i < 8; ++i) {
        vertices[i].position_ =
            glm::vec3(((i & 1) ? h : -h), ((i & 2) ? h : -h), ((i & 4) ? h : -h));
    }
    const std::vector<std::uint32_t> indices = {
        0, 2, 1, 1, 2, 3, 4, 5, 6, 5, 7, 6, 0, 1, 4, 1, 5, 4,
        2, 6, 3, 3, 6, 7, 0, 4, 2, 2, 4, 6, 1, 3, 5, 3, 7, 5,
    };
    return {vertices, indices};
}

std::shared_ptr<ow::gfx::Texture> makeSdfTexture(ow::rhi::Device& device,
                                                 const glm::vec3& albedo) {
    auto [vertices, indices] = makeBox();
    std::vector<ow::gfx::SdfMeshInstance> instances;
    instances.push_back(ow::gfx::SdfMeshInstance{vertices, indices, glm::mat4(1.0f), albedo});
    const ow::gfx::SdfVolume volume =
        ow::gfx::buildSceneSdf(instances, glm::vec3(kSdfMin),
                               glm::vec3(kSdfMin + kSdfSize), kSdfResolution);
    ow::rhi::TextureDesc desc{};
    desc.size_ = {kSdfResolution, kSdfResolution};
    desc.format_ = ow::rhi::TextureFormat::Rgba32Float;
    desc.pixels_ = std::as_bytes(std::span(volume.pixels_));
    desc.volume_ = true;
    desc.depth_ = kSdfResolution;
    desc.generateMipmaps_ = false;
    return std::make_shared<ow::gfx::Texture>(device.createTexture(desc));
}

} // namespace

int main() {
    using namespace ow;
    try {
        gfx::Platform platform;
        gfx::Window window("OW SDF Reflection 测试", 128, 128);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = false,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        auto sphere = gfx::Mesh::createSphere(*device, 0.7f);
        auto material = std::make_shared<gfx::Material>();
        material->shading_ = gfx::ShadingModel::Pbr;
        material->base_color_ = glm::vec3(0.02f);
        material->metallic_ = 1.0f;
        material->roughness_ = 0.05f;
        material->reflectivity_ = 1.0f;

        scene::Scene scene;
        const auto ball = scene.createEntity();
        scene.getEntity(ball)->transform().position_ = glm::vec3(0.0f, 1.0f, 0.0f);
        scene.getEntity(ball)->add<gfx::MeshComponent>(sphere, material, "sphere", "metal");

        gfx::Camera camera;
        camera.setPerspective(45.0f, 0.1f, 50.0f);
        camera.setAspectRatio(1.0f);
        camera.setPosition({-3.0f, 3.0f, 6.0f});
        camera.setTarget({0.0f, 0.8f, 0.0f});

        gfx::Renderer renderer(*device, OW_SHADER_DIR);
        renderer.setSunColor({1.0f, 0.95f, 0.9f}, 1.2f);
        renderer.setSunDirection({0.3f, -1.0f, 0.2f});
        renderer.setAmbient({0.15f, 0.15f, 0.15f});

        rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = {128, 128};
        color_desc.format_ = rhi::RenderTargetFormat::Bgra8Srgb;
        const auto color_target = device->createRenderTarget(color_desc);
        rhi::RenderTargetDesc depth_desc{};
        depth_desc.size_ = {128, 128};
        depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
        const auto depth_target = device->createRenderTarget(depth_desc);

        std::vector<std::byte> pixels;
        const auto render_frame = [&]() {
            device->beginFrame();
            rhi::RenderTarget* targets[] = {color_target.get()};
            rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = depth_target.get();
            pass.clear_depth_ = true;
            pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
            renderer.prepareClusterCulling(device->commandList(), scene, camera);
            device->commandList().beginPass(pass);
            (void)renderer.render(device->commandList(), {128, 128}, scene, camera);
            device->commandList().endPass();
            device->endFrame();
            device->waitIdle();
        };

        // 白色 SDF 基线
        renderer.setSceneSdf(makeSdfTexture(*device, glm::vec3(1.0f)), glm::vec3(kSdfMin),
                             glm::vec3(kSdfMin + kSdfSize));
        render_frame();
        device->readTexture(*color_target, pixels);
        const std::vector<std::byte> white_sdf = pixels;

        // 红色 SDF：反射应染红
        renderer.setSceneSdf(makeSdfTexture(*device, glm::vec3(1.0f, 0.0f, 0.0f)),
                             glm::vec3(kSdfMin), glm::vec3(kSdfMin + kSdfSize));
        render_frame();
        device->readTexture(*color_target, pixels);

        std::size_t green_down = 0;
        long green_delta = 0;
        for (std::size_t i = 0; i < pixels.size(); i += 4) {
            const int before = static_cast<int>(white_sdf[i + 1]);
            const int after = static_cast<int>(pixels[i + 1]);
            if (before - after > 6) {
                ++green_down;
            }
            green_delta += after - before;
        }
        check(green_down > 20, "红色 SDF 让球面像素绿色下降");
        check(green_delta < 0, "球面整体反射变红");
        std::printf("反射差异像素=%zu 绿色总差=%ld\n", green_down, green_delta);

        if (g_failures == 0) {
            std::printf("[OK] SDF 镜面反射测试通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[FAIL] 异常：%s\n", error.what());
        return 1;
    }
}
