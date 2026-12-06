// 粒子渲染测试：400 个重叠的红色 billboard（触发 256→512 实例缓冲扩容），
// 渲染到 128x128 黑底目标，检查中心像素被粒子覆盖；下一帧不提交粒子时恢复黑底。
// 运行方式：ctest --test-dir build -R test_particle_render --output-on-failure

#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

#include "ow/gfx/camera.hpp"
#include "ow/gfx/particles.hpp"
#include "ow/gfx/platform.hpp"
#include "ow/gfx/renderer.hpp"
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
        gfx::Window window("OW Particle 测试", 128, 128);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = false,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }
        renderer_ready = true;

        scene::Scene scene;
        gfx::Camera camera;
        camera.setPerspective(45.0f, 0.1f, 50.0f);
        camera.setAspectRatio(1.0f);
        camera.setPosition({0.0f, 0.0f, 3.0f});
        camera.setTarget({0.0f, 0.0f, 0.0f});

        gfx::Renderer renderer(*device, OW_SHADER_DIR);
        renderer.setSunColor({1.0f, 0.95f, 0.9f}, 1.2f);
        renderer.setSunDirection({0.3f, -1.0f, 0.2f});
        renderer.setAmbient({0.2f, 0.2f, 0.2f});

        rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = {128, 128};
        color_desc.format_ = rhi::RenderTargetFormat::Bgra8Srgb;
        const auto color_target = device->createRenderTarget(color_desc);
        rhi::RenderTargetDesc depth_desc{};
        depth_desc.size_ = {128, 128};
        depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
        const auto depth_target = device->createRenderTarget(depth_desc);

        gfx::ParticleEmitter emitter;
        emitter.position_ = {0.0f, 0.0f, 0.0f};
        emitter.direction_ = {0.0f, 0.0f, 1.0f};
        emitter.emission_rate_ = 4000.0f;
        emitter.lifetime_ = 10.0f;
        emitter.speed_min_ = 0.0f;
        emitter.speed_max_ = 0.0f;
        emitter.gravity_ = glm::vec3(0.0f);
        emitter.size_start_ = 0.8f;
        emitter.size_end_ = 0.8f;
        emitter.color_start_ = {1.0f, 0.0f, 0.0f, 1.0f};
        emitter.color_end_ = {1.0f, 0.0f, 0.0f, 1.0f};
        emitter.max_particles_ = 400;
        emitter.seed_ = 7u;
        gfx::ParticleSystem particles;
        particles.update(0.1f, emitter);
        check(particles.particles().size() == 400, "发射 400 个粒子");

        std::vector<std::byte> pixels;
        const auto render_frame = [&](bool submit_particles) {
            if (submit_particles) {
                renderer.setParticles(particles);
            }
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

        render_frame(true);
        device->readTexture(*color_target, pixels);
        const std::size_t center = (64U * 128U + 64U) * 4U;
        check(pixels.size() >= center + 4U, "颜色目标读回尺寸");
        const int red = static_cast<int>(pixels[center]);
        const int green = static_cast<int>(pixels[center + 1U]);
        const int blue = static_cast<int>(pixels[center + 2U]);
        check(red > 80 && green < 60 && blue < 60, "红色粒子覆盖屏幕中心");

        render_frame(false);
        device->readTexture(*color_target, pixels);
        const int background = static_cast<int>(pixels[center]);
        check(background < 10, "不提交粒子时恢复黑底");

        const gfx::RendererStats stats = renderer.lastStats();
        std::printf("[INFO] 粒子渲染：中心 RGB=%d,%d,%d 背景=%d draw=%u\n", red, green, blue,
                    background, stats.draw_calls_);

        if (g_failures == 0) {
            std::printf("[OK] 粒子渲染测试通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        if (!renderer_ready) {
            std::printf("[SKIP] 渲染环境不可用：%s\n", error.what());
            return 0;
        }
        // 设备就绪后的异常是测试主体失败，不能当成 SKIP
        std::printf("[FAIL] 异常：%s\n", error.what());
        return 1;
    }
}
