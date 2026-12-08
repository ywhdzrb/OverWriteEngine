// CPU 光追插件测试：BVH 构建、红色球像素、渐进累积、相机变化重置。

#include <cstdio>
#include <memory>
#include <vector>

#include <glm/glm.hpp>

#include <ow/gfx/camera.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/platform.hpp>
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

    if (g_failures == 0) {
        std::printf("[OK] CPU 光追：BVH/路径追踪/累积\n");
        return 0;
    }
    return 1;
}
