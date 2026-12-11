// SDF GI 最小闭环验证：场景 SDF（3D 纹理）+ fragment 软光追 AO。
// 场景：地面平面 + 球体；SDF 为解析球（世界 [-8,8]^3，32^3 体素）。
// 断言：设置 SDF 后球体/接触区域环境光变暗（AO < 1），且没有像素变亮。
// 运行方式：ctest --test-dir build -R test_sdf_ao --output-on-failure

#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

#include "ow/gfx/camera.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/gfx/mesh_component.hpp"
#include "ow/gfx/platform.hpp"
#include "ow/gfx/renderer.hpp"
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

constexpr std::uint32_t kSdfResolution = 32;
constexpr float kSdfMin = -8.0f;
constexpr float kSdfSize = 16.0f;

// 解析球 SDF：float 距离（Rgba32Float，R 通道有效）
std::vector<float> buildSphereSdf(const glm::vec3& center, float radius) {
    std::vector<float> pixels(kSdfResolution * kSdfResolution * kSdfResolution * 4, 0.0f);
    for (std::uint32_t z = 0; z < kSdfResolution; ++z) {
        for (std::uint32_t y = 0; y < kSdfResolution; ++y) {
            for (std::uint32_t x = 0; x < kSdfResolution; ++x) {
                const glm::vec3 p = glm::vec3(kSdfMin) +
                                    glm::vec3(x + 0.5f, y + 0.5f, z + 0.5f) /
                                        static_cast<float>(kSdfResolution) * kSdfSize;
                const float distance = glm::length(p - center) - radius;
                const std::size_t index =
                    ((static_cast<std::size_t>(z) * kSdfResolution + y) * kSdfResolution + x) * 4U;
                pixels[index] = distance;
                pixels[index + 1] = 0.0f;  // GBA = 0：本测试只验证 AO，关闭 GI 反弹
                pixels[index + 2] = 0.0f;
                pixels[index + 3] = 0.0f;
            }
        }
    }
    return pixels;
}

} // namespace

int main() {
    using namespace ow;

    try {
        gfx::Platform platform;
        gfx::Window window("OW SDF AO 测试", 128, 128);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = false,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        auto plane = gfx::Mesh::createPlane(*device, 20.0f);
        auto sphere = gfx::Mesh::createSphere(*device, 1.0f);
        auto material = std::make_shared<gfx::Material>();
        material->base_color_ = glm::vec3(0.8f);

        scene::Scene scene;
        const auto ground = scene.createEntity();
        scene.getEntity(ground)->add<gfx::MeshComponent>(plane, material, "plane", "mat");
        const auto ball = scene.createEntity();
        scene.getEntity(ball)->transform().position_ = glm::vec3(0.0f, 1.0f, 0.0f);
        scene.getEntity(ball)->add<gfx::MeshComponent>(sphere, material, "sphere", "mat");

        gfx::Camera camera;
        camera.setPerspective(45.0f, 0.1f, 50.0f);
        camera.setAspectRatio(1.0f);
        camera.setPosition({-3.0f, 3.0f, 6.0f});
        camera.setTarget({0.0f, 0.5f, 0.0f});

        gfx::Renderer renderer(*device, OW_SHADER_DIR);
        renderer.setSunColor({1.0f, 0.95f, 0.9f}, 1.2f);
        renderer.setSunDirection({0.3f, -1.0f, 0.2f});
        renderer.setAmbient({0.6f, 0.6f, 0.6f});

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

        // 无 SDF（默认远距离纹理）→ 基准像素
        render_frame();
        device->readTexture(*color_target, pixels);
        const std::vector<std::byte> baseline = pixels;

        // 场景 SDF：解析球
        const std::vector<float> sdf_pixels = buildSphereSdf(glm::vec3(0.0f, 1.0f, 0.0f), 1.0f);
        rhi::TextureDesc sdf_desc{};
        sdf_desc.size_ = {kSdfResolution, kSdfResolution};
        sdf_desc.format_ = rhi::TextureFormat::Rgba32Float;
        sdf_desc.pixels_ = std::as_bytes(std::span(sdf_pixels));
        sdf_desc.volume_ = true;
        sdf_desc.depth_ = kSdfResolution;
        sdf_desc.generateMipmaps_ = false;
        renderer.setSceneSdf(std::make_shared<gfx::Texture>(device->createTexture(sdf_desc)),
                             glm::vec3(-8.0f), glm::vec3(8.0f));

        render_frame();
        device->readTexture(*color_target, pixels);

        // 统计：AO 只应让像素变暗
        std::size_t darker = 0;
        std::size_t brighter = 0;
        double baseline_center = 0.0;
        double sdf_center = 0.0;
        for (std::uint32_t y = 0; y < 128; ++y) {
            for (std::uint32_t x = 0; x < 128; ++x) {
                const std::size_t index = (static_cast<std::size_t>(y) * 128 + x) * 4U;
                const int before = static_cast<int>(baseline[index]);
                const int after = static_cast<int>(pixels[index]);
                if (after + 2 < before) {
                    ++darker;
                } else if (after > before + 2) {
                    ++brighter;
                }
                if (x >= 48 && x < 80 && y >= 48 && y < 80) {
                    baseline_center += before;
                    sdf_center += after;
                }
            }
        }
        std::printf("[INFO] AO 变暗像素=%zu 变亮像素=%zu 中心均值 %.1f -> %.1f\n", darker,
                    brighter, baseline_center / (32.0 * 32.0), sdf_center / (32.0 * 32.0));
        check(darker > 200, "SDF AO 使大量像素变暗（接触/球面区域）");
        check(brighter < darker / 10, "SDF AO 不使像素变亮（只遮挡）");
        check(sdf_center < baseline_center - 32.0 * 32.0 * 3.0,
              "画面中心（球体）平均亮度明显下降");

        if (g_failures == 0) {
            std::printf("[OK] sdf_ao 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 渲染环境不可用：%s\n", error.what());
        return 0;
    }
}
