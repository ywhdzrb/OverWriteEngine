// 大场景收集缓存正确性验证：实体数 >= 阈值（5000）时 Renderer 复用实体/组件快照，
// 本测试覆盖缓存路径的运行时语义：
//   - visible 每帧生效（隐藏实体不再渲染）
//   - Transform 每帧生效（移动实体位置/剔除更新）
//   - 场景增删（revision 变化）后缓存重建，渲染恢复正确
// 运行方式：ctest --test-dir build -R test_collect_cache --output-on-failure
// 依赖：需要显示环境（Vulkan 交换链/离屏渲染），无显示时 SKIP。

#include <cstdio>
#include <cstdlib>
#include <vector>

#include "ow/gfx/camera.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/gfx/mesh_component.hpp"
#include "ow/gfx/platform.hpp"
#include "ow/gfx/renderer.hpp"
#include "ow/gfx/texture.hpp"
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

// 读取 64x64 离屏图像的中心像素红色通道
int readCenterRed(ow::rhi::Device& device, ow::rhi::RenderTarget& target,
                  std::vector<std::byte>& pixels) {
    device.readTexture(target, pixels);
    constexpr int kSize = 64;
    const std::size_t index =
        (static_cast<std::size_t>(kSize / 2) * kSize + kSize / 2) * 4U;
    return static_cast<int>(pixels[index]);
}

} // namespace

int main() {
    using namespace ow;

    // 背景实体：5000+ 个静态立方体放在相机背后（不进入视野，只让缓存路径生效）
    constexpr int kBackgroundCount = 5100;

    try {
        gfx::Platform platform;
        gfx::Window window("OW 收集缓存测试", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = false,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        auto cube = gfx::Mesh::createCube(*device);
        auto background_material = std::make_shared<gfx::Material>();
        background_material->base_color_ = glm::vec3(0.8f);

        scene::Scene scene;
        for (int i = 0; i < kBackgroundCount; ++i) {
            const auto handle = scene.createEntity();
            scene::Entity* entity = scene.getEntity(handle);
            entity->transform().position_ =
                glm::vec3(static_cast<float>(i % 60) * 3.0f, 0.0f,
                          100.0f + static_cast<float>(i / 60) * 3.0f);
            entity->add<gfx::MeshComponent>(cube, background_material, "cube", "bg");
        }

        // 中心实体：相机前方原点，立方体覆盖画面中心
        const auto center_handle = scene.createEntity();
        scene::Entity* center = scene.getEntity(center_handle);
        center->transform().position_ = glm::vec3(0.0f);
        const auto center_material = std::make_shared<gfx::Material>();
        center_material->base_color_ = glm::vec3(1.0f);
        center->add<gfx::MeshComponent>(cube, center_material, "cube", "center");

        gfx::Camera camera;
        camera.setPerspective(45.0f, 0.1f, 100.0f);
        camera.setAspectRatio(1.0f);
        camera.setPosition({0.0f, 0.0f, 5.0f});
        camera.setTarget({0.0f, 0.0f, 0.0f});

        gfx::Renderer renderer(*device, OW_SHADER_DIR);
        renderer.setSunColor({1.0f, 1.0f, 1.0f}, 1.0f);
        renderer.setSunDirection({0.0f, 0.0f, -1.0f});
        renderer.setAmbient({0.6f, 0.6f, 0.6f});

        rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = {64, 64};
        color_desc.format_ = rhi::RenderTargetFormat::Bgra8Srgb;
        const auto color_target = device->createRenderTarget(color_desc);
        rhi::RenderTargetDesc depth_desc{};
        depth_desc.size_ = {64, 64};
        depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
        const auto depth_target = device->createRenderTarget(depth_desc);

        std::vector<std::byte> pixels;
        const auto render_frame = [&]() {
            device->beginFrame();
            rhi::RenderTarget* targets[] = {color_target.get()};
            rhi::RenderPassDesc pass{};
            pass.color_targets_ = targets;
            pass.depth_target_ = depth_target.get();
            pass.clear_depth_ = true;
            pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
            device->commandList().beginPass(pass);
            (void)renderer.render(device->commandList(), {64, 64}, scene, camera);
            device->commandList().endPass();
            device->endFrame();
            device->waitIdle();
        };

        // 1. 初始：中心可见
        render_frame();
        const int initial_red = readCenterRed(*device, *color_target, pixels);
        check(initial_red > 0, "中心实体初始可见");

        // 2. 隐藏中心实体：缓存不重建（revision 不变），visible 必须每帧生效
        center->setVisible(false);
        render_frame();
        check(readCenterRed(*device, *color_target, pixels) == 0,
              "隐藏实体在缓存路径下不再渲染");

        // 3. 恢复可见：缓存仍有效，中心恢复
        center->setVisible(true);
        render_frame();
        check(readCenterRed(*device, *color_target, pixels) > 0,
              "恢复可见后缓存路径正常渲染");

        // 4. 移动中心实体到视野外：缓存复用，但 Transform 必须每帧生效
        center->transform().position_ = glm::vec3(100.0f, 0.0f, 0.0f);
        render_frame();
        check(readCenterRed(*device, *color_target, pixels) == 0,
              "移动出视野的实体被剔除");

        // 5. 移回原点：缓存复用后渲染恢复
        center->transform().position_ = glm::vec3(0.0f);
        render_frame();
        check(readCenterRed(*device, *color_target, pixels) > 0,
              "移回视野后缓存路径恢复渲染");

        // 6. 场景增删（revision 变化）：缓存重建后中心仍可见
        const auto extra_handle = scene.createEntity();
        scene.getEntity(extra_handle)->transform().position_ = glm::vec3(0.0f, 1000.0f, 0.0f);
        scene.getEntity(extra_handle)->add<gfx::MeshComponent>(cube, background_material, "cube",
                                                               "extra");
        render_frame();
        check(readCenterRed(*device, *color_target, pixels) > 0,
              "场景增删后缓存重建且渲染正确");

        // 7. 删除实体（revision 变化）后再渲染
        scene.destroyEntity(extra_handle);
        scene.collect();
        render_frame();
        check(readCenterRed(*device, *color_target, pixels) > 0,
              "删除实体后缓存重建且渲染正确");

        if (g_failures == 0) {
            std::printf("[OK] collect_cache 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 渲染环境不可用：%s\n", error.what());
        return 0;
    }
}
