// CPU 光追插件测试：BVH 构建、红色球像素、渐进累积、相机变化重置。

#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/packing.hpp>

#include <ow/gfx/camera.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>

#include "raytrace.hpp"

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

struct Pixel {
    int r_ = 0;
    int g_ = 0;
    int b_ = 0;
};

Pixel sample(const std::vector<std::byte>& pixels, int width, int x, int y) {
    const std::size_t index = (static_cast<std::size_t>(y) * width + x) * 4U;
    if (index + 3U >= pixels.size()) {
        return {};
    }
    return {std::to_integer<int>(pixels[index]), std::to_integer<int>(pixels[index + 1U]),
            std::to_integer<int>(pixels[index + 2U])};
}

} // namespace

int main() {
    using namespace ow;

    gfx::Platform platform;
    gfx::Window window("OW 光追测试", 48, 48);
    const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = false,
        .sample_count_ = 1,
    });
    if (device == nullptr) {
        std::printf("[SKIP] Vulkan 设备创建失败\n");
        return 0;
    }

    scene::Scene scene;
    const auto entity = scene.createEntity();
    scene::Entity* object = scene.getEntity(entity);
    gfx::MeshComponent component;
    component.mesh_ = gfx::Mesh::createSphere(*device, 1.0f, 32, 16);
    auto material = std::make_shared<gfx::Material>();
    material->base_color_ = {0.85f, 0.08f, 0.06f};
    component.material_ = material;
    object->add<gfx::MeshComponent>(std::move(component));

    gfx::Camera camera;
    camera.setPerspective(45.0f, 0.1f, 100.0f);
    camera.setAspectRatio(1.0f);
    camera.setPosition({0.0f, 0.0f, 3.0f});
    camera.setTarget({0.0f, 0.0f, 0.0f});

    raytrace::RayTracerDesc desc{};
    desc.width_ = 48;
    desc.height_ = 48;
    desc.max_bounces_ = 2;
    desc.sun_direction_ = {0.4f, 1.0f, 0.3f};
    desc.sun_color_ = {3.0f, 3.0f, 3.0f};
    desc.sky_top_ = {0.02f, 0.03f, 0.05f};
    desc.sky_bottom_ = {0.02f, 0.03f, 0.05f};
    raytrace::RayTracer tracer(*device, desc);

    tracer.build(scene);
    std::printf("[INFO] BVH 三角形=%u\n", tracer.triangleCount());
    check(tracer.triangleCount() > 100, "BVH 收集球体三角形");

    tracer.render(camera, 24);
    check(tracer.sampleCount() == 24, "渐进累积 24 spp");
    tracer.render(camera, 8);
    check(tracer.sampleCount() == 32, "同相机继续累积到 32 spp");
    tracer.updateTexture();
    std::vector<std::byte> pixels;
    device->readTexture(tracer.texture()->rhiTexture(), pixels);
    const Pixel center = sample(pixels, 48, 24, 24);
    const Pixel corner = sample(pixels, 48, 2, 2);
    std::printf("[INFO] 中心 RGB=%d/%d/%d 角落=%d/%d/%d\n", center.r_, center.g_, center.b_,
                corner.r_, corner.g_, corner.b_);
    check(center.r_ > 50, "球体中心有红色亮度");
    check(center.r_ > center.g_ + 20 && center.r_ > center.b_ + 20, "球体中心为红色主导");
    check(corner.r_ < 80 && corner.g_ < 80 && corner.b_ < 80, "背景天空较暗");

    camera.setPosition({3.0f, 0.0f, 3.0f});
    camera.setTarget({0.0f, 0.0f, 0.0f});
    tracer.render(camera, 1);
    check(tracer.sampleCount() == 1, "相机变化自动重置累积");
    check(device->validationErrorCount() == 0, "光追纹理上传无验证错误");

    tracer.reset();
    check(tracer.sampleCount() == 0, "reset 清空累积");

    // 线性输出：Rgba16Float 不色调映射，可传给 Renderer::setGiTexture
    {
        raytrace::RayTracerDesc linear_desc = desc;
        linear_desc.linear_output_ = true;
        linear_desc.sky_top_ = {2.0f, 0.0f, 0.0f};
        linear_desc.sky_bottom_ = {2.0f, 0.0f, 0.0f};
        raytrace::RayTracer linear_tracer(*device, linear_desc);
        linear_tracer.build(scene);
        camera.setPosition({0.0f, 0.0f, 3.0f});
        camera.setTarget({0.0f, 0.0f, 0.0f});
        linear_tracer.render(camera, 2);
        linear_tracer.updateTexture();
        std::vector<std::byte> linear_pixels;
        device->readTexture(linear_tracer.texture()->rhiTexture(), linear_pixels);
        check(linear_pixels.size() == 48U * 48U * 8U, "线性输出为 Rgba16Float");
        const std::size_t corner_index = (2U * 48U + 2U) * 8U;
        std::uint16_t red_half = 0;
        std::memcpy(&red_half, linear_pixels.data() + corner_index, sizeof(red_half));
        const float red = glm::unpackHalf1x16(red_half);
        std::printf("[INFO] 线性天空 R=%.3f\n", red);
        check(red > 1.5f, "线性输出保留 HDR 天空亮度（R>1.5）");
        check(device->validationErrorCount() == 0, "线性纹理上传无验证错误");

        // 接入 Renderer：线性光追纹理作为屏幕空间 GI（setGiTexture）
        {
            scene::Scene gi_scene;
            const auto gi_entity = gi_scene.createEntity();
            gfx::MeshComponent gi_component;
            gi_component.mesh_ = gfx::Mesh::createSphere(*device, 1.0f, 32, 16);
            auto gi_material = std::make_shared<gfx::Material>();
            gi_material->base_color_ = {1.0f, 1.0f, 1.0f};
            gi_material->roughness_ = 1.0f;
            gi_material->metallic_ = 0.0f;
            gi_component.material_ = gi_material;
            gi_scene.getEntity(gi_entity)->add<gfx::MeshComponent>(std::move(gi_component));

            gfx::Renderer renderer(*device, OW_SHADER_DIR,
                                   rhi::RenderTargetFormat::Rgba8Unorm);
            renderer.setSunColor({0.0f, 0.0f, 0.0f}, 0.0f);
            renderer.setAmbient({0.0f, 0.0f, 0.0f});

            rhi::RenderTargetDesc color_desc{};
            color_desc.size_ = {64, 64};
            color_desc.format_ = rhi::RenderTargetFormat::Rgba8Unorm;
            const std::unique_ptr<rhi::RenderTarget> gi_target =
                device->createRenderTarget(color_desc);
            rhi::RenderTargetDesc depth_desc{};
            depth_desc.size_ = {64, 64};
            depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
            const std::unique_ptr<rhi::RenderTarget> gi_depth =
                device->createRenderTarget(depth_desc);

            const auto render_gi = [&](rhi::Texture* gi_texture) {
                renderer.setGiTexture(gi_texture);
                device->beginFrame();
                rhi::RenderTarget* targets[] = {gi_target.get()};
                rhi::RenderPassDesc pass{};
                pass.color_targets_ = targets;
                pass.depth_target_ = gi_depth.get();
                pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f,
                                     .alpha_ = 1.0f};
                rhi::CommandList& commands = device->commandList();
                commands.beginPass(pass);
                renderer.render(commands, {64, 64}, gi_scene, camera);
                commands.endPass();
                device->endFrame();
                device->waitIdle();
                std::vector<std::byte> pixels;
                device->readTexture(*gi_target, pixels);
                return pixels;
            };
            const auto red_sum = [](const std::vector<std::byte>& pixels) {
                long long sum = 0;
                for (std::size_t i = 0; i + 3 < pixels.size(); i += 4) {
                    sum += std::to_integer<int>(pixels[i]);
                }
                return sum;
            };
            const auto without_gi = render_gi(nullptr);
            const auto with_gi = render_gi(&linear_tracer.texture()->rhiTexture());
            std::printf("[INFO] 球体 R 总和：无 GI=%lld，光追 GI=%lld\n",
                        red_sum(without_gi), red_sum(with_gi));
            check(red_sum(with_gi) > red_sum(without_gi) + 5000,
                  "光追纹理接入 setGiTexture 后球体被红色 GI 照亮");
            check(device->validationErrorCount() == 0, "GI 接入渲染无验证错误");
        }
    }

    if (g_failures == 0) {
        std::printf("[OK] CPU 光追：BVH/路径追踪/累积\n");
        return 0;
    }
    return 1;
}
