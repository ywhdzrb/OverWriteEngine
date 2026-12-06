// TAA 测试：12 帧 Halton 抖动、同 jitter 历史混合对比、运动重投影、reset/resize、
// 投影随 jitter 改变与 Vulkan 验证层零错误。
// 运行方式：ctest --test-dir build -R test_taa --output-on-failure

#include <cstdint>
#include <cstdio>
#include <cmath>
#include <memory>
#include <vector>

#include <glm/glm.hpp>

#include "ow/gfx/camera.hpp"
#include "ow/gfx/material.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/gfx/mesh_component.hpp"
#include "ow/gfx/platform.hpp"
#include "ow/gfx/renderer.hpp"
#include "ow/gfx/taa.hpp"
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

} // namespace

int main() {
    using namespace ow;
    bool renderer_ready = false;
    try {
        gfx::Platform platform;
        gfx::Window window("OW TAA 测试", 128, 128);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }
        renderer_ready = true;

        const auto cube = gfx::Mesh::createCube(*device);
        auto material = std::make_shared<gfx::Material>();
        material->shading_ = gfx::ShadingModel::Lambert;
        material->base_color_ = glm::vec3(0.85f, 0.22f, 0.1f);

        scene::Scene scene;
        const auto entity = scene.createEntity();
        scene.getEntity(entity)->transform().position_ = glm::vec3(0.0f);
        scene.getEntity(entity)->add<gfx::MeshComponent>(cube, material, "cube", "red");

        gfx::Camera camera;
        camera.setPerspective(45.0f, 0.1f, 50.0f);
        camera.setAspectRatio(1.0f);
        camera.setPosition({0.0f, 0.0f, 3.0f});
        camera.setTarget({0.0f, 0.0f, 0.0f});

        gfx::Renderer renderer(*device, OW_SHADER_DIR);
        renderer.setSunColor({1.0f, 0.95f, 0.9f}, 1.2f);
        renderer.setSunDirection({0.3f, -1.0f, 0.25f});
        renderer.setAmbient({0.3f, 0.3f, 0.3f});

        const rhi::Extent2D extent{128, 128};
        rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = extent;
        color_desc.format_ = device->swapchainFormat();
        auto scene_color = device->createRenderTarget(color_desc);
        rhi::RenderTargetDesc depth_desc{};
        depth_desc.size_ = extent;
        depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
        auto scene_depth = device->createRenderTarget(depth_desc);
        rhi::Extent2D render_extent = extent;
        gfx::TaaPass taa(*device, OW_SHADER_DIR, extent, device->swapchainFormat());

        // 投影矩阵必须随抖动变化（否则 TAA 只是历史模糊）
        const glm::mat4 projection_before = camera.projectionMatrix();
        taa.beginFrame(camera);
        const glm::mat4 projection_after = camera.projectionMatrix();
        check(std::abs(projection_after[2][0] - projection_before[2][0]) > 1e-7f ||
                  std::abs(projection_after[2][1] - projection_before[2][1]) > 1e-7f,
              "相机投影随 jitter 改变");
        camera.setJitter(glm::vec2(0.0f));

        std::vector<glm::vec2> jitters;
        const auto render_frame = [&](bool advance_jitter) {
            if (advance_jitter) {
                taa.beginFrame(camera);
                jitters.push_back(taa.jitterNdc());
            }
            device->beginFrame();
            rhi::CommandList& commands = device->commandList();
            rhi::RenderTarget* targets[] = {scene_color.get()};
            rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = scene_depth.get();
            pass.clear_depth_ = true;
            pass.clear_color_enabled_ = true;
            pass.clear_color_ = {.red_ = 0.02f, .green_ = 0.02f, .blue_ = 0.03f, .alpha_ = 1.0f};
            renderer.prepareClusterCulling(commands, scene, camera);
            commands.beginPass(pass);
            (void)renderer.render(commands, render_extent, scene, camera);
            commands.endPass();
            (void)taa.resolve(commands, *scene_color, *scene_depth, camera);
            device->endFrame();
            device->waitIdle();
        };

        for (int frame = 0; frame < 12; ++frame) {
            render_frame(true);
        }
        check(jitters.size() == 12, "TAA 帧数");
        bool jitter_changes = false;
        for (std::size_t i = 1; i < jitters.size(); ++i) {
            jitter_changes = jitter_changes ||
                             glm::length(jitters[i] - jitters[i - 1]) > 1e-6f;
        }
        check(jitter_changes, "Halton 抖动逐帧变化");
        bool jitter_nonzero = false;
        for (const auto& jitter : jitters) {
            jitter_nonzero = jitter_nonzero || glm::length(jitter) > 1e-6f;
        }
        check(jitter_nonzero, "抖动非零");

        std::vector<std::byte> pixels;
        device->readTexture(taa.result(), pixels);
        const std::size_t center = (64U * 128U + 64U) * 4U;
        check(pixels.size() >= center + 4U, "TAA 输出读回尺寸");
        const int red = static_cast<int>(pixels[center]);
        const int green = static_cast<int>(pixels[center + 1U]);
        const int blue = static_cast<int>(pixels[center + 2U]);
        check(red > 30 && red > green && red > blue, "TAA 输出中心为红色立方体");
        std::printf("[INFO] TAA 中心 RGB=%d,%d,%d 抖动(%f,%f)\n", red, green, blue,
                    jitters.back().x, jitters.back().y);

        // 真正验证历史混合：保存累积输出，reset 后用相同 jitter 只渲染当前帧。
        // 如果 TAA 永远输出当前帧（params.x 恒 0 / 历史被绕过），两者应完全相同。
        const std::vector<std::byte> accumulated = pixels;
        const glm::vec2 final_jitter = taa.jitterNdc();
        taa.reset();
        camera.setJitter(final_jitter);
        render_frame(false);
        device->readTexture(taa.result(), pixels);
        std::size_t history_changed = 0;
        if (pixels.size() == accumulated.size()) {
            for (std::size_t i = 0; i + 3 < pixels.size(); i += 4U) {
                if (std::abs(static_cast<int>(pixels[i]) -
                             static_cast<int>(accumulated[i])) > 1 ||
                    std::abs(static_cast<int>(pixels[i + 1]) -
                             static_cast<int>(accumulated[i + 1])) > 1) {
                    ++history_changed;
                }
            }
        }
        check(history_changed > 0, "TAA 历史累积参与混合");

        // 相机持续运动、不 reset：验证运动重投影路径，并确认中心仍是立方体
        for (int frame = 0; frame < 4; ++frame) {
            camera.setPosition({1.2f + 0.08f * static_cast<float>(frame), 1.2f, 3.0f});
            camera.setTarget({0.0f, 0.0f, 0.0f});
            render_frame(true);
        }
        device->readTexture(taa.result(), pixels);
        check(pixels.size() >= center + 4U, "相机运动重投影输出有效");
        check(static_cast<int>(pixels[center]) > 30 &&
                  static_cast<int>(pixels[center]) > static_cast<int>(pixels[center + 1U]),
              "运动后中心仍为立方体");

        // reset 后首帧走当前颜色路径
        taa.reset();
        camera.setPosition({1.2f, 1.2f, 3.0f});
        camera.setTarget({0.0f, 0.0f, 0.0f});
        render_frame(true);
        device->readTexture(taa.result(), pixels);
        check(pixels.size() >= center + 4U, "reset 后输出有效");
        check(static_cast<int>(pixels[center]) > 30, "reset 后中心仍为立方体");

        // resize：场景目标与 TAA 一起重建到 64x64
        taa.resize({64, 64});
        render_extent = {64, 64};
        color_desc.size_ = render_extent;
        scene_color = device->createRenderTarget(color_desc);
        depth_desc.size_ = render_extent;
        scene_depth = device->createRenderTarget(depth_desc);
        render_frame(true);
        device->readTexture(taa.result(), pixels);
        check(pixels.size() == 64U * 64U * 4U, "TAA resize 场景与输出均为 64x64");
        const std::size_t center64 = (32U * 64U + 32U) * 4U;
        check(pixels.size() > center64 + 4U && static_cast<int>(pixels[center64]) > 20,
              "resize 后中心仍为立方体");

        check(device->validationErrorCount() == 0, "TAA 无 Vulkan 验证错误");

        if (g_failures == 0) {
            std::printf("[OK] TAA 测试通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        if (!renderer_ready) {
            std::printf("[SKIP] 渲染环境不可用：%s\n", error.what());
            return 0;
        }
        std::printf("[FAIL] 异常：%s\n", error.what());
        return 1;
    }
}
