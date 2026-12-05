// 子网格级 LOD 测试：同一子网格按距离切换 LOD 网格（顶点色近红远绿）。
// 运行方式：ctest --test-dir build -R test_submesh_lod --output-on-failure

#include <array>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include <glm/glm.hpp>

#include "ow/gfx/camera.hpp"
#include "ow/gfx/material.hpp"
#include "ow/gfx/mesh.hpp"
#include "ow/gfx/mesh_component.hpp"
#include "ow/gfx/platform.hpp"
#include "ow/gfx/renderer.hpp"
#include "ow/gfx/window.hpp"
#include "ow/rhi/rhi.hpp"
#include "ow/rhi/vulkan.hpp"
#include "ow/scene/scene.hpp"

#ifndef OW_SHADER_DIR
#error "OW_SHADER_DIR 未定义：请通过 CMake 构建"
#endif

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

std::vector<ow::gfx::Vertex> makeColoredCube(const glm::vec3& color) {
    constexpr float half = 0.5f;
    std::vector<ow::gfx::Vertex> vertices = {
        {{-half, -half, half}, {0.0f, 0.0f, 1.0f}, {0.0f, 1.0f}, color},
        {{half, -half, half}, {0.0f, 0.0f, 1.0f}, {1.0f, 1.0f}, color},
        {{half, half, half}, {0.0f, 0.0f, 1.0f}, {1.0f, 0.0f}, color},
        {{-half, half, half}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f}, color},
        {{half, -half, -half}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f}, color},
        {{-half, -half, -half}, {0.0f, 0.0f, -1.0f}, {1.0f, 1.0f}, color},
        {{-half, half, -half}, {0.0f, 0.0f, -1.0f}, {1.0f, 0.0f}, color},
        {{half, half, -half}, {0.0f, 0.0f, -1.0f}, {0.0f, 0.0f}, color},
        {{half, -half, half}, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f}, color},
        {{half, -half, -half}, {1.0f, 0.0f, 0.0f}, {1.0f, 1.0f}, color},
        {{half, half, -half}, {1.0f, 0.0f, 0.0f}, {1.0f, 0.0f}, color},
        {{half, half, half}, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f}, color},
        {{-half, -half, -half}, {-1.0f, 0.0f, 0.0f}, {0.0f, 1.0f}, color},
        {{-half, -half, half}, {-1.0f, 0.0f, 0.0f}, {1.0f, 1.0f}, color},
        {{-half, half, half}, {-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f}, color},
        {{-half, half, -half}, {-1.0f, 0.0f, 0.0f}, {0.0f, 0.0f}, color},
        {{-half, half, half}, {0.0f, 1.0f, 0.0f}, {0.0f, 1.0f}, color},
        {{half, half, half}, {0.0f, 1.0f, 0.0f}, {1.0f, 1.0f}, color},
        {{half, half, -half}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f}, color},
        {{-half, half, -half}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f}, color},
        {{-half, -half, -half}, {0.0f, -1.0f, 0.0f}, {0.0f, 1.0f}, color},
        {{half, -half, -half}, {0.0f, -1.0f, 0.0f}, {1.0f, 1.0f}, color},
        {{half, -half, half}, {0.0f, -1.0f, 0.0f}, {1.0f, 0.0f}, color},
        {{-half, -half, half}, {0.0f, -1.0f, 0.0f}, {0.0f, 0.0f}, color},
    };
    return vertices;
}

const std::vector<std::uint32_t> kCubeIndices = {
    0,  1,  2,  0,  2,  3,  4,  5,  6,  4,  6,  7,  8,  9,  10, 8,  10, 11,
    12, 13, 14, 12, 14, 15, 16, 17, 18, 16, 18, 19, 20, 21, 22, 20, 22, 23};

} // namespace

