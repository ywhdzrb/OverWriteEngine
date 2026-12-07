// 软粒子 GPU 测试：粒子片元接近场景 SDF 表面时按距离淡出。
// 一个粒子贴近平面 SDF，另一个远离；设置 SDF 后近处变暗、远处不变。
// 离屏 128x128，读回像素断言。

#include <ow/gfx/camera.hpp>
#include <ow/gfx/mesh.hpp>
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
#include <cstring>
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

int pixelBrightness(const std::vector<std::byte>& pixels, float world_x, float world_y,
                    const glm::mat4& view_projection) {
    const glm::vec4 clip = view_projection * glm::vec4(world_x, world_y, 0.0f, 1.0f);
    if (clip.w == 0.0f) {
        return 0;
    }
    const glm::vec3 ndc = glm::vec3(clip) / clip.w;
    const int x = static_cast<int>((ndc.x * 0.5f + 0.5f) * 128.0f);
    const int y = static_cast<int>((0.5f + ndc.y * 0.5f) * 128.0f);
    if (x < 0 || y < 0 || x >= 128 || y >= 128) {
        return 0;
    }
    const std::size_t index =
        (static_cast<std::size_t>(y) * 128U + static_cast<std::size_t>(x)) * 4U;
    return (std::to_integer<int>(pixels[index]) +
            std::to_integer<int>(pixels[index + 1U]) +
            std::to_integer<int>(pixels[index + 2U])) /
           3;
}

} // namespace

int main() {
    using namespace ow;

    gfx::Platform platform;
    gfx::Window window("OW 软粒子测试", 128, 128);
    const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = false,
        .sample_count_ = 1,
    });
    if (device == nullptr) {
        std::printf("[SKIP] Vulkan 设备创建失败\n");
        return 0;
    }

    // 平面 y=0 的 SDF：R = 世界 y，其余通道 0
    constexpr std::uint32_t kSdfResolution = 32;
    std::vector<float> sdf_pixels(kSdfResolution * kSdfResolution * kSdfResolution * 4U, 0.0f);
    for (std::uint32_t z = 0; z < kSdfResolution; ++z) {
        for (std::uint32_t y = 0; y < kSdfResolution; ++y) {
            for (std::uint32_t x = 0; x < kSdfResolution; ++x) {
                const float world_y =
                    (static_cast<float>(y) + 0.5f) / kSdfResolution * 10.0f - 5.0f;
                const std::size_t index =
                    ((static_cast<std::size_t>(z) * kSdfResolution + y) * kSdfResolution + x) *
                    4U;
                sdf_pixels[index] = world_y;
            }
        }
    }
    rhi::TextureDesc sdf_desc{};
    sdf_desc.size_ = {kSdfResolution, kSdfResolution};
    sdf_desc.depth_ = kSdfResolution;
    sdf_desc.volume_ = true;
    sdf_desc.format_ = rhi::TextureFormat::Rgba32Float;
    sdf_desc.pixels_ = std::as_bytes(std::span(sdf_pixels));
    sdf_desc.generateMipmaps_ = false;
    const auto sdf_texture = std::make_shared<gfx::Texture>(device->createTexture(sdf_desc));

    gfx::ParticleSystem particles;
    gfx::ParticleEmitter emitter;
    emitter.direction_ = {0.0f, 0.0f, 1.0f};
    emitter.emission_rate_ = 100.0f;
    emitter.lifetime_ = 10.0f;
    emitter.speed_min_ = 0.0f;
    emitter.speed_max_ = 0.0f;
    emitter.gravity_ = glm::vec3(0.0f);
    emitter.size_start_ = 0.35f;
    emitter.size_end_ = 0.35f;
    emitter.color_start_ = {1.0f, 1.0f, 1.0f, 1.0f};
    emitter.color_end_ = {1.0f, 1.0f, 1.0f, 1.0f};
    emitter.position_ = {0.0f, 0.1f, 0.0f};
    particles.update(0.01f, emitter);  // 近处粒子
    emitter.position_ = {0.0f, 2.0f, 0.0f};
    particles.update(0.01f, emitter);  // 远处粒子
    if (particles.particles().size() != 2) {
        std::printf("[FAIL] 粒子数量异常：%zu\n", particles.particles().size());
        return 1;
    }

    gfx::Camera camera;
    camera.setPerspective(45.0f, 0.1f, 50.0f);
    camera.setAspectRatio(1.0f);
    camera.setPosition({0.0f, 1.0f, 10.0f});
    camera.setTarget({0.0f, 1.0f, 0.0f});

    scene::Scene scene;
    gfx::Renderer renderer(*device, OW_SHADER_DIR);
    renderer.setAmbient({0.0f, 0.0f, 0.0f});
    renderer.setSunColor({0.0f, 0.0f, 0.0f}, 0.0f);

    rhi::RenderTargetDesc color_desc{};
    color_desc.size_ = {128, 128};
    color_desc.format_ = rhi::RenderTargetFormat::Bgra8Srgb;
    const auto color_target = device->createRenderTarget(color_desc);
    rhi::RenderTargetDesc depth_desc{};
    depth_desc.size_ = {128, 128};
    depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
    const auto depth_target = device->createRenderTarget(depth_desc);

    const auto render_frame = [&](bool with_sdf) {
        if (with_sdf) {
            renderer.setSceneSdf(sdf_texture, {-5.0f, -5.0f, -5.0f}, {5.0f, 5.0f, 5.0f});
        }
        renderer.setParticles(particles);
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
    };

    const glm::mat4 view_projection = camera.projectionMatrix() * camera.viewMatrix();

    render_frame(false);
    std::vector<std::byte> pixels;
    device->readTexture(*color_target, pixels);
    const int near_plain = pixelBrightness(pixels, 0.0f, 0.1f, view_projection);
    const int far_plain = pixelBrightness(pixels, 0.0f, 2.0f, view_projection);

    render_frame(true);
    device->readTexture(*color_target, pixels);
    const int near_soft = pixelBrightness(pixels, 0.0f, 0.1f, view_projection);
    const int far_soft = pixelBrightness(pixels, 0.0f, 2.0f, view_projection);

    std::printf("[INFO] 软粒子：near %d->%d far %d->%d\n", near_plain, near_soft, far_plain,
                far_soft);

    check(near_plain > 200 && far_plain > 200, "未设 SDF 时两个粒子都可见");
    check(near_soft < near_plain - 60, "近 SDF 表面的粒子淡出变暗");
    check(far_soft > far_plain - 30, "远离表面的粒子基本不变");

    // setSceneSdf(nullptr)：材质路径回退默认 SDF，不崩溃且正常出图
    {
        renderer.setAmbient({0.5f, 0.5f, 0.5f});
        auto sphere = gfx::Mesh::createSphere(*device, 1.0f);
        auto material = std::make_shared<gfx::Material>();
        material->base_color_ = glm::vec3(0.8f);
        const auto entity = scene.createEntity();
        scene.getEntity(entity)->transform().position_ = {0.0f, 1.0f, 0.0f};
        scene.getEntity(entity)->add<gfx::MeshComponent>(sphere, material, "sphere", "mat");
        renderer.setSceneSdf(nullptr, {-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f});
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
        std::vector<std::byte> material_pixels;
        device->readTexture(*color_target, material_pixels);
        check(pixelBrightness(material_pixels, 0.0f, 1.0f, view_projection) > 20,
              "setSceneSdf(nullptr) 材质渲染正常");
    }

    if (g_failures == 0) {
        std::printf("[OK] 软粒子：SDF 表面淡出生效\n");
        return 0;
    }
    return 1;
}
