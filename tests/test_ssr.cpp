// SSR 测试：地面（金属）+ 红色立方体，先渲染上一帧颜色/深度，再执行 SSR；
// 检查地面区域出现命中掩码与反射颜色，首帧无历史时输出全透明，VVL 零错误。
// 运行方式：ctest --test-dir build -R test_ssr --output-on-failure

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
#include "ow/gfx/ssr.hpp"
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
        gfx::Window window("OW SSR 测试", 128, 128);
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

        auto floor_material = std::make_shared<gfx::Material>();
        floor_material->shading_ = gfx::ShadingModel::Pbr;
        floor_material->base_color_ = glm::vec3(0.03f);
        floor_material->metallic_ = 1.0f;
        floor_material->roughness_ = 0.05f;
        floor_material->reflectivity_ = 1.0f;

        auto cube_material = std::make_shared<gfx::Material>();
        cube_material->shading_ = gfx::ShadingModel::Pbr;
        cube_material->base_color_ = glm::vec3(0.9f, 0.1f, 0.04f);
        cube_material->metallic_ = 0.0f;
        cube_material->roughness_ = 0.5f;

        scene::Scene scene;
        const auto floor = scene.createEntity();
        scene.getEntity(floor)->add<gfx::MeshComponent>(
            gfx::Mesh::createPlane(*device, 12.0f), floor_material, "floor", "floor");
        const auto cube = scene.createEntity();
        scene.getEntity(cube)->transform().position_ = glm::vec3(0.0f, 0.5f, 0.0f);
        scene.getEntity(cube)->add<gfx::MeshComponent>(
            gfx::Mesh::createCube(*device), cube_material, "cube", "cube");

        gfx::Camera camera;
        camera.setPerspective(45.0f, 0.1f, 50.0f);
        camera.setAspectRatio(1.0f);
        camera.setPosition({0.0f, 1.5f, 4.5f});
        camera.setTarget({0.0f, 0.4f, 0.0f});

        gfx::Renderer renderer(*device, OW_SHADER_DIR);
        renderer.setSunColor({1.0f, 0.95f, 0.9f}, 1.2f);
        renderer.setSunDirection({0.3f, -1.0f, 0.25f});
        renderer.setAmbient({0.25f, 0.25f, 0.25f});

        const rhi::Extent2D extent{128, 128};
        rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = extent;
        color_desc.format_ = rhi::RenderTargetFormat::Bgra8Srgb;
        const auto scene_color = device->createRenderTarget(color_desc);
        rhi::RenderTargetDesc depth_desc{};
        depth_desc.size_ = extent;
        depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
        const auto scene_depth = device->createRenderTarget(depth_desc);
        gfx::SsrPass ssr(*device, OW_SHADER_DIR, extent,
                         rhi::RenderTargetFormat::Bgra8Srgb);

        const auto render_scene = [&]() {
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
            (void)renderer.render(commands, extent, scene, camera);
            commands.endPass();
            device->endFrame();
            device->waitIdle();
        };
        rhi::RenderTarget* last_reflection = nullptr;
        const auto run_ssr = [&]() {
            device->beginFrame();
            rhi::CommandList& commands = device->commandList();
            auto& reflection = ssr.resolve(commands, *scene_color, *scene_depth);
            last_reflection = &reflection;
            device->endFrame();
            device->waitIdle();
            std::vector<std::byte> pixels;
            device->readTexture(reflection, pixels);
            return pixels;
        };

        render_scene();
        std::vector<std::byte> baseline;
        device->readTexture(*scene_color, baseline);
        ssr.setCurrentView(camera);
        const std::vector<std::byte> reflection = run_ssr();

        // 集成：同一场景启用 SSR 再渲染，PBR 材质应采样到反射（与无 SSR 基线有差异）
        {
            device->beginFrame();
            rhi::CommandList& commands = device->commandList();
            renderer.setSsrTexture(last_reflection);
            rhi::RenderTarget* targets[] = {scene_color.get()};
            rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = scene_depth.get();
            pass.clear_depth_ = true;
            pass.clear_color_enabled_ = true;
            pass.clear_color_ = {.red_ = 0.02f, .green_ = 0.02f, .blue_ = 0.03f, .alpha_ = 1.0f};
            renderer.prepareClusterCulling(commands, scene, camera);
            commands.beginPass(pass);
            (void)renderer.render(commands, extent, scene, camera);
            commands.endPass();
            device->endFrame();
            device->waitIdle();
            std::vector<std::byte> with_ssr;
            device->readTexture(*scene_color, with_ssr);
            std::size_t material_changed = 0;
            if (baseline.size() == with_ssr.size()) {
                for (std::size_t i = 0; i + 3 < baseline.size(); i += 4U) {
                    if (std::abs(static_cast<int>(baseline[i]) -
                                 static_cast<int>(with_ssr[i])) > 2 ||
                        std::abs(static_cast<int>(baseline[i + 1]) -
                                 static_cast<int>(with_ssr[i + 1])) > 2 ||
                        std::abs(static_cast<int>(baseline[i + 2]) -
                                 static_cast<int>(with_ssr[i + 2])) > 2) {
                        ++material_changed;
                    }
                }
            }
            check(material_changed > 0, "PBR 材质采样 SSR 反射");
        }

        std::size_t hit_pixels = 0;
        std::size_t colored_hits = 0;
        for (std::size_t i = 0; i + 3 < reflection.size(); i += 4U) {
            const int alpha = static_cast<int>(reflection[i + 3U]);
            if (alpha > 20) {
                ++hit_pixels;
                if (static_cast<int>(reflection[i]) +
                        static_cast<int>(reflection[i + 1U]) +
                        static_cast<int>(reflection[i + 2U]) >
                    20) {
                    ++colored_hits;
                }
            }
        }
        check(!reflection.empty(), "SSR 输出读回");
        check(hit_pixels > 0, "SSR 在地面区域命中");
        check(colored_hits > 0, "SSR 命中带反射颜色");

        // 无历史（reset）应输出全透明
        ssr.reset();
        const std::vector<std::byte> empty = run_ssr();
        std::size_t nonempty = 0;
        for (std::size_t i = 0; i + 3 < empty.size(); i += 4U) {
            if (static_cast<int>(empty[i + 3U]) > 0) {
                ++nonempty;
            }
        }
        check(nonempty == 0, "无历史时 SSR 输出透明");

        // 跨帧配对：相机 A 渲染的缓冲 + A 的 VP，再在下一帧 resolve
        camera.setPosition({0.2f, 1.4f, 4.3f});
        camera.setTarget({0.0f, 0.4f, 0.0f});
        render_scene();
        ssr.setCurrentView(camera);
        const std::vector<std::byte> cross_frame = run_ssr();
        std::size_t cross_hits = 0;
        for (std::size_t i = 0; i + 3 < cross_frame.size(); i += 4U) {
            if (static_cast<int>(cross_frame[i + 3U]) > 20) {
                ++cross_hits;
            }
        }
        check(cross_hits > 0, "跨帧 prev VP/颜色深度配对命中");

        // 相机移动后重新渲染上一帧，SSR 仍能命中（同帧配对路径）
        camera.setPosition({0.5f, 1.4f, 4.2f});
        camera.setTarget({0.0f, 0.4f, 0.0f});
        render_scene();
        ssr.setCurrentView(camera);
        const std::vector<std::byte> moved = run_ssr();
        std::size_t moved_hits = 0;
        for (std::size_t i = 0; i + 3 < moved.size(); i += 4U) {
            if (static_cast<int>(moved[i + 3U]) > 20) {
                ++moved_hits;
            }
        }
        check(moved_hits > 0, "相机移动后 SSR 仍命中");

        check(device->validationErrorCount() == 0, "SSR 无 Vulkan 验证错误");
        std::printf("[INFO] SSR 命中像素=%zu 有颜色=%zu\n", hit_pixels, colored_hits);

        if (g_failures == 0) {
            std::printf("[OK] SSR 测试通过\n");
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
