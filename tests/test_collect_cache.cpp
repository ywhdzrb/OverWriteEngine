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
            renderer.prepareClusterCulling(device->commandList(), scene, camera);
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

        // 8. 材质替换（MeshComponent::material_ 换指针）：缓存项必须反映新材质。
        //    Lambert 下红色材质 R 高、G 低；换回白色后 G 恢复
        auto red_material = std::make_shared<gfx::Material>();
        red_material->base_color_ = glm::vec3(1.0f, 0.0f, 0.0f);
        center->get<gfx::MeshComponent>()->material_ = red_material;
        render_frame();
        device->readTexture(*color_target, pixels);
        const std::size_t center_index = (32U * 64U + 32U) * 4U;
        const int red_g = static_cast<int>(pixels[center_index + 1]);
        check(static_cast<int>(pixels[center_index]) > 100 && red_g < 50,
              "材质替换后缓存项使用新材质（红）");

        // 9. 网格替换：换成一个位于相机背后的三角形（实体原点在屏幕中心，
        //    新网格在 z=+100 被剔除）→ 中心变背景；换回立方体必须恢复。
        //    恢复用例同时验证 refresh 重算了包围球（否则沿用旧网格球会误剔除）。
        std::vector<gfx::Vertex> far_vertices(3);
        far_vertices[0].position_ = {-1.0f, -1.0f, 100.0f};
        far_vertices[1].position_ = {1.0f, -1.0f, 100.0f};
        far_vertices[2].position_ = {0.0f, 1.0f, 100.0f};
        const std::vector<std::uint32_t> far_indices = {0, 1, 2};
        auto far_mesh =
            std::make_shared<gfx::Mesh>(*device, far_vertices, far_indices);
        center->get<gfx::MeshComponent>()->mesh_ = far_mesh;
        render_frame();
        check(readCenterRed(*device, *color_target, pixels) == 0,
              "网格替换为相机背后网格后中心不再渲染");

        center->get<gfx::MeshComponent>()->mesh_ = cube;
        render_frame();
        check(readCenterRed(*device, *color_target, pixels) > 0,
              "网格换回立方体后缓存项重算包围球并恢复渲染");

        // 10. 组件移除 / 重新添加
        const bool removed = center->remove<gfx::MeshComponent>();
        render_frame();
        check(removed && readCenterRed(*device, *color_target, pixels) == 0,
              "移除 MeshComponent 后缓存路径跳过该实体");

        center->add<gfx::MeshComponent>(cube, center_material, "cube", "center");
        render_frame();
        check(readCenterRed(*device, *color_target, pixels) > 0,
              "重新添加 MeshComponent 后缓存路径恢复渲染");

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
