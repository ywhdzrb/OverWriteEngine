// 深度缓冲软粒子测试：粒子在遮挡物前方 0.3m，开启上一帧深度纹理后
// 粒子按 (scene_view - particle_view) / 0.5 淡出，像素比关闭时暗。
// 遮挡物区域（无粒子）保持不变。离屏 128x128。

#include <ow/gfx/camera.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/particles.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/texture.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>

#include <cstddef>
#include <cstdio>
#include <memory>
#include <vector>

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建"
#endif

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

int pixelBrightness(const std::vector<std::byte>& pixels, int x, int y, int width) {
    const std::size_t index =
        (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
         static_cast<std::size_t>(x)) * 4U;
    if (index + 3U >= pixels.size()) {
        return 0;
    }
    return (std::to_integer<int>(pixels[index]) +
            std::to_integer<int>(pixels[index + 1U]) +
            std::to_integer<int>(pixels[index + 2U])) /
           3;
}

} // namespace

int main() {
    using namespace ow;

    gfx::Platform platform;
    gfx::Window window("OW 深度软粒子测试", 128, 128);
    const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = true,
        .sample_count_ = 1,
    });
    if (device == nullptr) {
        std::printf("[SKIP] Vulkan 设备创建失败\n");
        return 0;
    }

    constexpr std::uint32_t kSize = 128;

    // 遮挡物：面向相机的 4x4 quad（z=0）
    std::vector<gfx::Vertex> quad_vertices(4);
    const glm::vec3 positions[4] = {
        {-2.0f, -2.0f, 0.0f}, {2.0f, -2.0f, 0.0f},
        {2.0f, 2.0f, 0.0f},   {-2.0f, 2.0f, 0.0f},
    };
    for (std::size_t i = 0; i < quad_vertices.size(); ++i) {
        quad_vertices[i].position_ = positions[i];
        quad_vertices[i].normal_ = {0.0f, 0.0f, 1.0f};
        quad_vertices[i].uv_ = {0.0f, 0.0f};
    }
    const std::vector<std::uint32_t> quad_indices = {0, 1, 2, 0, 2, 3};
    const auto quad = std::make_shared<gfx::Mesh>(*device, quad_vertices, quad_indices);

    scene::Scene scene;
    const auto wall = scene.createEntity();
    scene.getEntity(wall)->transform().position_ = {0.0f, 0.0f, 0.0f};
    auto wall_material = std::make_shared<gfx::Material>();
    wall_material->base_color_ = {0.2f, 0.2f, 0.2f};
    scene.getEntity(wall)->add<gfx::MeshComponent>(quad, wall_material, "quad", "wall");
    scene.collect();

    gfx::Camera camera;
    camera.setPerspective(45.0f, 0.1f, 50.0f);
    camera.setAspectRatio(1.0f);
    camera.setPosition({0.0f, 0.0f, 5.0f});
    camera.setTarget({0.0f, 0.0f, 0.0f});

    gfx::ParticleSystem particles;
    gfx::ParticleEmitter emitter;
    emitter.direction_ = {0.0f, 0.0f, 1.0f};
    emitter.emission_rate_ = 100.0f;
    emitter.lifetime_ = 10.0f;
    emitter.speed_min_ = 0.0f;
    emitter.speed_max_ = 0.0f;
    emitter.gravity_ = glm::vec3(0.0f);
    emitter.size_start_ = 0.5f;
    emitter.size_end_ = 0.5f;
    emitter.color_start_ = {1.0f, 1.0f, 1.0f, 1.0f};
    emitter.color_end_ = {1.0f, 1.0f, 1.0f, 1.0f};
    emitter.position_ = {0.0f, 0.0f, 0.3f};  // 遮挡物前方 0.3m
    particles.update(0.01f, emitter);
    if (particles.particles().size() != 1) {
        std::printf("[FAIL] 粒子数量异常：%zu\n", particles.particles().size());
        return 1;
    }

    gfx::Renderer renderer(*device, OW_SHADER_DIR);
    renderer.setAmbient({0.2f, 0.2f, 0.2f});
    renderer.setSunColor({0.0f, 0.0f, 0.0f}, 0.0f);

    rhi::RenderTargetDesc color_desc{};
    color_desc.size_ = {kSize, kSize};
    color_desc.format_ = rhi::RenderTargetFormat::Bgra8Srgb;
    const auto color_target = device->createRenderTarget(color_desc);
    rhi::RenderTargetDesc depth_desc{};
    depth_desc.size_ = {kSize, kSize};
    depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
    const auto depth_scene = device->createRenderTarget(depth_desc);
    const auto depth_frame = device->createRenderTarget(depth_desc);

    // 渲染一帧：可选粒子与可选深度纹理（depth_target 每帧清空）
    const auto render_frame = [&](rhi::RenderTarget& depth_target,
                                  bool with_particles) {
        if (with_particles) {
            renderer.setParticles(particles);
        }
        device->beginFrame();
        rhi::RenderTarget* targets[] = {color_target.get()};
        rhi::RenderPassDesc pass{};
        pass.color_targets_ = targets;
        pass.depth_target_ = &depth_target;
        pass.clear_depth_ = true;
        pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
        rhi::CommandList& commands = device->commandList();
        commands.beginPass(pass);
        renderer.render(commands, {kSize, kSize}, scene, camera);
        commands.endPass();
        device->endFrame();
        device->waitIdle();
    };

    // 第一帧：只有遮挡物，产生「上一帧深度」
    render_frame(*depth_scene, /*with_particles=*/false);

    // 第二帧：粒子可见（无深度纹理）
    renderer.setParticleDepthTexture(nullptr);
    render_frame(*depth_frame, /*with_particles=*/true);
    std::vector<std::byte> pixels;
    device->readTexture(*color_target, pixels);
    const int center_plain = pixelBrightness(pixels, kSize / 2, kSize / 2, kSize);
    const int corner_plain = pixelBrightness(pixels, 8, 8, kSize);

    // 第三帧：粒子按上一帧深度淡出
    renderer.setParticleDepthTexture(depth_scene.get());
    render_frame(*depth_frame, /*with_particles=*/true);
    device->readTexture(*color_target, pixels);
    const int center_soft = pixelBrightness(pixels, kSize / 2, kSize / 2, kSize);
    const int corner_soft = pixelBrightness(pixels, 8, 8, kSize);

    std::printf("[INFO] 深度软粒子：中心 %d -> %d，角落 %d -> %d\n", center_plain,
                center_soft, corner_plain, corner_soft);
    check(center_plain > 200, "无深度纹理时粒子完全可见");
    check(center_soft < center_plain - 30, "深度纹理使粒子在遮挡物前淡出");
    check(corner_plain == corner_soft, "遮挡物区域像素不受粒子淡出影响");
    check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

    if (g_failures == 0) {
        std::printf("[OK] 深度缓冲软粒子全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
