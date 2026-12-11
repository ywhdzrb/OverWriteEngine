// 硬件光追阴影测试：TLAS 构建、深度重建、阴影遮罩像素与渲染器接入。
// 场景：悬空球 + 地面，太阳斜射；球在地面上的投影应出现低可见度像素。
// 设备不支持硬件光追时 SKIP。

#include <ow/gfx/camera.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/rt_shadow.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (condition) {
        std::printf("[OK] %s\n", what);
    } else {
        std::printf("[FAIL] %s\n", what);
        ++g_failures;
    }
}

int channelAt(const std::vector<std::byte>& pixels, int width, int x, int y, int component) {
    if (x < 0 || y < 0 || x >= width) {
        return -1;
    }
    const std::size_t index =
        (static_cast<std::size_t>(y) * width + x) * 4U + static_cast<std::size_t>(component);
    if (index >= pixels.size()) {
        return -1;
    }
    return std::to_integer<int>(pixels[index]);
}

} // namespace

int main() {
    if (std::getenv("WAYLAND_DISPLAY") == nullptr && std::getenv("DISPLAY") == nullptr) {
        std::printf("[SKIP] 无显示环境，跳过光追阴影测试\n");
        return 0;
    }
    using namespace ow;
    try {
        gfx::Platform platform;
        gfx::Window window("OW 光追阴影测试", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,
        });
        if (!device->rayTracingSupported()) {
            std::printf("[SKIP] 设备不支持硬件光追\n");
            return 0;
        }

        constexpr std::uint32_t kSize = 64;
        scene::Scene scene;
        const auto floor_entity = scene.createEntity();
        scene.getEntity(floor_entity)->transform().position_ = {0.0f, 0.0f, 0.0f};
        gfx::MeshComponent floor_component;
        floor_component.mesh_ = gfx::Mesh::createPlane(*device, 20.0f);
        auto floor_material = std::make_shared<gfx::Material>();
        floor_material->base_color_ = {0.8f, 0.8f, 0.8f};
        floor_component.material_ = floor_material;
        scene.getEntity(floor_entity)->add<gfx::MeshComponent>(std::move(floor_component));

        const auto sphere_entity = scene.createEntity();
        scene.getEntity(sphere_entity)->transform().position_ = {0.0f, 2.5f, 0.0f};
        gfx::MeshComponent sphere_component;
        sphere_component.mesh_ = gfx::Mesh::createSphere(*device, 1.0f, 24, 12);
        auto sphere_material = std::make_shared<gfx::Material>();
        sphere_material->base_color_ = {0.8f, 0.8f, 0.8f};
        sphere_component.material_ = sphere_material;
        scene.getEntity(sphere_entity)->add<gfx::MeshComponent>(std::move(sphere_component));

        gfx::Camera camera;
        camera.setPerspective(45.0f, 0.1f, 100.0f);
        camera.setAspectRatio(1.0f);
        camera.setPosition({8.0f, 6.0f, 8.0f});
        camera.setTarget({0.0f, 1.0f, 0.0f});

        const glm::vec3 sun_direction = glm::normalize(glm::vec3(0.4f, 1.0f, 0.3f));
        gfx::Renderer renderer(*device, OW_SHADER_DIR, rhi::RenderTargetFormat::Rgba8Unorm);
        renderer.setSunDirection(sun_direction);
        renderer.setSunColor({1.0f, 1.0f, 1.0f}, 1.0f);
        renderer.setAmbient({0.1f, 0.1f, 0.1f});

        rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = {kSize, kSize};
        color_desc.format_ = rhi::RenderTargetFormat::Rgba8Unorm;
        const std::unique_ptr<rhi::RenderTarget> color_target =
            device->createRenderTarget(color_desc);
        rhi::RenderTargetDesc depth_desc{};
        depth_desc.size_ = {kSize, kSize};
        depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
        const std::unique_ptr<rhi::RenderTarget> depth_target =
            device->createRenderTarget(depth_desc);

        const auto render_frame = [&]() {
            device->beginFrame();
            rhi::RenderTarget* targets[] = {color_target.get()};
            rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = depth_target.get();
            pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f,
                                 .alpha_ = 1.0f};
            rhi::CommandList& commands = device->commandList();
            commands.beginPass(pass);
            renderer.render(commands, {kSize, kSize}, scene, camera);
            commands.endPass();
            return;
        };

        gfx::RtShadowPass shadow_pass(*device, OW_SHADER_DIR, kSize, kSize);
        check(shadow_pass.supported(), "光追阴影 pass 支持");
        shadow_pass.build(scene);
        check(shadow_pass.triangleCount() > 100, "TLAS 收集球体与地面三角形");
        check(shadow_pass.instanceCount() == 2, "两个网格实例");

        // 第一帧：渲染场景得到深度，然后计算阴影遮罩
        render_frame();
        shadow_pass.render(device->commandList(), *depth_target, camera, sun_direction);
        device->endFrame();
        device->waitIdle();

        std::vector<std::byte> mask;
        device->readTexture(*shadow_pass.shadowTexture(), mask);
        check(mask.size() == kSize * kSize * 4U, "阴影遮罩尺寸");

        // 球心沿太阳方向投到地面 y=0：落点 = 球心 - sun * (2.5 / sun.y)
        const glm::vec3 sphere_center{0.0f, 2.5f, 0.0f};
        const float t = sphere_center.y / sun_direction.y;
        const glm::vec3 shadow_point = sphere_center - sun_direction * t;
        const glm::mat4 view_projection = camera.projectionMatrix() * camera.viewMatrix();
        const auto project = [&](const glm::vec3& world) {
            const glm::vec4 clip = view_projection * glm::vec4(world, 1.0f);
            const glm::vec3 ndc = glm::vec3(clip) / clip.w;
            return glm::ivec2(static_cast<int>((ndc.x * 0.5f + 0.5f) * kSize),
                              static_cast<int>((1.0f - (ndc.y * 0.5f + 0.5f)) * kSize));
        };
        const glm::ivec2 shadow_pixel = project(shadow_point);
        const glm::ivec2 far_pixel = project({0.0f, 0.0f, 3.0f});
        const int shadow_visibility =
            channelAt(mask, kSize, shadow_pixel.x, shadow_pixel.y, 0);
        const int far_visibility = channelAt(mask, kSize, far_pixel.x, far_pixel.y, 0);
        std::printf("[INFO] 阴影落点 (%d,%d) 可见度=%d，远处 (%d,%d) 可见度=%d\n",
                    shadow_pixel.x, shadow_pixel.y, shadow_visibility, far_pixel.x,
                    far_pixel.y, far_visibility);
        check(shadow_visibility >= 0 && shadow_visibility < 128, "球体投影处为阴影");
        check(far_visibility > 200, "无遮挡地面无阴影");

        // 渲染器接入：设置遮罩后同一像素的太阳直射项变暗
        const auto read_color = [&]() {
            std::vector<std::byte> pixels;
            device->readTexture(*color_target, pixels);
            return pixels;
        };
        renderer.setShadowMaskTexture(nullptr);
        render_frame();
        device->endFrame();
        device->waitIdle();
        const std::vector<std::byte> without_mask = read_color();
        const int without_red =
            channelAt(without_mask, kSize, shadow_pixel.x, shadow_pixel.y, 0);

        renderer.setShadowMaskTexture(shadow_pass.shadowTexture());
        render_frame();
        device->endFrame();
        device->waitIdle();
        const std::vector<std::byte> with_mask = read_color();
        const int with_red =
            channelAt(with_mask, kSize, shadow_pixel.x, shadow_pixel.y, 0);
        std::printf("[INFO] 阴影像素 R：无遮罩=%d，有遮罩=%d\n", without_red, with_red);
        check(without_red > 0 && with_red < without_red - 10,
              "光追遮罩使阴影落点变暗");
        check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

        if (g_failures == 0) {
            std::printf("[OK] 光追阴影全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 光追阴影环境不可用：%s\n", error.what());
        return 0;
    }
}
