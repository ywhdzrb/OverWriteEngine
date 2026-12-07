// 多 skin GPU 集成：skin1 的 rest 姿态让网格上移，验证 Renderer 按
// SkinnedMeshComponent::skin_index_ 选择骨架（而不是总用主骨架）。
// 离屏 128x128，读回像素断言可见位置。

#include <ow/gfx/camera.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/skinned_mesh.hpp>
#include <ow/gfx/skinned_model.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>

#include <cstddef>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#ifndef OW_ASSET_DIR
#error "OW_ASSET_DIR 未定义：请通过 CMake 构建"
#endif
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

struct Pixel {
    int r = 0;
    int g = 0;
    int b = 0;
};

Pixel sample(const std::vector<std::byte>& pixels, std::uint32_t width, float world_x,
             float world_y, const glm::mat4& view_projection, std::uint32_t height) {
    const glm::vec4 clip = view_projection * glm::vec4(world_x, world_y, 0.0f, 1.0f);
    if (clip.w == 0.0f) {
        return {};
    }
    const glm::vec3 ndc = glm::vec3(clip) / clip.w;
    const int x = static_cast<int>((ndc.x * 0.5f + 0.5f) * static_cast<float>(width));
    // 投影矩阵已按 Vulkan 约定翻转 Y（NDC y 向下为正）
    const int y = static_cast<int>((0.5f + ndc.y * 0.5f) * static_cast<float>(height));
    if (x < 0 || y < 0 || x >= static_cast<int>(width) || y >= static_cast<int>(height)) {
        return {};
    }
    const std::size_t index =
        (static_cast<std::size_t>(y) * width + static_cast<std::size_t>(x)) * 4U;
    return {std::to_integer<int>(pixels[index]),
            std::to_integer<int>(pixels[index + 1U]),
            std::to_integer<int>(pixels[index + 2U])};
}

int brightness(const Pixel& pixel) {
    return (pixel.r + pixel.g + pixel.b) / 3;
}

} // namespace

int main() {
    using namespace ow;

    gfx::Platform platform;
    gfx::Window window("OW 多 skin GPU 测试", 128, 128);
    const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = false,
        .sample_count_ = 1,
    });
    if (device == nullptr) {
        std::printf("[SKIP] Vulkan 设备创建失败\n");
        return 0;
    }

    const gfx::SkeletalModel model = gfx::loadSkeletalModel(
        std::string(OW_ASSET_DIR) + "/models/multi_skin_quads.gltf");
    if (model.parts_.size() != 2) {
        std::printf("[FAIL] 多 skin 网格块数量异常\n");
        return 1;
    }
    const std::shared_ptr<gfx::SkinnedMesh> mesh_a =
        gfx::SkinnedMesh::create(*device, model.parts_[0]);
    const std::shared_ptr<gfx::SkinnedMesh> mesh_b =
        gfx::SkinnedMesh::create(*device, model.parts_[1]);

    auto material = std::make_shared<gfx::Material>();
    material->base_color_ = glm::vec3(1.0f);
    const auto shared_model = std::make_shared<gfx::SkeletalModel>(model);

    scene::Scene scene;
    const auto entity_a = scene.createEntity();
    gfx::SkinnedMeshComponent component_a;
    component_a.mesh_ = mesh_a;
    component_a.model_ = shared_model;
    component_a.material_ = material;
    component_a.skin_index_ = 0U;
    scene.getEntity(entity_a)->add<gfx::SkinnedMeshComponent>(std::move(component_a));
    const auto entity_b = scene.createEntity();
    gfx::SkinnedMeshComponent component_b;
    component_b.mesh_ = mesh_b;
    component_b.model_ = shared_model;
    component_b.material_ = material;
    component_b.skin_index_ = 1U;
    scene.getEntity(entity_b)->add<gfx::SkinnedMeshComponent>(std::move(component_b));

    gfx::Camera camera;
    camera.setPerspective(45.0f, 0.1f, 50.0f);
    camera.setAspectRatio(1.0f);
    camera.setPosition({0.0f, 0.0f, 10.0f});
    camera.setTarget({0.0f, 0.0f, 0.0f});

    rhi::RenderTargetDesc color_desc{};
    color_desc.size_ = {128, 128};
    color_desc.format_ = rhi::RenderTargetFormat::Rgba8Srgb;
    const auto color_target = device->createRenderTarget(color_desc);
    rhi::RenderTargetDesc depth_desc{};
    depth_desc.size_ = {128, 128};
    depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
    const auto depth_target = device->createRenderTarget(depth_desc);

    gfx::Renderer renderer(*device, OW_SHADER_DIR);
    renderer.setAmbient({1.0f, 1.0f, 1.0f});
    renderer.setSunColor({0.0f, 0.0f, 0.0f}, 0.0f);
    renderer.setSunDirection({0.0f, -1.0f, 0.0f});

    device->beginFrame();
    {
        rhi::CommandList& commands = device->commandList();
        rhi::RenderTarget* targets[] = {color_target.get()};
        rhi::RenderPassDesc pass{};
        pass.color_targets_ = targets;
        pass.depth_target_ = depth_target.get();
        pass.clear_depth_ = true;
        pass.clear_color_enabled_ = true;
        pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
        renderer.prepareClusterCulling(commands, scene, camera);
        commands.beginPass(pass);
        (void)renderer.render(commands, {128, 128}, scene, camera);
        commands.endPass();
    }
    device->endFrame();
    device->waitIdle();

    std::vector<std::byte> pixels;
    device->readTexture(*color_target, pixels);
    const glm::mat4 view_projection = camera.projectionMatrix() * camera.viewMatrix();

    const Pixel skin0_center = sample(pixels, 128, -2.0f, 0.0f, view_projection, 128);
    const Pixel skin1_raised = sample(pixels, 128, 2.0f, 1.5f, view_projection, 128);
    const Pixel skin1_center = sample(pixels, 128, 2.0f, 1.0f, view_projection, 128);
    const Pixel skin1_lower = sample(pixels, 128, 2.0f, -0.5f, view_projection, 128);

    std::printf("[INFO] skin0(-2,0)=%d skin1(2,0.5)=%d skin1(2,1)=%d skin1(2,0)=%d\n",
                brightness(skin0_center), brightness(skin1_raised), brightness(skin1_center),
                brightness(skin1_lower));

    check(brightness(skin0_center) > 150, "skin0 网格在原始位置可见");
    check(brightness(skin1_raised) > 150, "skin1 网格按自身 rest 姿态上移可见");
    check(brightness(skin1_center) > 150, "skin1 网格中心可见");
    check(brightness(skin1_lower) < 60, "skin1 网格不再覆盖原始位置");

    if (g_failures == 0) {
        std::printf("[OK] 多 skin GPU：按 skin_index 选择骨架渲染\n");
        return 0;
    }
    return 1;
}
