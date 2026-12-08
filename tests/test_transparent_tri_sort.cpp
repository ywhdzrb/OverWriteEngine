// 透明逐三角形排序：同一 mesh 内两个重叠三角形（近红 z=1、远蓝 z=-1）。
// 未排序时索引顺序近先画、远后画（中心偏蓝）；排序后远先画、近后画（中心偏红）。
// 离屏 128x128 读回中心像素断言。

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

ow::gfx::Vertex makeVertex(glm::vec3 position, glm::vec3 color) {
    ow::gfx::Vertex vertex;
    vertex.position_ = position;
    vertex.normal_ = {0.0f, 0.0f, 1.0f};
    vertex.uv_ = {0.5f, 0.5f};
    vertex.color_ = color;
    return vertex;
}

} // namespace

int main() {
    using namespace ow;

    gfx::Platform platform;
    gfx::Window window("OW 透明逐三角形排序", 128, 128);
    const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = false,
        .sample_count_ = 1,
    });
    if (device == nullptr) {
        std::printf("[SKIP] Vulkan 设备创建失败\n");
        return 0;
    }

    // 近红三角形在前、远蓝在后（未排序时近先画）
    std::vector<gfx::Vertex> vertices;
    vertices.push_back(makeVertex({-1.0f, -1.0f, 1.0f}, {1.0f, 0.0f, 0.0f}));
    vertices.push_back(makeVertex({1.0f, -1.0f, 1.0f}, {1.0f, 0.0f, 0.0f}));
    vertices.push_back(makeVertex({0.0f, 1.0f, 1.0f}, {1.0f, 0.0f, 0.0f}));
    vertices.push_back(makeVertex({-1.0f, -1.0f, -1.0f}, {0.0f, 0.0f, 1.0f}));
    vertices.push_back(makeVertex({1.0f, -1.0f, -1.0f}, {0.0f, 0.0f, 1.0f}));
    vertices.push_back(makeVertex({0.0f, 1.0f, -1.0f}, {0.0f, 0.0f, 1.0f}));
    const std::vector<std::uint32_t> indices = {0, 1, 2, 3, 4, 5};
    const auto mesh = std::make_shared<gfx::Mesh>(*device, vertices, indices);

    auto material = std::make_shared<gfx::Material>();
    material->shading_ = gfx::ShadingModel::Lambert;
    material->base_color_ = glm::vec3(1.0f);
    material->alpha_ = 0.5f;
    material->double_sided_ = true;

    scene::Scene scene;
    const auto entity = scene.createEntity();
    scene.getEntity(entity)->add<gfx::MeshComponent>(mesh, material, "triangles", "mat");

    gfx::Camera camera;
    camera.setPerspective(45.0f, 0.1f, 50.0f);
    camera.setAspectRatio(1.0f);
    camera.setPosition({0.0f, 0.0f, 10.0f});
    camera.setTarget({0.0f, 0.0f, 0.0f});

    gfx::Renderer renderer(*device, OW_SHADER_DIR);
    renderer.setAmbient({1.0f, 1.0f, 1.0f});
    renderer.setSunColor({0.0f, 0.0f, 0.0f}, 0.0f);

    rhi::RenderTargetDesc color_desc{};
    color_desc.size_ = {128, 128};
    color_desc.format_ = rhi::RenderTargetFormat::Rgba8Srgb;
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
    std::printf("[INFO] 排序后中心 R=%d B=%d\n", red, blue);
    check(red > 20 && blue > 20, "两个三角形都参与混合");
    check(red > blue + 10, "远三角形先画、近三角形后画（逐三角形排序）");

    if (g_failures == 0) {
        std::printf("[OK] 透明逐三角形排序生效\n");
        return 0;
    }
    return 1;
}
