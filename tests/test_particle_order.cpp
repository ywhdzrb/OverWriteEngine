// 粒子距离排序测试：远红（alpha 0.8）与近蓝（alpha 0.5）重叠，
// 正确顺序（远先画）中心偏蓝；若顺序错误则偏红。
// 离屏 128x128，读回中心像素断言。

#include <ow/gfx/camera.hpp>
#include <ow/gfx/particles.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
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

} // namespace

int main() {
    using namespace ow;

    gfx::Platform platform;
    gfx::Window window("OW 粒子排序测试", 128, 128);
    const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = false,
        .sample_count_ = 1,
    });
    if (device == nullptr) {
        std::printf("[SKIP] Vulkan 设备创建失败\n");
        return 0;
    }

    gfx::ParticleSystem particles;
    gfx::ParticleEmitter emitter;
    emitter.direction_ = {0.0f, 0.0f, 1.0f};
    emitter.emission_rate_ = 100.0f;
    emitter.lifetime_ = 10.0f;
    emitter.speed_min_ = 0.0f;
    emitter.speed_max_ = 0.0f;
    emitter.gravity_ = glm::vec3(0.0f);
    emitter.size_start_ = 1.0f;
    emitter.size_end_ = 1.0f;
    emitter.max_particles_ = 16;
    // 先生成近蓝、后生成远红：旧实现（按生成顺序绘制）会近先画导致偏红，
    // 新实现按距离排序后仍远先画（偏蓝）
    emitter.position_ = {0.0f, 0.0f, 2.0f};
    emitter.color_start_ = {0.0f, 0.0f, 1.0f, 0.5f};
    emitter.color_end_ = {0.0f, 0.0f, 1.0f, 0.5f};
    particles.update(0.01f, emitter);
    emitter.position_ = {0.0f, 0.0f, -2.0f};
    emitter.color_start_ = {1.0f, 0.0f, 0.0f, 0.8f};
    emitter.color_end_ = {1.0f, 0.0f, 0.0f, 0.8f};
    particles.update(0.01f, emitter);
    if (particles.particles().size() != 2) {
        std::printf("[FAIL] 粒子数量异常：%zu\n", particles.particles().size());
        return 1;
    }

    gfx::Camera camera;
    camera.setPerspective(45.0f, 0.1f, 50.0f);
    camera.setAspectRatio(1.0f);
    camera.setPosition({0.0f, 0.0f, 10.0f});
    camera.setTarget({0.0f, 0.0f, 0.0f});

    scene::Scene scene;
    gfx::Renderer renderer(*device, OW_SHADER_DIR);
    renderer.setAmbient({0.0f, 0.0f, 0.0f});
    renderer.setSunColor({0.0f, 0.0f, 0.0f}, 0.0f);
    renderer.setParticles(particles);

    rhi::RenderTargetDesc color_desc{};
    color_desc.size_ = {128, 128};
    color_desc.format_ = rhi::RenderTargetFormat::Bgra8Srgb;
    const auto color_target = device->createRenderTarget(color_desc);
    rhi::RenderTargetDesc depth_desc{};
    depth_desc.size_ = {128, 128};
    depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
    const auto depth_target = device->createRenderTarget(depth_desc);

    (void)device->beginFrame();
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

    std::vector<std::byte> pixels;
    device->readTexture(*color_target, pixels);
    const std::size_t center = (64U * 128U + 64U) * 4U;
    const int red = std::to_integer<int>(pixels[center]);
    const int blue = std::to_integer<int>(pixels[center + 2U]);
    std::printf("[INFO] 粒子排序中心 R=%d B=%d\n", red, blue);
    check(red > 20 && blue > 20, "两个粒子都参与混合");
    check(blue > red + 10, "远红先画、近蓝后画（按距离排序）");

    if (g_failures == 0) {
        std::printf("[OK] 粒子距离排序：远先近后\n");
        return 0;
    }
    return 1;
}
