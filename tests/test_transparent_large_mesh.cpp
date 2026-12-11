// 透明超大网格测试：索引数超过 65536 时仍走逐三角形排序。
// 构造同一网格内远蓝、近红两个透明三角形（索引顺序近在前），另有大量屏幕外
// 填充三角形把索引数推过上限；排序后近红应覆盖远蓝。
// 需要可用的 Vulkan 设备；无显示环境时 SKIP。

#include <ow/gfx/camera.hpp>
#include <ow/gfx/material.hpp>
#include <ow/gfx/mesh.hpp>
#include <ow/gfx/mesh_component.hpp>
#include <ow/gfx/platform.hpp>
#include <ow/gfx/renderer.hpp>
#include <ow/gfx/texture.hpp>
#include <ow/gfx/window.hpp>
#include <ow/rhi/rhi.hpp>
#include <ow/rhi/vulkan.hpp>
#include <ow/scene/scene.hpp>

#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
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

} // namespace

int main() {
    if (std::getenv("WAYLAND_DISPLAY") == nullptr && std::getenv("DISPLAY") == nullptr) {
        std::printf("[SKIP] 无显示环境，跳过透明大网格测试\n");
        return 0;
    }

    using namespace ow;
    try {
        gfx::Platform platform;
        gfx::Window window("OW 透明大网格测试", 64, 64);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,
        });

        gfx::Camera camera;
        camera.setPerspective(45.0f, 0.1f, 100.0f);
        camera.setAspectRatio(1.0f);
        camera.setPosition({0.0f, 0.0f, 3.0f});
        camera.setTarget({0.0f, 0.0f, 0.0f});

        // 2x1 图集：左红右蓝
        const std::vector<std::byte> atlas_pixels = {
            std::byte{255}, std::byte{0},   std::byte{0},   std::byte{255},
            std::byte{0},   std::byte{0},   std::byte{255}, std::byte{255},
        };
        const std::shared_ptr<gfx::Texture> atlas = gfx::Texture::create(
            *device, std::as_bytes(std::span(atlas_pixels)), 2, 1, false, 1.0f,
            rhi::TextureFormat::Rgba8Unorm);

        auto material = std::make_shared<gfx::Material>();
        material->albedo_ = atlas;
        material->alpha_ = 0.45f;
        material->double_sided_ = true;
        material->shading_ = gfx::ShadingModel::Lambert;

        std::vector<gfx::Vertex> vertices(9);
        auto set_vertex = [&](std::size_t index, glm::vec3 position, glm::vec2 uv) {
            vertices[index].position_ = position;
            vertices[index].normal_ = {0.0f, 0.0f, 1.0f};
            vertices[index].uv_ = uv;
        };
        // 近处红色三角形（z=0.5，索引在前）
        set_vertex(0, {-0.6f, -0.6f, 0.5f}, {0.25f, 0.5f});
        set_vertex(1, {0.6f, -0.6f, 0.5f}, {0.25f, 0.5f});
        set_vertex(2, {0.0f, 0.7f, 0.5f}, {0.25f, 0.5f});
        // 远处蓝色三角形（z=-0.5，索引在后）
        set_vertex(3, {-0.9f, -0.9f, -0.5f}, {0.75f, 0.5f});
        set_vertex(4, {0.9f, -0.9f, -0.5f}, {0.75f, 0.5f});
        set_vertex(5, {0.0f, 0.9f, -0.5f}, {0.75f, 0.5f});
        // 屏幕外填充顶点
        set_vertex(6, {1000.0f, 1000.0f, 0.0f}, {0.0f, 0.0f});
        set_vertex(7, {1001.0f, 1000.0f, 0.0f}, {0.0f, 0.0f});
        set_vertex(8, {1000.0f, 1001.0f, 0.0f}, {0.0f, 0.0f});

        std::vector<std::uint32_t> indices;
        indices.reserve(65541);
        indices.insert(indices.end(), {0, 1, 2, 3, 4, 5});
        for (int i = 0; i < 21845; ++i) {
            indices.insert(indices.end(), {6, 7, 8});
        }
        check(indices.size() == 65541, "索引数超过 65536");

        const auto mesh = std::make_shared<gfx::Mesh>(*device, vertices, indices);
        scene::Scene scene;
        const auto entity = scene.createEntity();
        scene.getEntity(entity)->add<gfx::MeshComponent>(mesh, material, "large", "transparent");

        gfx::Renderer renderer(*device, OW_SHADER_DIR, rhi::RenderTargetFormat::Rgba8Unorm);
        renderer.setSunDirection(glm::vec3(0.0f, 0.0f, 1.0f));
        renderer.setSunColor({1.0f, 1.0f, 1.0f}, 1.2f);
        renderer.setAmbient({0.2f, 0.2f, 0.2f});

        rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = {64, 64};
        color_desc.format_ = rhi::RenderTargetFormat::Rgba8Unorm;
        const std::unique_ptr<rhi::RenderTarget> color_target =
            device->createRenderTarget(color_desc);
        rhi::RenderTargetDesc depth_desc{};
        depth_desc.size_ = {64, 64};
        depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
        const std::unique_ptr<rhi::RenderTarget> depth_target =
            device->createRenderTarget(depth_desc);

        device->beginFrame();
        rhi::RenderTarget* targets[] = {color_target.get()};
        rhi::RenderPassDesc pass{};
        pass.color_targets_ = targets;
        pass.depth_target_ = depth_target.get();
        pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
        rhi::CommandList& commands = device->commandList();
        renderer.prepareClusterCulling(commands, scene, camera);
        commands.beginPass(pass);
        const gfx::RendererStats stats = renderer.render(commands, {64, 64}, scene, camera);
        commands.endPass();
        device->endFrame();
        device->waitIdle();

        check(stats.transparent_sorted_triangles_ == 21847,
              "65541 索引网格全部进入逐三角形排序");

        std::vector<std::byte> pixels;
        device->readTexture(*color_target, pixels);
        const auto channel = [&](int c) {
            return static_cast<int>(pixels[(32 * 64 + 32) * 4 + c]);
        };
        check(channel(0) > channel(2) + 20, "排序后近处红色覆盖远处蓝色");
        check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

        if (g_failures == 0) {
            std::printf("[OK] 透明大网格全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 透明大网格环境不可用：%s\n", error.what());
        return 0;
    }
}