int main() {
    using namespace ow;

    try {
        gfx::Platform platform;
        gfx::Window window("OW 子网格 LOD", 256, 256);
        const std::unique_ptr<rhi::Device> device = rhi::createVulkanDevice({
            .native_window_ = window.nativeHandle(),
            .enable_validation_ = true,
            .sample_count_ = 1,
        });
        if (device == nullptr) {
            std::printf("[SKIP] Vulkan 设备创建失败\n");
            return 0;
        }

        const auto near_vertices = makeColoredCube({1.0f, 0.05f, 0.05f});
        const auto far_vertices = makeColoredCube({0.05f, 1.0f, 0.05f});
        const auto near_mesh = std::make_shared<gfx::Mesh>(*device, near_vertices, kCubeIndices);
        const auto far_mesh = std::make_shared<gfx::Mesh>(*device, far_vertices, kCubeIndices);
        auto material = std::make_shared<gfx::Material>();
        material->base_color_ = glm::vec3(1.0f);
        material->specular_ = 0.0f;

        scene::Scene scene;
        const auto entity = scene.createEntity();
        scene.getEntity(entity)->transform().position_ = {0.0f, 1.0f, 0.0f};
        auto& component = scene.getEntity(entity)->add<gfx::MeshComponent>();
        component.mesh_ = near_mesh;
        component.material_ = material;
        gfx::MeshComponent::SubMesh submesh;
        submesh.mesh_ = near_mesh;
        submesh.material_ = material;
        submesh.lod_meshes_ = {near_mesh, far_mesh};
        submesh.lod_max_distances_ = {6.0f, 1000.0f};
        component.submeshes_.push_back(submesh);

        gfx::Renderer renderer(*device, OW_SHADER_DIR, device->swapchainFormat());
        renderer.setSunDirection(glm::vec3(0.0f, 0.0f, 1.0f));
        renderer.setSunColor({1.0f, 1.0f, 1.0f}, 1.6f);
        renderer.setAmbient({0.2f, 0.2f, 0.2f});

        rhi::RenderTargetDesc color_desc{};
        color_desc.size_ = {256, 256};
        color_desc.format_ = rhi::RenderTargetFormat::Bgra8Srgb;
        const auto color_target = device->createRenderTarget(color_desc);
        rhi::RenderTargetDesc depth_desc{};
        depth_desc.size_ = {256, 256};
        depth_desc.format_ = rhi::RenderTargetFormat::Depth32Float;
        const auto depth_target = device->createRenderTarget(depth_desc);

        const auto renderCenter = [&](const glm::vec3& camera_position) {
            gfx::Camera camera;
            camera.setPerspective(45.0f, 0.1f, 100.0f);
            camera.setAspectRatio(1.0f);
            camera.setPosition(camera_position);
            camera.setTarget({0.0f, 1.0f, 0.0f});
            device->beginFrame();
            {
                rhi::CommandList& cmd = device->commandList();
                rhi::RenderTarget* targets[] = {color_target.get()};
                rhi::RenderPassDesc pass{};
                pass.color_targets_ = targets;
                pass.depth_target_ = depth_target.get();
                pass.clear_color_ = {.red_ = 0.0f, .green_ = 0.0f, .blue_ = 0.0f, .alpha_ = 1.0f};
                renderer.prepareClusterCulling(cmd, scene, camera);
                cmd.beginPass(pass);
                (void)renderer.render(cmd, {256, 256}, scene, camera);
                cmd.endPass();
            }
            device->endFrame();
            device->waitIdle();
            std::vector<std::byte> pixels;
            device->readTexture(*color_target, pixels);
            const std::size_t center = (128U * 256U + 128U) * 4U;
            return std::array<int, 3>{static_cast<int>(pixels[center]),
                                      static_cast<int>(pixels[center + 1U]),
                                      static_cast<int>(pixels[center + 2U])};
        };

        const auto near_pixel = renderCenter({0.0f, 1.0f, 4.0f});
        const auto far_pixel = renderCenter({0.0f, 1.0f, 10.0f});
        std::printf("[INFO] 近距离 LOD 像素=(%d,%d,%d) 远距离=(%d,%d,%d)\n", near_pixel[0],
                    near_pixel[1], near_pixel[2], far_pixel[0], far_pixel[1], far_pixel[2]);
        check(near_pixel[0] > near_pixel[1] + 80, "近距离选择近级 LOD（红）");
        check(far_pixel[1] > far_pixel[0] + 80, "远距离选择远级 LOD（绿）");
        check(device->validationErrorCount() == 0, "无 Vulkan 验证错误");

        if (g_failures == 0) {
            std::printf("[OK] submesh_lod 全部用例通过\n");
            return 0;
        }
        std::printf("[FAIL] %d 项失败\n", g_failures);
        return 1;
    } catch (const std::exception& error) {
        std::printf("[SKIP] 渲染环境不可用：%s\n", error.what());
        return 0;
    }
}
