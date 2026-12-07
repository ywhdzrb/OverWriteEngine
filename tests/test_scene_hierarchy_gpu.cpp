// 场景层级 GPU 集成：父实体旋转 90°，子实体本地 (+1,0,0) 应出现在世界 (2,0,-1)，
// 而不是本地坐标 (1,0,0)。离屏 128x128，读回像素断言。

#include <ow/gfx/camera.hpp>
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

int brightnessAt(const std::vector<std::byte>& pixels, float world_x, float world_y,
                 float world_z, const glm::mat4& view_projection) {
    const glm::vec4 clip =
        view_projection * glm::vec4(world_x, world_y, world_z, 1.0f);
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
    gfx::Window window("OW 场景层级测试", 128, 128);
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
    const auto parent = scene.createEntity();
    const auto child = scene.createEntity();
    scene.getEntity(parent)->transform().position_ = {2.0f, 0.0f, 0.0f};
    scene.getEntity(parent)->transform().rotation_ =
        glm::angleAxis(glm::half_pi<float>(), glm::vec3(0.0f, 1.0f, 0.0f));
    scene.getEntity(child)->transform().position_ = {1.0f, 0.0f, 0.0f};
    check(scene.setParent(child, parent), "设置父子关系");

    const auto cube = gfx::Mesh::createCube(*device);
    auto material = std::make_shared<gfx::Material>();
    material->base_color_ = glm::vec3(1.0f);
    scene.getEntity(parent)->add<gfx::MeshComponent>(cube, material, "cube", "mat");
    scene.getEntity(child)->add<gfx::MeshComponent>(cube, material, "cube", "mat");

    gfx::Camera camera;
    camera.setPerspective(45.0f, 0.1f, 50.0f);
    camera.setAspectRatio(1.0f);
    camera.setPosition({0.0f, 0.0f, 10.0f});
    camera.setTarget({0.0f, 0.0f, 0.0f});

    gfx::Renderer renderer(*device, OW_SHADER_DIR);
    renderer.setAmbient({1.0f, 1.0f, 1.0f});
    renderer.setSunColor({0.0f, 0.0f, 0.0f}, 0.0f);
    renderer.setSunDirection({0.0f, -1.0f, 0.0f});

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
    const glm::mat4 view_projection = camera.projectionMatrix() * camera.viewMatrix();

    const int parent_pixel = brightnessAt(pixels, 2.0f, 0.0f, 0.0f, view_projection);
    const int child_world = brightnessAt(pixels, 2.0f, 0.0f, -1.0f, view_projection);
    const int child_local = brightnessAt(pixels, 1.0f, 0.0f, 0.0f, view_projection);
    std::printf("[INFO] 层级渲染：父=%d 子世界=%d 子本地=%d\n", parent_pixel, child_world,
                child_local);

    check(parent_pixel > 150, "父实体在世界位置可见");
    check(child_world > 150, "子实体按父级旋转后的世界位置可见");
    check(child_local < 60, "子实体未出现在本地坐标位置");

    if (g_failures == 0) {
        std::printf("[OK] 场景层级 GPU：父子世界矩阵生效\n");
        return 0;
    }
    return 1;
}
