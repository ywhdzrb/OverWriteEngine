// TAA 速度深度测试：提供上一帧深度时，被前景遮挡的移动物体不写速度，
// 可见区域仍记录真实速度。离屏 128x128，Rgba16Float 速度缓冲。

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

#include <cmath>
#include <cstddef>
#include <cstdint>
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

float halfToFloat(std::uint16_t half) {
    const std::uint32_t sign = static_cast<std::uint32_t>(half >> 15U) & 1U;
    const std::uint32_t exponent = static_cast<std::uint32_t>(half >> 10U) & 0x1FU;
    const std::uint32_t mantissa = static_cast<std::uint32_t>(half) & 0x3FFU;
    float value = 0.0f;
    if (exponent == 0U) {
        value = std::ldexp(static_cast<float>(mantissa), -24);
    } else if (exponent == 31U) {
        value = mantissa == 0U ? INFINITY : NAN;
    } else {
        value = std::ldexp(static_cast<float>(mantissa | 0x400U),
                           static_cast<int>(exponent) - 25);
    }
    return sign != 0U ? -value : value;
}

glm::vec2 sampleVelocity(const std::vector<std::byte>& pixels, const glm::vec3& world,
                         const glm::mat4& view_projection) {
    const glm::vec4 clip = view_projection * glm::vec4(world, 1.0f);
    if (clip.w == 0.0f) {
        return {0.0f, 0.0f};
    }
    const glm::vec3 ndc = glm::vec3(clip) / clip.w;
    const int x = static_cast<int>((ndc.x * 0.5f + 0.5f) * 128.0f);
    const int y = static_cast<int>((0.5f + ndc.y * 0.5f) * 128.0f);
    if (x < 0 || y < 0 || x >= 128 || y >= 128) {
        return {0.0f, 0.0f};
    }
    const std::size_t index =
        (static_cast<std::size_t>(y) * 128U + static_cast<std::size_t>(x)) * 8U;
    std::uint16_t rg[2]{};
    std::memcpy(rg, pixels.data() + index, sizeof(rg));
    return {halfToFloat(rg[0]), halfToFloat(rg[1])};
}

} // namespace

int main() {
    using namespace ow;

    gfx::Platform platform;
    gfx::Window window("OW TAA 速度深度测试", 128, 128);
    const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = true,
        .sample_count_ = 1,
    });
    if (device == nullptr) {
        std::printf("[SKIP] Vulkan 设备创建失败\n");
        return 0;
    }

    gfx::Camera camera;
    camera.setPerspective(45.0f, 0.1f, 50.0f);
    camera.setAspectRatio(1.0f);
    camera.setPosition({0.0f, 0.0f, 10.0f});
    camera.setTarget({0.0f, 0.0f, 0.0f});

    scene::Scene scene;
    const auto cube = gfx::Mesh::createCube(*device);
    auto material = std::make_shared<gfx::Material>();
    material->base_color_ = glm::vec3(1.0f);

    // 前景静止立方体（原点），背景立方体在 z=-2 且两帧间从 x=-0.5 移到 x=0.5
    const auto foreground = scene.createEntity();
    scene.getEntity(foreground)->transform().position_ = {0.0f, 0.0f, 0.0f};
    scene.getEntity(foreground)->add<gfx::MeshComponent>(cube, material, "cube", "front");
    const auto background = scene.createEntity();
    scene.getEntity(background)->transform().position_ = {-1.0f, 0.0f, -2.0f};
    scene.getEntity(background)->add<gfx::MeshComponent>(cube, material, "cube", "back");

    gfx::Renderer renderer(*device, OW_SHADER_DIR,
                           rhi::RenderTargetFormat::Rgba16Float);
    rhi::RenderTargetDesc color_desc{};
    color_desc.size_ = {128, 128};
    color_desc.format_ = rhi::RenderTargetFormat::Rgba16Float;
    const auto color_target = device->createRenderTarget(color_desc);
    rhi::RenderTargetDesc depth_desc{};
    depth_desc.size_ = {128, 128};
    depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
    const auto depth_target = device->createRenderTarget(depth_desc);
    rhi::RenderTargetDesc velocity_desc{};
    velocity_desc.size_ = {128, 128};
    velocity_desc.format_ = rhi::RenderTargetFormat::Rgba16Float;
    const auto velocity_target = device->createRenderTarget(velocity_desc);

    // 第一帧：渲染场景得到上一帧深度，同时记录速度基准模型
    device->beginFrame();
    renderer.renderVelocity(device->commandList(), *velocity_target, scene, camera);
    {
        rhi::RenderTarget* targets[] = {color_target.get()};
        rhi::RenderPassDesc pass{};
        pass.color_targets_ = targets;
        pass.depth_target_ = depth_target.get();
        rhi::CommandList& commands = device->commandList();
        commands.beginPass(pass);
        renderer.render(commands, {128, 128}, scene, camera);
        commands.endPass();
    }
    device->endFrame();
    device->waitIdle();

    // 第二帧：背景移动，速度 pass 用第一帧深度做遮挡测试
    scene.getEntity(background)->transform().position_ = {1.0f, 0.0f, -2.0f};
    device->beginFrame();
    renderer.renderVelocity(device->commandList(), *velocity_target, scene, camera,
                            depth_target.get());
    device->endFrame();
    device->waitIdle();
    std::vector<std::byte> pixels;
    device->readTexture(*velocity_target, pixels);

    const glm::mat4 view_projection = camera.projectionMatrix() * camera.viewMatrix();
    // 前景覆盖屏幕中心：速度应为 0（背景被深度测试剔除）
    const glm::vec2 center = sampleVelocity(pixels, {0.0f, 0.0f, 0.0f}, view_projection);
    // 背景第二帧位置（x=1.0）未被前景遮挡：速度为正 x
    const glm::vec2 back =
        sampleVelocity(pixels, {1.0f, 0.0f, -2.0f}, view_projection);
    std::printf("[INFO] 速度：前景中心=(%.4f, %.4f) 背景=(%.4f, %.4f)\n", center.x,
                center.y, back.x, back.y);

    check(std::abs(center.x) < 0.01f && std::abs(center.y) < 0.01f,
          "被遮挡背景不写速度（前景中心为 0）");
    check(back.x > 0.01f, "背景可见区域记录正 x 速度");
    check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

    if (g_failures == 0) {
        std::printf("[OK] TAA 速度深度测试全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
