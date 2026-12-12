// 蒙皮 Toon 管线回归：Toon 材质此前复用 object.frag，toon_steps 写入
// params1.w 后被地形 splat 分支误判，模型整体发白。修复后蒙皮 Toon 走
// toon.frag，红色材质应渲染出明显的红色中心像素。

#include <ow/anim/animator.hpp>
#include <ow/gfx/camera.hpp>
#include <ow/gfx/material.hpp>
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

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建"
#endif

#ifndef OW_ASSET_DIR
#error "OW_ASSET_DIR 未定义：请通过 CMake 构建"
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

std::vector<std::byte> renderOnce(ow::rhi::Device& device, ow::gfx::Renderer& renderer,
                                  ow::scene::Scene& scene, const ow::gfx::Camera& camera,
                                  ow::rhi::RenderTarget& target,
                                  ow::rhi::RenderTarget& depth) {
    device.beginFrame();
    ow::rhi::RenderTarget* targets[] = {&target};
    ow::rhi::RenderPassDesc pass{};
    pass.color_targets_ = targets;
    pass.depth_target_ = &depth;
    pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
    device.commandList().beginPass(pass);
    renderer.render(device.commandList(), {64, 64}, scene, camera);
    device.commandList().endPass();
    device.endFrame();
    device.waitIdle();
    std::vector<std::byte> pixels;
    device.readTexture(target, pixels);
    return pixels;
}

int channel(const std::vector<std::byte>& pixels, int x, int y, int component) {
    const std::size_t index =
        (static_cast<std::size_t>(y) * 64U + static_cast<std::size_t>(x)) * 4U +
        static_cast<std::size_t>(component);
    return std::to_integer<int>(pixels[index]);
}

} // namespace

int main() {
    using namespace ow;

    if (std::getenv("WAYLAND_DISPLAY") == nullptr && std::getenv("DISPLAY") == nullptr) {
        std::printf("[SKIP] 无显示环境，跳过蒙皮 Toon 测试\n");
        return 0;
    }

    gfx::Platform platform;
    gfx::Window window("OW 蒙皮 Toon 测试", 64, 64);
    const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
        .native_window_ = window.nativeHandle(),
        .enable_validation_ = true,
        .sample_count_ = 1,
    });
    if (device == nullptr) {
        std::printf("[SKIP] Vulkan 设备创建失败\n");
        return 0;
    }

    const auto skeletal_model = std::make_shared<gfx::SkeletalModel>(
        gfx::loadSkeletalModel(std::string(OW_ASSET_DIR) + "/models/FbxArm.fbx"));
    const auto skinned_mesh =
        gfx::SkinnedMesh::create(*device, skeletal_model->parts_.front());
    const auto animator = std::make_shared<anim::Animator>();
    animator->setBoneCount(skeletal_model->skeleton_.boneCount());
    animator->play(&skeletal_model->clips_.front(), 0.0f);
    animator->update(0.4f);

    auto material = std::make_shared<gfx::Material>();
    material->shading_ = gfx::ShadingModel::Toon;
    material->base_color_ = glm::vec3(1.0f, 0.0f, 0.0f);
    material->toon_steps_ = 3.0f;

    scene::Scene scene;
    const auto handle = scene.createEntity();
    gfx::SkinnedMeshComponent component;
    component.mesh_ = skinned_mesh;
    component.model_ = skeletal_model;
    component.animator_ = animator;
    component.material_ = material;
    scene.getEntity(handle)->add<gfx::SkinnedMeshComponent>(std::move(component));

    gfx::Camera camera;
    camera.setPerspective(45.0f, 0.1f, 100.0f);
    camera.setAspectRatio(1.0f);
    camera.setPosition({0.0f, 1.5f, 4.0f});
    camera.setTarget({0.0f, 1.2f, 0.0f});

    gfx::Renderer renderer(*device, OW_SHADER_DIR, rhi::RenderTargetFormat::Rgba8Unorm);
    renderer.setSunColor({1.0f, 1.0f, 1.0f}, 1.2f);
    renderer.setSunDirection({0.3f, -1.0f, 0.4f});
    renderer.setAmbient({0.35f, 0.35f, 0.35f});

    rhi::RenderTargetDesc color_desc{};
    color_desc.size_ = {64, 64};
    color_desc.format_ = rhi::RenderTargetFormat::Rgba8Unorm;
    const auto color_target = device->createRenderTarget(color_desc);
    rhi::RenderTargetDesc depth_desc{};
    depth_desc.size_ = {64, 64};
    depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
    const auto depth_target = device->createRenderTarget(depth_desc);

    const std::vector<std::byte> pixels =
        renderOnce(*device, renderer, scene, camera, *color_target, *depth_target);

    // 找到最亮的红色像素（避免臂部不在正中心的抖动）
    int best_red = 0;
    int best_green = 0;
    int best_blue = 0;
    int best_score = -1;
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 64; ++x) {
            const int r = channel(pixels, x, y, 0);
            const int g = channel(pixels, x, y, 1);
            const int b = channel(pixels, x, y, 2);
            const int score = r - (g + b) / 2;
            if (score > best_score) {
                best_score = score;
                best_red = r;
                best_green = g;
                best_blue = b;
            }
        }
    }
    std::printf("[INFO] 最红像素：R=%d G=%d B=%d\n", best_red, best_green, best_blue);
    check(best_red > 80, "蒙皮 Toon 红色材质可见");
    check(best_red > best_green + 40 && best_red > best_blue + 40,
          "蒙皮 Toon 保留材质颜色（修复前为白色）");
    check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

    if (g_failures == 0) {
        std::printf("[OK] 蒙皮 Toon 全部用例通过\n");
        return 0;
    }
    std::printf("[FAIL] %d 项失败\n", g_failures);
    return 1;
}
