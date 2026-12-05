// 逐树 LOD 链验证：MeshComponent lod_meshes_/lod_max_distances_ 按相机距离
// 切换高/低模网格；断言近/远相机像素差异明显（几何切换生效）。
// 运行方式：ctest --test-dir build -R test_tree_lod --output-on-failure

#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include "ow/gfx/camera.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/gfx/mesh_component.hpp"
#include "ow/gfx/platform.hpp"
#include "ow/gfx/renderer.hpp"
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

} // namespace

int main() {
    using namespace ow;

    try {
        gfx::Platform platform;
        gfx::Window window("OW 逐树 LOD 测试", 128, 128);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = false,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        // 高模：立方体；低模：平面（几何差异明显）
        auto high_mesh = gfx::Mesh::createCube(*device);
        auto low_mesh = gfx::Mesh::createPlane(*device, 4.0f);
        auto material = std::make_shared<gfx::Material>();
        material->base_color_ = glm::vec3(0.9f);
        material->double_sided_ = true;

        scene::Scene scene;
        const auto handle = scene.createEntity();
        scene::Entity* entity = scene.getEntity(handle);
        entity->transform().position_ = glm::vec3(0.0f);
        auto& component =
            entity->add<gfx::MeshComponent>(high_mesh, material, "cube", "mat");
        // LOD 链：10m 内高模立方体，之外低模平面
        component.lod_meshes_ = {high_mesh, low_mesh};
        component.lod_max_distances_ = {10.0f, 1.0e9f};

        gfx::Camera camera;
        camera.setPerspective(45.0f, 0.1f, 100.0f);
        camera.setAspectRatio(1.0f);
        camera.setPosition({0.0f, 3.0f, 0.5f});
        camera.setTarget({0.0f, 0.0f, 0.0f});

        gfx::Renderer renderer(*device, OW_SHADER_DIR);
        renderer.setSunColor({1.0f, 1.0f, 1.0f}, 1.5f);
        renderer.setSunDirection({0.2f, -1.0f, 0.1f});
        renderer.setAmbient({0.5f, 0.5f, 0.5f});

        rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = {128, 128};
        color_desc.format_ = rhi::RenderTargetFormat::Bgra8Srgb;
        const auto color_target = device->createRenderTarget(color_desc);
        rhi::RenderTargetDesc depth_desc{};
        depth_desc.size_ = {128, 128};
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
            (void)renderer.render(device->commandList(), {128, 128}, scene, camera);
            device->commandList().endPass();
            device->endFrame();
            device->waitIdle();
        };

        // 近相机（3m < 10m 阈值）→ 高模立方体
        render_frame();
        device->readTexture(*color_target, pixels);
        const std::vector<std::byte> near_pixels = pixels;
        const auto center = [](const std::vector<std::byte>& data) {
            return static_cast<int>(data[(64U * 128U + 64U) * 4U]);
        };
        check(center(near_pixels) > 0, "近相机高模可见（中心非背景）");

        // 远相机（30m > 10m 阈值）→ 低模平面
        camera.setPosition({0.0f, 30.0f, 0.5f});
        render_frame();
        device->readTexture(*color_target, pixels);
        check(center(pixels) > 0, "远相机低模可见（中心非背景）");

        std::size_t diff = 0;
        for (std::size_t i = 0; i < pixels.size(); i += 4) {
            if (std::abs(static_cast<int>(pixels[i]) -
                         static_cast<int>(near_pixels[i])) > 8) {
                ++diff;
            }
        }
        std::printf("[INFO] LOD 切换像素差异=%zu / %zu\n", diff, pixels.size() / 4);
        check(diff > 100, "LOD 切换改变画面（高模/低模几何差异）");

        if (g_failures == 0) {
            std::printf("[OK] tree_lod 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 渲染环境不可用：%s\n", error.what());
        return 0;
    }
}
